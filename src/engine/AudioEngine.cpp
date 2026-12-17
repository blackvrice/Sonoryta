#include "sonoryta/engine/AudioEngine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

#include <axiontela/diagnostics/Log.hpp>

#include "engine/Mixer.hpp"
#include "sonoryta/dsp/Denormal.hpp"

namespace sonoryta {

std::string_view engineStateName(EngineState s) noexcept {
    switch (s) {
    case EngineState::Stopped:
        return "stopped";
    case EngineState::Running:
        return "running";
    case EngineState::Paused:
        return "paused";
    case EngineState::DeviceLost:
        return "device-lost";
    }
    return "?";
}

std::string_view playbackStateName(PlaybackState s) noexcept {
    switch (s) {
    case PlaybackState::Stopped:
        return "stopped";
    case PlaybackState::Playing:
        return "playing";
    case PlaybackState::Paused:
        return "paused";
    case PlaybackState::Virtual:
        return "virtual";
    }
    return "?";
}

namespace detail {

using Clock = std::chrono::steady_clock;

struct EngineImpl {
    struct ClipSlot {
        u32 generation = 0;
        std::unique_ptr<ClipData> data;
    };
    struct Deferred {
        u64 seq = 0;
        std::unique_ptr<ClipData> data;
    };
    struct StreamSlot {
        u32 generation = 0;
        std::shared_ptr<StreamRuntime> runtime;
    };
    struct DeferredStream {
        u64 seq = 0;
        std::shared_ptr<StreamRuntime> runtime;
    };
    struct VoiceSlot {
        u32 generation = 0;
        bool used = false;
        bool oneShot = false;
        i32 priority = 0;
        ClipHandle clip;
        StreamHandle stream;
        u64 expectSeq = 0;                            // 이 순번의 명령이 적용될 때까지
        PlaybackState expect = PlaybackState::Stopped; // state() 는 이 값을 돌려준다 (play 직후 경합 없음)
    };
    struct BusSlot {
        u32 generation = 1;
        bool used = false;
        std::string name;
        u32 parent = 0;
    };

    EngineConfig config;
    std::unique_ptr<Mixer> mixer;
    std::unique_ptr<CommandQueue> queue;
    std::unique_ptr<StreamingScheduler> scheduler;
    std::unique_ptr<AudioBackend> backend;
    BackendKind activeKind = BackendKind::Null;
    StreamFormat format;
    EngineState state = EngineState::Stopped;
    bool audioActive = false; // 오디오 스레드 (또는 Offline render) 가 명령 큐의 소비자다
    CallbackHistogram hist;
    std::atomic<u64> dropped{0};
    std::atomic<u64> coalesced{0};
    u64 recoveries = 0;
    std::string warning;
    Clock::time_point lastRetry{};

    std::vector<ClipSlot> clips;
    std::vector<u32> freeClips;
    std::vector<Deferred> deferred;
    std::vector<StreamSlot> streams;
    std::vector<u32> freeStreams;
    std::vector<DeferredStream> deferredStreams;
    u64 releaseSeq = 0;
    u64 streamReleaseSeq = 0;
    u64 pushedSeq = 0; // 성공적으로 보낸 (또는 직접 적용한) 명령 수 — 제어 스레드만
    std::vector<VoiceSlot> voices;
    std::vector<u32> freeVoices;
    std::vector<BusSlot> buses;

    explicit EngineImpl(const EngineConfig& c) : config(c) {
        config.channels = std::clamp<u16>(config.channels, 1, 8);
        config.maxVoices = std::max<u32>(config.maxVoices, 1);
        config.maxBuses = std::max<u32>(config.maxBuses, 1);
        if (config.sampleRate < kMinSampleRate || config.sampleRate > kMaxSampleRate) {
            config.sampleRate = 48'000;
        }
        config.bufferSize = std::clamp<u32>(config.bufferSize, 32, 4096);
        queue = std::make_unique<CommandQueue>(config.commandQueueCapacity);
        scheduler = std::make_unique<StreamingScheduler>(config.streamingMemoryBudgetBytes,
                                                         config.streamingWorkerThreads);
        mixer = std::make_unique<Mixer>(config, config.sampleRate);
        format.sampleRate = config.sampleRate;
        format.channels = config.channels;
        format.periodFrames = config.bufferSize;
        voices.resize(config.maxVoices);
        freeVoices.reserve(config.maxVoices);
        for (u32 i = config.maxVoices; i > 0; --i) {
            freeVoices.push_back(i - 1);
        }
        buses.resize(config.maxBuses);
        buses[0].used = true;
        buses[0].name = "Master";
    }

    ~EngineImpl() {
        closeBackend();
        if (scheduler) {
            scheduler->shutdown();
        }
        for (auto& d : deferredStreams) {
            if (d.runtime && scheduler) {
                scheduler->releaseMemory(d.runtime->memoryBytes);
            }
        }
        deferredStreams.clear();
        for (auto& s : streams) {
            if (s.runtime && scheduler) {
                scheduler->releaseMemory(s.runtime->memoryBytes);
            }
        }
        streams.clear();
    }

    // --- 오디오 스레드 ---
    static void callback(void* user, f32* out, u32 frames) noexcept {
        auto* self = static_cast<EngineImpl*>(user);
        const dsp::ScopedFlushDenormals ftz;
        const auto t0 = Clock::now();
        self->mixer->drainCommands(*self->queue);
        self->mixer->render(out, frames);
        const auto ns = static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count());
        const u64 budget = static_cast<u64>(static_cast<f64>(frames) * 1e9 / self->format.sampleRate);
        self->hist.record(ns, budget, frames);
    }

    // --- 제어 스레드 ---
    // 성공하면 true — pushedSeq 는 믹서가 적용할 순번과 같이 센다 (버린 명령은 세지 않는다)
    bool push(const Command& c) {
        if (!audioActive) {
            mixer->applyCommand(c); // 소비자가 없다 — 제어 스레드가 직접 (오디오 스레드는 멈춰 있다)
            ++pushedSeq;
            return true;
        }
        if (!queue->tryPush(c)) {
            dropped.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        ++pushedSeq;
        return true;
    }

    // 방금 보낸 명령이 적용되기 전까지 state() 가 돌려줄 값
    void expectState(VoiceHandle h, PlaybackState s) {
        if (VoiceSlot* slot = voiceAt(h)) {
            slot->expectSeq = pushedSeq;
            slot->expect = s;
        }
    }

    void takeOverQueue() {
        // 오디오 스레드가 멈춘 뒤 (stop 이 join 으로 끝남을 보장) 남은 명령을 제어 스레드가 처리한다
        while (auto c = queue->tryPop()) {
            mixer->applyCommand(*c);
        }
    }

    Result<void> openBackend() {
        BackendKind kind = config.backend;
        auto made = createBackend(kind);
        Result<StreamFormat> opened = std::unexpected(Error{});
        if (made) {
            backend = std::move(*made);
            StreamRequest req;
            req.sampleRate = config.sampleRate;
            req.channels = config.channels;
            req.bufferFrames = config.bufferSize;
            req.deviceId = config.deviceId;
            req.exclusive = config.exclusiveMode;
            req.fallbackToShared = config.fallbackToShared;
            req.lowLatency = config.lowLatencyShared;
            opened = backend->open(req, &EngineImpl::callback, this);
        } else {
            opened = std::unexpected(made.error());
        }
        if (!opened) {
            backend.reset();
            if (kind == BackendKind::Default && config.fallbackToNull) {
                warning = std::format("audio device unavailable ({}) — using Null backend", opened.error().describe());
                axiontela::log::warn("sonoryta", "{}", warning);
                auto nb = createBackend(BackendKind::Null);
                if (!nb) {
                    return std::unexpected(nb.error());
                }
                backend = std::move(*nb);
                StreamRequest req;
                req.sampleRate = config.sampleRate;
                req.channels = config.channels;
                req.bufferFrames = config.bufferSize;
                opened = backend->open(req, &EngineImpl::callback, this);
            }
            if (!opened) {
                backend.reset();
                return std::unexpected(opened.error());
            }
        }
        format = *opened;
        activeKind = backend->kind();
        if (format.sampleRate != 0 && format.sampleRate != config.sampleRate) {
            mixer->setSampleRate(format.sampleRate); // 오디오 스레드가 아직 없다
        }
        if (activeKind == BackendKind::Offline) {
            audioActive = true; // render() 가 소비자
            return {};
        }
        audioActive = true; // start 전에 — 이후 명령은 큐로
        if (auto r = backend->start(); !r) {
            audioActive = false;
            backend->close();
            backend.reset();
            return r;
        }
        return {};
    }

    void closeBackend() {
        if (backend) {
            backend->stop();
            backend->close();
            backend.reset();
        }
        audioActive = false;
        takeOverQueue();
    }

    void recover(bool force) {
        if (!backend && state != EngineState::DeviceLost) {
            return;
        }
        const bool lost = backend && backend->deviceLost();
        const bool changed = backend && config.deviceId.empty() && backend->consumeDefaultDeviceChanged();
        const bool retry = state == EngineState::DeviceLost && Clock::now() - lastRetry > std::chrono::seconds(1);
        if (!force && !lost && !changed && !retry) {
            return;
        }
        lastRetry = Clock::now();
        const bool wasPaused = state == EngineState::Paused;
        closeBackend();
        const auto backendKind = config.backend;
        const bool prevFallback = config.fallbackToNull;
        config.fallbackToNull = false; // 복구 중에는 Null 로 떨어지지 않는다 (장치가 돌아오면 다시)
        auto r = openBackend();
        config.backend = backendKind;
        config.fallbackToNull = prevFallback;
        if (r) {
            ++recoveries;
            state = wasPaused ? EngineState::Paused : EngineState::Running;
            axiontela::log::info("sonoryta", "audio device reopened: {}", format.deviceName);
        } else {
            state = EngineState::DeviceLost;
            warning = std::format("audio device lost: {}", r.error().describe());
        }
    }

    void collect() {
        const u64 ack = audioActive ? mixer->releasedClipSeq() : releaseSeq;
        std::erase_if(deferred, [&](const Deferred& d) { return d.seq <= ack; });
        const u64 sAck = audioActive ? mixer->releasedStreamSeq() : streamReleaseSeq;
        std::erase_if(deferredStreams, [&](const DeferredStream& d) {
            if (d.seq <= sAck) {
                if (d.runtime && scheduler) {
                    scheduler->unregisterStream(d.runtime.get());
                    scheduler->releaseMemory(d.runtime->memoryBytes);
                }
                return true;
            }
            return false;
        });
        for (u32 i = 0; i < voices.size(); ++i) {
            VoiceSlot& s = voices[i];
            if (!s.used || !s.oneShot) {
                continue;
            }
            const u64 sg = mixer->voicePublic(i).stateGen.load(std::memory_order_acquire);
            if (static_cast<u32>(sg >> 8) == s.generation &&
                static_cast<PublishedState>(sg & 0xFF) == PublishedState::Ended) {
                s.used = false;
                freeVoices.push_back(i);
            }
        }
    }

    // --- 클립 ---
    ClipData* clipAt(ClipHandle h) {
        if (!h.valid() || h.index >= clips.size()) {
            return nullptr;
        }
        ClipSlot& s = clips[h.index];
        return s.data && s.generation == h.generation ? s.data.get() : nullptr;
    }

    ClipHandle addClip(std::unique_ptr<ClipData> data) {
        u32 index;
        if (!freeClips.empty()) {
            index = freeClips.back();
            freeClips.pop_back();
        } else {
            index = static_cast<u32>(clips.size());
            clips.emplace_back();
        }
        ClipSlot& s = clips[index];
        ++s.generation;
        s.data = std::move(data);
        return ClipHandle{index, s.generation};
    }

    // --- 스트림 ---
    StreamRuntime* streamAt(StreamHandle h) {
        if (!h.valid() || h.index >= streams.size()) {
            return nullptr;
        }
        StreamSlot& s = streams[h.index];
        return s.runtime && s.generation == h.generation ? s.runtime.get() : nullptr;
    }

    StreamHandle addStream(std::shared_ptr<StreamRuntime> rt) {
        u32 index;
        if (!freeStreams.empty()) {
            index = freeStreams.back();
            freeStreams.pop_back();
        } else {
            index = static_cast<u32>(streams.size());
            streams.emplace_back();
        }
        StreamSlot& s = streams[index];
        ++s.generation;
        s.runtime = std::move(rt);
        return StreamHandle{index, s.generation};
    }

    VoiceHandle assignStreamVoice(u32 index, StreamHandle stream, u32 bus) {
        VoiceSlot& s = voices[index];
        ++s.generation;
        s.used = true;
        s.oneShot = false;
        s.priority = 0;
        s.clip = {};
        s.stream = stream;
        s.expectSeq = 0;
        s.expect = PlaybackState::Stopped;
        Command c{CmdType::VoiceAssignStream};
        c.index = index;
        c.generation = s.generation;
        c.aux = bus;
        c.ptr = streamAt(stream);
        push(c);
        return VoiceHandle{index, s.generation};
    }

    // --- 목소리 ---
    VoiceSlot* voiceAt(VoiceHandle h) {
        if (!h.valid() || h.index >= voices.size()) {
            return nullptr;
        }
        VoiceSlot& s = voices[h.index];
        return s.used && s.generation == h.generation ? &s : nullptr;
    }

    std::optional<u32> allocVoice(i32 priority, bool mayStealForOneShot) {
        if (freeVoices.empty()) {
            collect();
        }
        if (freeVoices.empty() && mayStealForOneShot) {
            // 우선순위가 더 낮은 원샷 중 가장 낮은 것을 빼앗는다
            std::optional<u32> victim;
            for (u32 i = 0; i < voices.size(); ++i) {
                const VoiceSlot& s = voices[i];
                if (s.used && s.oneShot && s.priority < priority &&
                    (!victim || s.priority < voices[*victim].priority)) {
                    victim = i;
                }
            }
            if (victim) {
                Command c{CmdType::VoiceRelease};
                c.index = *victim;
                c.generation = voices[*victim].generation;
                push(c);
                voices[*victim].used = false;
                freeVoices.push_back(*victim);
            }
        }
        if (freeVoices.empty()) {
            return std::nullopt;
        }
        const u32 i = freeVoices.back();
        freeVoices.pop_back();
        return i;
    }

    VoiceHandle assignVoice(u32 index, ClipHandle clip, bool oneShot, i32 priority, u32 bus) {
        VoiceSlot& s = voices[index];
        ++s.generation;
        if (s.generation == 0) {
            ++s.generation;
        }
        s.used = true;
        s.oneShot = oneShot;
        s.priority = priority;
        s.clip = clip;
        Command c{CmdType::VoiceAssign};
        c.index = index;
        c.generation = s.generation;
        c.flag = oneShot ? 1 : 0;
        c.ptr = clipAt(clip);
        c.aux = bus;
        push(c);
        return VoiceHandle{index, s.generation};
    }

    bool voiceCmd(VoiceHandle h, CmdType type, auto&& fill) {
        if (voiceAt(h) == nullptr) {
            return false;
        }
        Command c{type};
        c.index = h.index;
        c.generation = h.generation;
        fill(c);
        return push(c);
    }

    void releaseVoice(VoiceHandle h) {
        VoiceSlot* s = voiceAt(h);
        if (s == nullptr) {
            return;
        }
        Command c{CmdType::VoiceRelease};
        c.index = h.index;
        c.generation = h.generation;
        push(c);
        s->used = false;
        freeVoices.push_back(h.index);
    }

    PlaybackState voiceState(VoiceHandle h) const {
        if (!h.valid() || h.index >= voices.size()) {
            return PlaybackState::Stopped;
        }
        const VoiceSlot& s = voices[h.index];
        if (!s.used || s.generation != h.generation) {
            return PlaybackState::Stopped;
        }
        if (s.expectSeq > mixer->appliedCommands()) {
            return s.expect; // 보낸 재생 · 일시정지 명령이 아직 오디오 스레드에 닿지 않았다
        }
        const u64 sg = mixer->voicePublic(h.index).stateGen.load(std::memory_order_acquire);
        if (static_cast<u32>(sg >> 8) != h.generation) {
            return PlaybackState::Stopped; // 아직 오디오 스레드가 받지 않았다
        }
        switch (static_cast<PublishedState>(sg & 0xFF)) {
        case PublishedState::Playing:
            return PlaybackState::Playing;
        case PublishedState::Paused:
            return PlaybackState::Paused;
        case PublishedState::Virtual:
            return PlaybackState::Virtual;
        default:
            return PlaybackState::Stopped;
        }
    }

    // --- 버스 ---
    std::optional<u32> busIndex(BusHandle h) const {
        if (!h.valid() || h.index >= buses.size()) {
            return std::nullopt;
        }
        const BusSlot& s = buses[h.index];
        if (!s.used || s.generation != h.generation) {
            return std::nullopt;
        }
        return h.index;
    }
};

} // namespace detail

using detail::CmdType;
using detail::Command;
using detail::EngineImpl;

// =============================================================================== Source

Source::~Source() {
    release();
}

Source::Source(Source&& other) noexcept : m_impl(std::move(other.m_impl)), m_voice(other.m_voice) {
    other.m_impl.reset();
    other.m_voice = {};
}

Source& Source::operator=(Source&& other) noexcept {
    if (this != &other) {
        release();
        m_impl = std::move(other.m_impl);
        m_voice = other.m_voice;
        other.m_impl.reset();
        other.m_voice = {};
    }
    return *this;
}

bool Source::valid() const noexcept {
    const auto impl = m_impl.lock();
    return impl && impl->voiceAt(m_voice) != nullptr;
}

ClipHandle Source::clip() const noexcept {
    const auto impl = m_impl.lock();
    const auto* s = impl ? impl->voiceAt(m_voice) : nullptr;
    return s != nullptr ? s->clip : ClipHandle{};
}

StreamHandle Source::stream() const noexcept {
    const auto impl = m_impl.lock();
    const auto* s = impl ? impl->voiceAt(m_voice) : nullptr;
    return s != nullptr ? s->stream : StreamHandle{};
}

#define SONORYTA_VOICE_CMD(TYPE, BODY)                                                                                 \
    if (auto impl = m_impl.lock()) {                                                                                   \
        impl->voiceCmd(m_voice, CmdType::TYPE, [&](Command & c) { BODY; });                                            \
    }

// 상태를 바꾸는 명령: 적용될 때까지 state() 가 기대 상태를 돌려준다 (play() 직후 playing() == true)
#define SONORYTA_STATE_CMD(TYPE, BODY, EXPECT)                                                                         \
    if (auto impl = m_impl.lock()) {                                                                                   \
        if (impl->voiceCmd(m_voice, CmdType::TYPE, [&](Command & c) { BODY; })) {                                     \
            impl->expectState(m_voice, EXPECT);                                                                        \
        }                                                                                                              \
    }

void Source::play() {
    SONORYTA_STATE_CMD(VoicePlay, (void)c, PlaybackState::Playing)
}
void Source::playAt(u64 engineFrame) {
    SONORYTA_STATE_CMD(VoicePlay, c.frame = engineFrame, PlaybackState::Playing)
}
void Source::pause() {
    if (playing()) {
        SONORYTA_STATE_CMD(VoicePause, (void)c, PlaybackState::Paused)
        return;
    }
    SONORYTA_VOICE_CMD(VoicePause, (void)c)
}
void Source::resume() {
    if (state() == PlaybackState::Paused) {
        SONORYTA_STATE_CMD(VoiceResume, (void)c, PlaybackState::Playing)
        return;
    }
    SONORYTA_VOICE_CMD(VoiceResume, (void)c)
}
void Source::stop() {
    SONORYTA_STATE_CMD(VoiceStop, (void)c, PlaybackState::Stopped) // 4 ms 감쇠 중에도 "멈춤" 으로 보인다
}
void Source::restart() {
    if (auto impl = m_impl.lock()) {
        if (const auto* s = impl->voiceAt(m_voice); s != nullptr && s->stream.valid()) {
            if (auto* rt = impl->streamAt(s->stream)) {
                impl->scheduler->requestSeek(*rt, 0);
            }
        }
    }
    SONORYTA_STATE_CMD(VoicePlay, c.flag = 1, PlaybackState::Playing)
}
void Source::seek(u64 frame) {
    if (auto impl = m_impl.lock()) {
        if (const auto* s = impl->voiceAt(m_voice); s != nullptr && s->stream.valid()) {
            if (auto* rt = impl->streamAt(s->stream)) {
                impl->scheduler->requestSeek(*rt, frame);
                return;
            }
        }
    }
    SONORYTA_VOICE_CMD(VoiceSeek, c.frame = frame)
}
void Source::seekSeconds(f64 seconds) {
    if (auto impl = m_impl.lock()) {
        const auto* s = impl->voiceAt(m_voice);
        if (s != nullptr && s->stream.valid()) {
            if (const auto* rt = impl->streamAt(s->stream)) {
                seek(secondsToFrames(seconds, rt->sampleRate));
                return;
            }
        }
        const auto* clip = s != nullptr ? impl->clipAt(s->clip) : nullptr;
        if (clip != nullptr) {
            seek(secondsToFrames(seconds, clip->sampleRate));
        }
    }
}
void Source::setLoop(bool loop) {
    if (auto impl = m_impl.lock()) {
        if (const auto* s = impl->voiceAt(m_voice); s != nullptr && s->stream.valid()) {
            if (auto* rt = impl->streamAt(s->stream)) {
                impl->scheduler->setLoop(*rt, loop, rt->loopStart.load(std::memory_order_relaxed),
                                         rt->loopEnd.load(std::memory_order_relaxed));
            }
        }
    }
    SONORYTA_VOICE_CMD(VoiceLoop, c.flag = loop ? 1 : 0)
}
void Source::setLoopRegion(u64 beginFrame, u64 endFrame) {
    if (auto impl = m_impl.lock()) {
        if (const auto* s = impl->voiceAt(m_voice); s != nullptr && s->stream.valid()) {
            if (auto* rt = impl->streamAt(s->stream)) {
                impl->scheduler->setLoop(*rt, rt->loop.load(std::memory_order_relaxed), beginFrame, endFrame);
            }
        }
    }
    SONORYTA_VOICE_CMD(VoiceLoopRegion, c.frame = beginFrame; c.aux = static_cast<u32>(endFrame & 0xFFFF'FFFFu);
                       c.pad = static_cast<u16>((endFrame >> 32) & 0xFFFFu))
}
void Source::setVolume(f32 volume, f32 rampSeconds) {
    SONORYTA_VOICE_CMD(VoiceVolume, c.f[0] = volume; c.f[1] = rampSeconds)
}
void Source::setPitch(f32 pitch) {
    SONORYTA_VOICE_CMD(VoicePitch, c.f[0] = pitch)
}
void Source::setPan(f32 pan) {
    SONORYTA_VOICE_CMD(VoicePan, c.f[0] = pan)
}
void Source::setMute(bool mute) {
    SONORYTA_VOICE_CMD(VoiceMute, c.flag = mute ? 1 : 0)
}
void Source::setPriority(i32 priority) {
    if (auto impl = m_impl.lock()) {
        if (auto* s = impl->voiceAt(m_voice)) {
            s->priority = priority;
        }
    }
    SONORYTA_VOICE_CMD(VoicePriority, c.aux = static_cast<u32>(priority))
}
void Source::setBus(BusHandle bus) {
    if (auto impl = m_impl.lock()) {
        const u32 index = impl->busIndex(bus).value_or(0);
        impl->voiceCmd(m_voice, CmdType::VoiceBus, [&](Command& c) { c.aux = index; });
    }
}
void Source::fadeIn(f32 seconds) {
    if (auto impl = m_impl.lock()) {
        const u64 n = secondsToFrames(seconds, impl->format.sampleRate);
        if (impl->voiceCmd(m_voice, CmdType::VoicePlay, [&](Command&) {})) {
            impl->expectState(m_voice, PlaybackState::Playing);
        }
        impl->voiceCmd(m_voice, CmdType::VoiceFade, [&](Command& c) {
            c.f[0] = 0.f;
            c.f[1] = 1.f;
            c.frame = n;
        });
    }
}
void Source::fadeOut(f32 seconds, bool stopWhenSilent) {
    if (auto impl = m_impl.lock()) {
        const u64 n = secondsToFrames(seconds, impl->format.sampleRate);
        impl->voiceCmd(m_voice, CmdType::VoiceFade, [&](Command& c) {
            c.f[0] = -1.f;
            c.f[1] = 0.f;
            c.frame = n;
            c.flag = stopWhenSilent ? 1 : 0;
        });
    }
}
void Source::setPosition(const Vec3& p) {
    SONORYTA_VOICE_CMD(VoicePosition, c.f[0] = p.x; c.f[1] = p.y; c.f[2] = p.z)
}
void Source::setVelocity(const Vec3& v) {
    SONORYTA_VOICE_CMD(VoiceVelocity, c.f[0] = v.x; c.f[1] = v.y; c.f[2] = v.z)
}
void Source::setSpatial(const SpatialSettings& s) {
    SONORYTA_VOICE_CMD(VoiceSpatial, c.aux = static_cast<u32>(s.model); c.f[0] = s.minDistance;
                       c.f[1] = s.maxDistance; c.f[2] = s.rolloff; c.f[3] = s.spatialBlend; c.f[4] = s.dopplerFactor;
                       c.f[5] = s.speedOfSound)
}
void Source::setSpatialEnabled(bool enabled) {
    SONORYTA_VOICE_CMD(VoiceSpatialEnable, c.flag = enabled ? 1 : 0)
}

#undef SONORYTA_VOICE_CMD

PlaybackState Source::state() const noexcept {
    const auto impl = m_impl.lock();
    return impl ? impl->voiceState(m_voice) : PlaybackState::Stopped;
}

bool Source::playing() const noexcept {
    const PlaybackState s = state();
    return s == PlaybackState::Playing || s == PlaybackState::Virtual;
}

u64 Source::position() const noexcept {
    const auto impl = m_impl.lock();
    if (!impl || impl->voiceAt(m_voice) == nullptr) {
        return 0;
    }
    const auto& pub = impl->mixer->voicePublic(m_voice.index);
    if (static_cast<u32>(pub.stateGen.load(std::memory_order_acquire) >> 8) != m_voice.generation) {
        return 0;
    }
    return pub.position.load(std::memory_order_relaxed);
}

f64 Source::positionSeconds() const noexcept {
    const auto impl = m_impl.lock();
    if (!impl) {
        return 0.0;
    }
    const auto* s = impl->voiceAt(m_voice);
    if (s != nullptr && s->stream.valid()) {
        if (const auto* rt = impl->streamAt(s->stream)) {
            return framesToSeconds(position(), rt->sampleRate);
        }
    }
    const auto* clip = s != nullptr ? impl->clipAt(s->clip) : nullptr;
    return clip != nullptr ? framesToSeconds(position(), clip->sampleRate) : 0.0;
}

void Source::release() {
    if (auto impl = m_impl.lock()) {
        impl->releaseVoice(m_voice);
    }
    m_impl.reset();
    m_voice = {};
}

// =============================================================================== AudioEngine

AudioEngine::AudioEngine(const EngineConfig& config) : m_impl(std::make_shared<EngineImpl>(config)) {}

AudioEngine::~AudioEngine() {
    stop();
}

Result<void> AudioEngine::start() {
    EngineImpl& e = *m_impl;
    if (e.state != EngineState::Stopped) {
        return {};
    }
    if (auto r = e.openBackend(); !r) {
        return r;
    }
    e.state = EngineState::Running;
    axiontela::log::info("sonoryta", "audio started: {} '{}' {} Hz {} ch period {} frames",
                         backendKindName(e.activeKind), e.format.deviceName, e.format.sampleRate, e.format.channels,
                         e.format.periodFrames);
    return {};
}

void AudioEngine::stop() {
    EngineImpl& e = *m_impl;
    e.closeBackend();
    e.state = EngineState::Stopped;
    e.collect();
}

void AudioEngine::pause() {
    EngineImpl& e = *m_impl;
    if (e.state == EngineState::Running) {
        Command c{CmdType::SetPaused};
        c.flag = 1;
        e.push(c);
        e.state = EngineState::Paused;
    }
}

void AudioEngine::resume() {
    EngineImpl& e = *m_impl;
    if (e.state == EngineState::Paused) {
        Command c{CmdType::SetPaused};
        c.flag = 0;
        e.push(c);
        e.state = EngineState::Running;
    }
}

EngineState AudioEngine::state() const noexcept {
    return m_impl->state;
}
const EngineConfig& AudioEngine::config() const noexcept {
    return m_impl->config;
}
u32 AudioEngine::sampleRate() const noexcept {
    return m_impl->format.sampleRate;
}
u16 AudioEngine::channels() const noexcept {
    return m_impl->config.channels;
}
BackendKind AudioEngine::backendKind() const noexcept {
    return m_impl->backend ? m_impl->activeKind : m_impl->config.backend;
}
std::string_view AudioEngine::backendName() const noexcept {
    return m_impl->backend ? m_impl->backend->name() : std::string_view("none");
}
std::string AudioEngine::deviceName() const {
    return m_impl->format.deviceName;
}

Result<std::vector<DeviceInfo>> AudioEngine::outputDevices() {
    if (m_impl->backend) {
        return m_impl->backend->outputDevices();
    }
    return listOutputDevices(m_impl->config.backend);
}

Result<void> AudioEngine::switchDevice(std::string_view deviceId) {
    EngineImpl& e = *m_impl;
    const std::string previous = e.config.deviceId;
    e.config.deviceId = std::string(deviceId);
    if (e.state == EngineState::Stopped) {
        return {};
    }
    const bool wasPaused = e.state == EngineState::Paused;
    e.closeBackend();
    auto r = e.openBackend();
    if (!r) {
        e.config.deviceId = previous;
        if (auto back = e.openBackend(); !back) {
            e.state = EngineState::DeviceLost;
        }
        return r;
    }
    e.state = wasPaused ? EngineState::Paused : EngineState::Running;
    return {};
}

void AudioEngine::update() {
    EngineImpl& e = *m_impl;
    e.collect();
    if (e.state != EngineState::Stopped && e.activeKind != BackendKind::Offline) {
        e.recover(false);
    }
}

Result<void> AudioEngine::render(f32* interleaved, u32 frames) {
    EngineImpl& e = *m_impl;
    if (e.activeKind != BackendKind::Offline || !e.backend) {
        return makeError(ErrorCode::InvalidArgument, "render() needs a started engine with the Offline backend");
    }
    if (interleaved == nullptr && frames != 0) {
        return makeError(ErrorCode::InvalidArgument, "null output buffer");
    }
    EngineImpl::callback(&e, interleaved, frames);
    return {};
}

Result<ClipHandle> AudioEngine::loadClip(const std::filesystem::path& path) {
    auto audio = decodeFile(path);
    if (!audio) {
        return std::unexpected(audio.error());
    }
    return createClip(audio->samples, audio->sampleRate, audio->channels(), path.filename().string());
}

Result<ClipHandle> AudioEngine::loadClipFromMemory(std::span<const u8> encoded, std::string_view name) {
    auto audio = decodeMemory(encoded);
    if (!audio) {
        return std::unexpected(audio.error());
    }
    return createClip(audio->samples, audio->sampleRate, audio->channels(), name);
}

Result<ClipHandle> AudioEngine::createClip(std::span<const f32> interleaved, u32 sampleRate, u16 channels,
                                           std::string_view name) {
    if (channels == 0 || channels > kMaxChannels) {
        return makeError(ErrorCode::InvalidArgument, std::format("clip channels {} (1..{})", channels, kMaxChannels));
    }
    if (sampleRate < kMinSampleRate || sampleRate > kMaxSampleRate) {
        return makeError(ErrorCode::InvalidArgument, std::format("clip sample rate {}", sampleRate));
    }
    if (interleaved.size() % channels != 0) {
        return makeError(ErrorCode::InvalidArgument, "sample count is not a multiple of channels");
    }
    auto data = std::make_unique<detail::ClipData>();
    data->name = std::string(name);
    data->sampleRate = sampleRate;
    data->channels = channels;
    data->frames = interleaved.size() / channels;
    data->samples.assign(interleaved.begin(), interleaved.end());
    for (f32& s : data->samples) {
        if (!std::isfinite(s)) {
            s = 0.f; // 믹서는 유한한 값만 받는다
        }
    }
    return m_impl->addClip(std::move(data));
}

void AudioEngine::unloadClip(ClipHandle clip) {
    EngineImpl& e = *m_impl;
    if (e.clipAt(clip) == nullptr) {
        return;
    }
    auto& slot = e.clips[clip.index];
    Command c{CmdType::ClipRelease};
    c.ptr = slot.data.get();
    c.frame = ++e.releaseSeq;
    e.deferred.push_back({c.frame, std::move(slot.data)});
    ++slot.generation;
    e.freeClips.push_back(clip.index);
    e.push(c);
    e.collect();
}

std::optional<ClipInfo> AudioEngine::clipInfo(ClipHandle clip) const {
    const auto* d = m_impl->clipAt(clip);
    if (d == nullptr) {
        return std::nullopt;
    }
    return ClipInfo{d->name, d->sampleRate, d->channels, d->frames};
}

usize AudioEngine::clipCount() const noexcept {
    return m_impl->clips.size() - m_impl->freeClips.size();
}

Result<StreamHandle> AudioEngine::openStream(const std::filesystem::path& path, const StreamConfig& config) {
    auto dec = defaultCodecs().openFile(path);
    if (!dec) {
        return std::unexpected(dec.error());
    }
    return openStream(std::move(*dec), config, path.filename().string());
}

Result<StreamHandle> AudioEngine::openStreamFromMemory(std::span<const u8> encoded, const StreamConfig& config,
                                                       std::string_view name) {
    // 스트림이 메모리 버퍼보다 오래 살 수 있도록 바이트를 복사 소유한다
    std::vector<u8> owned(encoded.begin(), encoded.end());
    auto dec = defaultCodecs().openDecoder(memorySource(std::move(owned)));
    if (!dec) {
        return std::unexpected(dec.error());
    }
    return openStream(std::move(*dec), config, name);
}

Result<StreamHandle> AudioEngine::openStream(std::unique_ptr<AudioDecoder> decoder, const StreamConfig& config,
                                             std::string_view name) {
    EngineImpl& e = *m_impl;
    auto rt = e.scheduler->createStream(std::move(decoder), config, name);
    if (!rt) {
        return std::unexpected(rt.error());
    }
    e.scheduler->registerStream(*rt);
    return e.addStream(std::move(*rt));
}

void AudioEngine::closeStream(StreamHandle stream) {
    EngineImpl& e = *m_impl;
    auto* rt = e.streamAt(stream);
    if (rt == nullptr) {
        return;
    }
    rt->cancelled.store(true, std::memory_order_release);
    e.scheduler->unregisterStream(rt);
    auto& slot = e.streams[stream.index];
    Command c{CmdType::StreamRelease};
    c.ptr = slot.runtime.get();
    c.frame = ++e.streamReleaseSeq;
    e.deferredStreams.push_back({c.frame, std::move(slot.runtime)});
    ++slot.generation;
    e.freeStreams.push_back(stream.index);
    e.push(c);
    e.collect();
}

Source AudioEngine::createStreamSource(StreamHandle stream) {
    EngineImpl& e = *m_impl;
    if (e.streamAt(stream) == nullptr) {
        return {};
    }
    const auto index = e.allocVoice(0, false);
    if (!index) {
        e.warning = "voice pool exhausted (createStreamSource)";
        return {};
    }
    const VoiceHandle h = e.assignStreamVoice(*index, stream, 0);
    return Source(m_impl, h);
}

std::optional<StreamStats> AudioEngine::streamStats(StreamHandle stream) const {
    const auto* rt = m_impl->streamAt(stream);
    if (rt == nullptr) {
        return std::nullopt;
    }
    StreamState st = StreamState::Stopped;
    for (u32 i = 0; i < m_impl->voices.size(); ++i) {
        const auto& v = m_impl->voices[i];
        if (v.used && v.stream == stream) {
            const PlaybackState ps = m_impl->voiceState(VoiceHandle{i, v.generation});
            if (ps == PlaybackState::Playing || ps == PlaybackState::Virtual) {
                st = rt->ring.availableRead() < rt->config.lowWatermarkFrames &&
                             !rt->eos.load(std::memory_order_acquire)
                         ? StreamState::Buffering
                         : StreamState::Playing;
            } else if (ps == PlaybackState::Paused) {
                st = StreamState::Paused;
            }
            break;
        }
    }
    return rt->stats(st);
}

std::optional<AudioMetadata> AudioEngine::streamMetadata(StreamHandle stream) const {
    const auto* rt = m_impl->streamAt(stream);
    if (rt == nullptr) {
        return std::nullopt;
    }
    return rt->metadata;
}

usize AudioEngine::streamCount() const noexcept {
    return m_impl->streams.size() - m_impl->freeStreams.size();
}

usize AudioEngine::streamingMemoryUsed() const noexcept {
    return m_impl->scheduler ? m_impl->scheduler->memoryUsed() : 0;
}

usize AudioEngine::streamingMemoryBudget() const noexcept {
    return m_impl->scheduler ? m_impl->scheduler->memoryBudget() : 0;
}

BusHandle AudioEngine::masterBus() const noexcept {
    return BusHandle{0, m_impl->buses[0].generation};
}

Result<BusHandle> AudioEngine::createBus(std::string_view name, BusHandle parent) {
    EngineImpl& e = *m_impl;
    u32 parentIndex = 0;
    if (parent.valid()) {
        auto p = e.busIndex(parent);
        if (!p) {
            return makeError(ErrorCode::NotFound, "parent bus is not valid");
        }
        parentIndex = *p;
    }
    for (u32 i = 1; i < e.buses.size(); ++i) {
        auto& s = e.buses[i];
        if (s.used) {
            continue;
        }
        ++s.generation;
        s.used = true;
        s.name = std::string(name);
        s.parent = parentIndex;
        Command c{CmdType::BusCreate};
        c.index = i;
        c.aux = parentIndex;
        e.push(c);
        return BusHandle{i, s.generation};
    }
    return makeError(ErrorCode::OutOfRange, std::format("bus limit {} reached", e.buses.size()));
}

void AudioEngine::destroyBus(BusHandle bus) {
    EngineImpl& e = *m_impl;
    const auto i = e.busIndex(bus);
    if (!i || *i == 0) {
        return;
    }
    auto& s = e.buses[*i];
    for (auto& other : e.buses) {
        if (other.used && other.parent == *i) {
            other.parent = s.parent;
        }
    }
    s.used = false;
    ++s.generation;
    Command c{CmdType::BusDestroy};
    c.index = *i;
    e.push(c);
}

Result<void> AudioEngine::setBusParent(BusHandle bus, BusHandle parent) {
    EngineImpl& e = *m_impl;
    const auto i = e.busIndex(bus);
    const auto p = e.busIndex(parent);
    if (!i || !p) {
        return makeError(ErrorCode::NotFound, "bus is not valid");
    }
    if (*i == 0) {
        return makeError(ErrorCode::InvalidArgument, "master bus has no parent");
    }
    for (u32 at = *p, steps = 0; steps <= e.buses.size(); ++steps) {
        if (at == *i) {
            return makeError(ErrorCode::InvalidArgument, "bus routing would create a cycle");
        }
        if (at == 0) {
            break;
        }
        at = e.buses[at].parent;
    }
    e.buses[*i].parent = *p;
    Command c{CmdType::BusParent};
    c.index = *i;
    c.aux = *p;
    e.push(c);
    return {};
}

void AudioEngine::setBusVolume(BusHandle bus, f32 volume, f32 rampSeconds) {
    if (const auto i = m_impl->busIndex(bus)) {
        Command c{CmdType::BusVolume};
        c.index = *i;
        c.f[0] = volume;
        c.f[1] = rampSeconds;
        m_impl->push(c);
    }
}

void AudioEngine::setBusMute(BusHandle bus, bool mute) {
    if (const auto i = m_impl->busIndex(bus)) {
        Command c{CmdType::BusMute};
        c.index = *i;
        c.flag = mute ? 1 : 0;
        m_impl->push(c);
    }
}

void AudioEngine::setBusSolo(BusHandle bus, bool solo) {
    if (const auto i = m_impl->busIndex(bus)) {
        Command c{CmdType::BusSolo};
        c.index = *i;
        c.flag = solo ? 1 : 0;
        m_impl->push(c);
    }
}

std::optional<BusHandle> AudioEngine::findBus(std::string_view name) const {
    for (u32 i = 0; i < m_impl->buses.size(); ++i) {
        const auto& s = m_impl->buses[i];
        if (s.used && s.name == name) {
            return BusHandle{i, s.generation};
        }
    }
    return std::nullopt;
}

std::optional<BusMeter> AudioEngine::busMeter(BusHandle bus) const {
    const auto i = m_impl->busIndex(bus);
    if (!i) {
        return std::nullopt;
    }
    const auto& pub = m_impl->mixer->busPublic(*i);
    BusMeter m;
    for (int c = 0; c < 2; ++c) {
        m.peak[c] = pub.peak[c].load(std::memory_order_relaxed);
        m.rms[c] = pub.rms[c].load(std::memory_order_relaxed);
        m.peakHold[c] = pub.hold[c].load(std::memory_order_relaxed);
    }
    m.clippedSamples = pub.clipped.load(std::memory_order_relaxed);
    return m;
}

void AudioEngine::resetMeters() {
    m_impl->push(Command{CmdType::ResetMeters});
}

void AudioEngine::setMasterVolume(f32 volume, f32 rampSeconds) {
    setBusVolume(masterBus(), volume, rampSeconds);
}

Source AudioEngine::createSource(ClipHandle clip) {
    EngineImpl& e = *m_impl;
    if (e.clipAt(clip) == nullptr) {
        return {};
    }
    const auto index = e.allocVoice(0, false);
    if (!index) {
        e.warning = "voice pool exhausted (createSource)";
        return {};
    }
    const VoiceHandle h = e.assignVoice(*index, clip, false, 0, 0);
    return Source(m_impl, h);
}

bool AudioEngine::playOneShot(ClipHandle clip, const OneShotParams& p) {
    EngineImpl& e = *m_impl;
    if (e.clipAt(clip) == nullptr) {
        return false;
    }
    const auto index = e.allocVoice(p.priority, true);
    if (!index) {
        return false;
    }
    const u32 bus = e.busIndex(p.bus).value_or(0);
    const VoiceHandle h = e.assignVoice(*index, clip, true, p.priority, bus);
    e.voiceCmd(h, CmdType::VoiceVolume, [&](Command& c) { c.f[0] = p.volume; });
    e.voiceCmd(h, CmdType::VoicePitch, [&](Command& c) { c.f[0] = p.pitch; });
    e.voiceCmd(h, CmdType::VoicePan, [&](Command& c) { c.f[0] = p.pan; });
    e.voiceCmd(h, CmdType::VoicePriority, [&](Command& c) { c.aux = static_cast<u32>(p.priority); });
    if (p.position) {
        const SpatialSettings& s = p.spatial;
        e.voiceCmd(h, CmdType::VoiceSpatial, [&](Command& c) {
            c.aux = static_cast<u32>(s.model);
            c.f[0] = s.minDistance;
            c.f[1] = s.maxDistance;
            c.f[2] = s.rolloff;
            c.f[3] = s.spatialBlend;
            c.f[4] = s.dopplerFactor;
            c.f[5] = s.speedOfSound;
        });
        e.voiceCmd(h, CmdType::VoicePosition, [&](Command& c) {
            c.f[0] = p.position->x;
            c.f[1] = p.position->y;
            c.f[2] = p.position->z;
        });
    }
    e.voiceCmd(h, CmdType::VoicePlay, [&](Command& c) { c.frame = p.startFrame; });
    return true;
}

void AudioEngine::setListener(const Listener& l) {
    Command a{CmdType::ListenerPose};
    a.f[0] = l.position.x;
    a.f[1] = l.position.y;
    a.f[2] = l.position.z;
    a.f[3] = l.forward.x;
    a.f[4] = l.forward.y;
    a.f[5] = l.forward.z;
    Command b{CmdType::ListenerMotion};
    b.f[0] = l.up.x;
    b.f[1] = l.up.y;
    b.f[2] = l.up.z;
    b.f[3] = l.velocity.x;
    b.f[4] = l.velocity.y;
    b.f[5] = l.velocity.z;
    b.f[6] = l.volume;
    // up 을 먼저 (Pose 가 right 를 계산할 때 새 up 을 쓰도록)
    m_impl->push(b);
    m_impl->push(a);
}

bool CommandBatch::setVolume(VoiceHandle voice, f32 volume, f32 rampSeconds) {
    if (m_entries.size() >= kMaxCommands) {
        return false;
    }
    Entry e;
    e.op = Op::SetVolume;
    e.voice = voice;
    e.f[0] = volume;
    e.f[1] = rampSeconds;
    m_entries.push_back(e);
    return true;
}

bool CommandBatch::setPosition(VoiceHandle voice, const Vec3& position) {
    if (m_entries.size() >= kMaxCommands) {
        return false;
    }
    Entry e;
    e.op = Op::SetPosition;
    e.voice = voice;
    e.v0 = position;
    m_entries.push_back(e);
    return true;
}

bool CommandBatch::setPitch(VoiceHandle voice, f32 pitch) {
    if (m_entries.size() >= kMaxCommands) {
        return false;
    }
    Entry e;
    e.op = Op::SetPitch;
    e.voice = voice;
    e.f[0] = pitch;
    m_entries.push_back(e);
    return true;
}

bool CommandBatch::play(VoiceHandle voice) {
    if (m_entries.size() >= kMaxCommands) {
        return false;
    }
    Entry e;
    e.op = Op::Play;
    e.voice = voice;
    m_entries.push_back(e);
    return true;
}

bool CommandBatch::stop(VoiceHandle voice) {
    if (m_entries.size() >= kMaxCommands) {
        return false;
    }
    Entry e;
    e.op = Op::Stop;
    e.voice = voice;
    m_entries.push_back(e);
    return true;
}

bool CommandBatch::setListener(const Listener& listener) {
    if (m_entries.size() >= kMaxCommands) {
        return false;
    }
    Entry e;
    e.op = Op::SetListener;
    e.v0 = listener.position;
    e.v1 = listener.forward;
    e.v2 = listener.up;
    e.v3 = listener.velocity;
    e.f[0] = listener.volume;
    m_entries.push_back(e);
    return true;
}

BatchResult AudioEngine::submitBatch(const CommandBatch& batch, bool coalesce) {
    EngineImpl& e = *m_impl;
    BatchResult res{};
    const auto entries = batch.entries();
    const usize n = entries.size();
    if (n == 0) {
        return res;
    }

    // 안전한 병합: Play/Stop 은 절대 삭제하거나 재정렬하지 않는다.
    // 동일 보이스의 파라미터(Volume/Position/Pitch) 또는 Listener 가 이후에 다시 갱신되고
    // 그 사이에 같은 보이스의 Play/Stop 이 없다면 이전 파라미터 갱신만 건너뛴다.
    auto isSuperseded = [&](usize i) -> bool {
        if (!coalesce) {
            return false;
        }
        const auto& cur = entries[i];
        if (cur.op == CommandBatch::Op::Play || cur.op == CommandBatch::Op::Stop) {
            return false;
        }
        for (usize j = i + 1; j < n; ++j) {
            const auto& next = entries[j];
            if (cur.op == CommandBatch::Op::SetListener) {
                if (next.op == CommandBatch::Op::SetListener) {
                    return true;
                }
                continue;
            }
            if (next.voice == cur.voice) {
                if (next.op == CommandBatch::Op::Play || next.op == CommandBatch::Op::Stop) {
                    return false; // 수명/상태 전환 경계를 넘지 않는다
                }
                if (next.op == cur.op) {
                    return true;
                }
            }
        }
        return false;
    };

    for (usize i = 0; i < n; ++i) {
        if (isSuperseded(i)) {
            ++res.coalesced;
            e.coalesced.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        const auto& entry = entries[i];
        if (entry.op == CommandBatch::Op::SetListener) {
            Command b{CmdType::ListenerMotion};
            b.f[0] = entry.v2.x;
            b.f[1] = entry.v2.y;
            b.f[2] = entry.v2.z;
            b.f[3] = entry.v3.x;
            b.f[4] = entry.v3.y;
            b.f[5] = entry.v3.z;
            b.f[6] = entry.f[0];
            Command a{CmdType::ListenerPose};
            a.f[0] = entry.v0.x;
            a.f[1] = entry.v0.y;
            a.f[2] = entry.v0.z;
            a.f[3] = entry.v1.x;
            a.f[4] = entry.v1.y;
            a.f[5] = entry.v1.z;
            const bool ok1 = e.push(b);
            const bool ok2 = e.push(a);
            if (ok1 && ok2) {
                ++res.submitted;
            } else {
                ++res.overflowed;
            }
            continue;
        }
        if (e.voiceAt(entry.voice) == nullptr) {
            ++res.failed;
            continue;
        }
        bool pushed = false;
        switch (entry.op) {
        case CommandBatch::Op::SetVolume:
            pushed = e.voiceCmd(entry.voice, CmdType::VoiceVolume, [&](Command& c) {
                c.f[0] = entry.f[0];
                c.f[1] = entry.f[1];
            });
            break;
        case CommandBatch::Op::SetPosition:
            pushed = e.voiceCmd(entry.voice, CmdType::VoicePosition, [&](Command& c) {
                c.f[0] = entry.v0.x;
                c.f[1] = entry.v0.y;
                c.f[2] = entry.v0.z;
            });
            break;
        case CommandBatch::Op::SetPitch:
            pushed = e.voiceCmd(entry.voice, CmdType::VoicePitch, [&](Command& c) { c.f[0] = entry.f[0]; });
            break;
        case CommandBatch::Op::Play:
            pushed = e.voiceCmd(entry.voice, CmdType::VoicePlay, [&](Command&) {});
            if (pushed) {
                e.expectState(entry.voice, PlaybackState::Playing);
            }
            break;
        case CommandBatch::Op::Stop:
            pushed = e.voiceCmd(entry.voice, CmdType::VoiceStop, [&](Command&) {});
            if (pushed) {
                e.expectState(entry.voice, PlaybackState::Stopped);
            }
            break;
        case CommandBatch::Op::SetListener:
            break;
        }
        if (pushed) {
            ++res.submitted;
        } else {
            ++res.overflowed;
        }
    }
    return res;
}

usize AudioEngine::activeVoiceCount() const noexcept {
    return m_impl->mixer->activeVoices();
}

u64 AudioEngine::currentFrame() const noexcept {
    return m_impl->mixer->frameClock();
}

f64 AudioEngine::currentTime() const noexcept {
    return framesToSeconds(currentFrame(), m_impl->format.sampleRate);
}

EngineStats AudioEngine::stats() const {
    const EngineImpl& e = *m_impl;
    EngineStats s;
    s.callbacks = e.hist.count.load(std::memory_order_relaxed);
    s.framesRendered = e.hist.frames.load(std::memory_order_relaxed);
    const u64 total = e.hist.totalNs.load(std::memory_order_relaxed);
    s.minCallbackUs = e.hist.minUs();
    s.averageCallbackUs = s.callbacks != 0 ? static_cast<f64>(total) / static_cast<f64>(s.callbacks) / 1000.0 : 0.0;
    s.p50CallbackUs = e.hist.percentileUs(0.50);
    s.p95CallbackUs = e.hist.percentileUs(0.95);
    s.p99CallbackUs = e.hist.percentileUs(0.99);
    s.p999CallbackUs = e.hist.percentileUs(0.999);
    s.maxCallbackUs = static_cast<f64>(e.hist.maxNs.load(std::memory_order_relaxed)) / 1000.0;
    const u32 period = e.format.periodFrames != 0 ? e.format.periodFrames : e.config.bufferSize;
    s.periodUs = e.format.sampleRate != 0 ? static_cast<f64>(period) * 1e6 / e.format.sampleRate : 0.0;
    if (s.framesRendered != 0 && e.format.sampleRate != 0) {
        const f64 audioUs = static_cast<f64>(s.framesRendered) * 1e6 / e.format.sampleRate;
        s.load = static_cast<f64>(total) / 1000.0 / audioUs;
    }
    s.estimatedOutputLatencyMs = e.format.estimatedLatencyMs;
    s.bufferedFrames = e.backend ? e.backend->bufferedFrames() : 0;
    s.overruns = e.hist.overruns.load(std::memory_order_relaxed);
    s.deviceUnderruns = e.backend ? e.backend->underrunCount() : 0;
    s.backendErrors = e.backend ? e.backend->errorCount() : 0;
    s.activeVoices = e.mixer->activeVoices();
    s.audibleVoices = e.mixer->audibleVoices();
    s.virtualVoices = e.mixer->virtualVoices();
    s.commandQueueCapacity = e.queue->capacity();
    s.commandQueueDepth = e.queue->sizeApprox();
    s.commandQueuePeak = e.queue->peakSize();
    s.droppedCommands = e.dropped.load(std::memory_order_relaxed);
    s.coalescedCommands = e.coalesced.load(std::memory_order_relaxed);
    s.acknowledgedCommands = e.mixer->appliedCommands();
    s.deviceRecoveries = e.recoveries;
    s.activeStreams = static_cast<u32>(streamCount());
    u64 stUnderruns = 0;
    for (const auto& slot : e.streams) {
        if (slot.runtime) {
            stUnderruns += slot.runtime->underrunCount.load(std::memory_order_relaxed);
        }
    }
    s.streamUnderruns = stUnderruns;
    s.streamMemoryBytes = e.scheduler ? e.scheduler->memoryUsed() : 0;
    if (e.scheduler) {
        const u64 calls = e.scheduler->totalDecodeCalls();
        if (calls > 0) {
            s.averageStreamDecodeUs =
                static_cast<f64>(e.scheduler->totalDecodeNs()) / static_cast<f64>(calls) / 1000.0;
        }
    }
    return s;
}

void AudioEngine::resetStats() {
    m_impl->hist.reset();
    m_impl->queue->resetPeak();
}

std::string AudioEngine::lastWarning() const {
    return m_impl->warning;
}

} // namespace sonoryta
