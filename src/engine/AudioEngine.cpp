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
    struct VoiceSlot {
        u32 generation = 0;
        bool used = false;
        bool oneShot = false;
        i32 priority = 0;
        ClipHandle clip;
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
    std::unique_ptr<CommandQueue> queue = std::make_unique<CommandQueue>();
    std::unique_ptr<AudioBackend> backend;
    BackendKind activeKind = BackendKind::Null;
    StreamFormat format;
    EngineState state = EngineState::Stopped;
    bool audioActive = false; // 오디오 스레드 (또는 Offline render) 가 명령 큐의 소비자다
    CallbackHistogram hist;
    std::atomic<u64> dropped{0};
    u64 recoveries = 0;
    std::string warning;
    Clock::time_point lastRetry{};

    std::vector<ClipSlot> clips;
    std::vector<u32> freeClips;
    std::vector<Deferred> deferred;
    u64 releaseSeq = 0;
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

    ~EngineImpl() { closeBackend(); }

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
    SONORYTA_STATE_CMD(VoicePlay, c.flag = 1, PlaybackState::Playing)
}
void Source::seek(u64 frame) {
    SONORYTA_VOICE_CMD(VoiceSeek, c.frame = frame)
}
void Source::seekSeconds(f64 seconds) {
    if (auto impl = m_impl.lock()) {
        const auto* s = impl->voiceAt(m_voice);
        const auto* clip = s != nullptr ? impl->clipAt(s->clip) : nullptr;
        if (clip != nullptr) {
            seek(secondsToFrames(seconds, clip->sampleRate));
        }
    }
}
void Source::setLoop(bool loop) {
    SONORYTA_VOICE_CMD(VoiceLoop, c.flag = loop ? 1 : 0)
}
void Source::setLoopRegion(u64 beginFrame, u64 endFrame) {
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
    s.averageCallbackUs = s.callbacks != 0 ? static_cast<f64>(total) / static_cast<f64>(s.callbacks) / 1000.0 : 0.0;
    s.p50CallbackUs = e.hist.percentileUs(0.50);
    s.p95CallbackUs = e.hist.percentileUs(0.95);
    s.p99CallbackUs = e.hist.percentileUs(0.99);
    s.maxCallbackUs = static_cast<f64>(e.hist.maxNs.load(std::memory_order_relaxed)) / 1000.0;
    const u32 period = e.format.periodFrames != 0 ? e.format.periodFrames : e.config.bufferSize;
    s.periodUs = e.format.sampleRate != 0 ? static_cast<f64>(period) * 1e6 / e.format.sampleRate : 0.0;
    if (s.framesRendered != 0 && e.format.sampleRate != 0) {
        const f64 audioUs = static_cast<f64>(s.framesRendered) * 1e6 / e.format.sampleRate;
        s.load = static_cast<f64>(total) / 1000.0 / audioUs;
    }
    s.overruns = e.hist.overruns.load(std::memory_order_relaxed);
    s.deviceUnderruns = e.backend ? e.backend->underrunCount() : 0;
    s.activeVoices = e.mixer->activeVoices();
    s.virtualVoices = e.mixer->virtualVoices();
    s.droppedCommands = e.dropped.load(std::memory_order_relaxed);
    s.deviceRecoveries = e.recoveries;
    return s;
}

void AudioEngine::resetStats() {
    m_impl->hist.reset();
}

std::string AudioEngine::lastWarning() const {
    return m_impl->warning;
}

} // namespace sonoryta
