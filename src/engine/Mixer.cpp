#include "engine/Mixer.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "sonoryta/dsp/Level.hpp"
#include "sonoryta/dsp/Resampler.hpp"
#include "sonoryta/dsp/Simd.hpp"
#include "sonoryta/spatial/Spatial.hpp"

namespace sonoryta::detail {
namespace {

constexpr f32 kStopDeclickSeconds = 0.004f; // stop 은 4 ms 페이드 뒤 멈춘다 (딸깍 소리 방지)
constexpr u32 kMaxCommandsPerCallback = 4096;

f32 finiteOr(f32 v, f32 fallback) noexcept {
    return std::isfinite(v) ? v : fallback;
}

} // namespace

Mixer::Mixer(const EngineConfig& config, u32 sampleRate)
    : m_config(config), m_rate(sampleRate), m_channels(std::clamp<u16>(config.channels, 1, 8)),
      m_blockMax(std::clamp<u32>(config.bufferSize, 32, 4096)),
      m_maxAudible(config.maxAudibleVoices == 0 ? config.maxVoices : std::min(config.maxAudibleVoices, config.maxVoices)),
      m_virtualThreshold(dsp::dbToLinear(config.virtualizeBelowDb)) {
    const u32 voices = std::max<u32>(config.maxVoices, 1);
    const u32 buses = std::max<u32>(config.maxBuses, 1);
    m_voices.resize(voices);
    m_voicePub.reset(new VoicePublic[voices]);
    m_candidates.resize(voices);
    m_buses.resize(buses);
    m_busPub.reset(new BusPublic[buses]);
    m_busOrder.resize(buses);
    const usize stride = static_cast<usize>(m_blockMax) * m_channels;
    m_busBuffers.assign(stride * buses, 0.f);
    // 스트리밍 리드/리샘플용 사전 할당 스크래치 버퍼 (최대 8 채널 × 4 배 피치 여유)
    m_streamScratch.assign(static_cast<usize>(m_blockMax) * 8 * 4 + 16, 0.f);
    for (u32 i = 0; i < buses; ++i) {
        m_buses[i].buffer = m_busBuffers.data() + stride * i;
        m_buses[i].volume.reset(1.f);
    }
    m_buses[0].active = true; // 마스터
    for (Voice& v : m_voices) {
        v.volume.reset(1.f);
    }
    m_limiter.setup(static_cast<f64>(m_rate));
    rebuildBusOrder();
}

void Mixer::setSampleRate(u32 rate) noexcept {
    if (rate != 0) {
        m_rate = rate;
        m_limiter.setup(static_cast<f64>(rate));
    }
}

u32 Mixer::rampFrames(f32 seconds) const noexcept {
    if (!(seconds > 0.f) || !std::isfinite(seconds)) {
        return 0;
    }
    return static_cast<u32>(std::min<f64>(static_cast<f64>(seconds) * m_rate, 1e9));
}

Mixer::Voice* Mixer::voiceAt(u32 index, u32 generation) noexcept {
    if (index >= m_voices.size()) {
        return nullptr;
    }
    Voice& v = m_voices[index];
    return v.assigned && v.generation == generation ? &v : nullptr;
}

u64 Mixer::loopEndOf(const Voice& v) const noexcept {
    const u64 frames = v.clip != nullptr ? v.clip->frames : 0;
    if (v.loop && v.loopEnd > 0 && v.loopEnd <= frames) {
        return v.loopEnd;
    }
    return frames;
}

f64 Mixer::effectiveStep(const Voice& v) const noexcept {
    const u32 srcRate = v.clip != nullptr ? v.clip->sampleRate : (v.stream != nullptr ? v.stream->sampleRate : m_rate);
    return static_cast<f64>(srcRate) / static_cast<f64>(m_rate) * static_cast<f64>(v.pitch) *
           static_cast<f64>(v.dopplerPitch);
}

void Mixer::publish(u32 index) noexcept {
    const Voice& v = m_voices[index];
    m_voicePub[index].stateGen.store((static_cast<u64>(v.generation) << 8) | static_cast<u64>(v.state),
                                     std::memory_order_release);
    const u64 pos = v.stream != nullptr ? v.stream->positionFrame.load(std::memory_order_relaxed)
                                        : static_cast<u64>(v.cursor);
    m_voicePub[index].position.store(pos, std::memory_order_relaxed);
}

void Mixer::endVoice(Voice& v) noexcept {
    if (v.stream != nullptr) {
        v.stream->consumerActive.store(false, std::memory_order_release);
    }
    v.state = v.oneShot ? PublishedState::Ended : PublishedState::Stopped;
    v.cursor = 0.0;
    v.streamFrac = 0.0;
    v.hasStreamPrev = false;
    v.started = false;
    v.isVirtual = false;
    v.fadeFramesLeft = 0;
    v.fadeGain = 1.f;
    v.stopAfterFade = false;
    if (v.oneShot) {
        v.assigned = false;
    }
}

void Mixer::drainCommands(CommandQueue& queue) noexcept {
    for (u32 i = 0; i < kMaxCommandsPerCallback; ++i) {
        auto c = queue.tryPop();
        if (!c) {
            break;
        }
        applyCommand(*c);
    }
}

void Mixer::applyCommand(const Command& c) noexcept {
    ++m_appliedLocal;
    switch (c.type) {
    case CmdType::VoiceAssign: {
        if (c.index >= m_voices.size()) {
            return;
        }
        Voice& v = m_voices[c.index];
        if (v.stream != nullptr) {
            v.stream->consumerActive.store(false, std::memory_order_release);
        }
        v = Voice{};
        v.volume.reset(1.f);
        v.generation = c.generation;
        v.assigned = true;
        v.oneShot = c.flag != 0;
        v.clip = static_cast<const ClipData*>(c.ptr);
        v.bus = c.aux < m_buses.size() && m_buses[c.aux].active ? c.aux : 0;
        publish(c.index);
        return;
    }
    case CmdType::VoiceAssignStream: {
        if (c.index >= m_voices.size()) {
            return;
        }
        Voice& v = m_voices[c.index];
        if (v.stream != nullptr) {
            v.stream->consumerActive.store(false, std::memory_order_release);
        }
        v = Voice{};
        v.volume.reset(1.f);
        v.generation = c.generation;
        v.assigned = true;
        v.oneShot = false;
        v.stream = static_cast<StreamRuntime*>(const_cast<void*>(c.ptr));
        if (v.stream != nullptr) {
            v.loop = v.stream->loop.load(std::memory_order_relaxed);
        }
        v.bus = c.aux < m_buses.size() && m_buses[c.aux].active ? c.aux : 0;
        publish(c.index);
        return;
    }
    case CmdType::ClipRelease: {
        for (u32 i = 0; i < m_voices.size(); ++i) {
            Voice& v = m_voices[i];
            if (v.clip == c.ptr) {
                endVoice(v);
                v.clip = nullptr;
                publish(i);
            }
        }
        m_clipAck.store(c.frame, std::memory_order_release); // 이 순번까지의 클립은 이제 쓰지 않는다
        return;
    }
    case CmdType::StreamRelease: {
        for (u32 i = 0; i < m_voices.size(); ++i) {
            Voice& v = m_voices[i];
            if (v.stream == c.ptr) {
                endVoice(v);
                v.stream = nullptr;
                publish(i);
            }
        }
        m_streamAck.store(c.frame, std::memory_order_release); // 이 순번까지의 스트림은 이제 쓰지 않는다
        return;
    }
    case CmdType::BusCreate:
        if (c.index < m_buses.size() && c.index != 0) {
            Bus& b = m_buses[c.index];
            b.active = true;
            b.mute = false;
            b.solo = false;
            b.parent = c.aux < m_buses.size() && m_buses[c.aux].active ? c.aux : 0;
            b.volume.reset(1.f);
            b.prevGain = 1.f;
            rebuildBusOrder();
        }
        return;
    case CmdType::BusDestroy:
        if (c.index < m_buses.size() && c.index != 0 && m_buses[c.index].active) {
            const u32 parent = m_buses[c.index].parent;
            for (Bus& b : m_buses) {
                if (b.active && b.parent == c.index) {
                    b.parent = parent;
                }
            }
            for (Voice& v : m_voices) {
                if (v.bus == c.index) {
                    v.bus = parent;
                }
            }
            m_buses[c.index].active = false;
            rebuildBusOrder();
        }
        return;
    case CmdType::BusParent:
        if (c.index < m_buses.size() && c.index != 0 && c.aux < m_buses.size() && m_buses[c.aux].active) {
            m_buses[c.index].parent = c.aux;
            rebuildBusOrder();
        }
        return;
    case CmdType::BusVolume:
        if (c.index < m_buses.size()) {
            m_buses[c.index].volume.setTarget(std::clamp(finiteOr(c.f[0], 1.f), 0.f, 4.f), rampFrames(c.f[1]));
        }
        return;
    case CmdType::BusMute:
        if (c.index < m_buses.size()) {
            m_buses[c.index].mute = c.flag != 0;
        }
        return;
    case CmdType::BusSolo:
        if (c.index < m_buses.size()) {
            m_buses[c.index].solo = c.flag != 0;
            rebuildBusOrder();
        }
        return;
    case CmdType::ListenerPose:
        m_listener.position = {c.f[0], c.f[1], c.f[2]};
        m_listener.forward = {c.f[3], c.f[4], c.f[5]};
        m_listenerRight = spatial::listenerRight(m_listener.forward, m_listener.up);
        return;
    case CmdType::ListenerMotion:
        m_listener.up = {c.f[0], c.f[1], c.f[2]};
        m_listener.velocity = {c.f[3], c.f[4], c.f[5]};
        m_listener.volume = std::clamp(finiteOr(c.f[6], 1.f), 0.f, 4.f);
        m_listenerRight = spatial::listenerRight(m_listener.forward, m_listener.up);
        return;
    case CmdType::ResetMeters:
        for (usize i = 0; i < m_buses.size(); ++i) {
            m_busPub[i].hold[0].store(0.f, std::memory_order_relaxed);
            m_busPub[i].hold[1].store(0.f, std::memory_order_relaxed);
            m_busPub[i].clipped.store(0, std::memory_order_relaxed);
        }
        return;
    case CmdType::SetPaused:
        m_paused = c.flag != 0;
        return;
    default:
        break;
    }

    // --- 목소리 명령 ---
    Voice* vp = voiceAt(c.index, c.generation);
    if (vp == nullptr) {
        return; // 지난 세대 · 해제된 목소리
    }
    Voice& v = *vp;
    switch (c.type) {
    case CmdType::VoicePlay:
        if ((v.clip == nullptr || v.clip->frames == 0) && v.stream == nullptr) {
            break;
        }
        if (v.state != PublishedState::Paused || c.flag != 0) { // flag: 처음부터 (restart)
            v.cursor = 0.0;
            v.streamFrac = 0.0;
            v.hasStreamPrev = false;
            v.fadeGain = 1.f;
            v.fadeFramesLeft = 0;
            v.stopAfterFade = false;
        }
        if (v.stream != nullptr) {
            v.stream->consumerActive.store(true, std::memory_order_release);
        }
        v.startFrame = c.frame;
        v.state = PublishedState::Playing;
        v.started = false;
        break;
    case CmdType::VoicePause:
        if (v.state == PublishedState::Playing || v.state == PublishedState::Virtual) {
            v.state = PublishedState::Paused;
            v.started = false;
            if (v.stream != nullptr) {
                v.stream->consumerActive.store(false, std::memory_order_release);
            }
        }
        break;
    case CmdType::VoiceResume:
        if (v.state == PublishedState::Paused) {
            v.state = PublishedState::Playing;
            v.startFrame = 0;
            if (v.stream != nullptr) {
                v.stream->consumerActive.store(true, std::memory_order_release);
            }
        }
        break;
    case CmdType::VoiceStop:
        if ((v.state == PublishedState::Playing || v.state == PublishedState::Virtual) && v.started) {
            const u32 n = std::max<u32>(rampFrames(kStopDeclickSeconds), 1);
            v.fadeStep = -v.fadeGain / static_cast<f32>(n);
            v.fadeFramesLeft = n;
            v.stopAfterFade = true;
        } else {
            endVoice(v);
            if (!v.oneShot) {
                v.state = PublishedState::Stopped;
            }
        }
        break;
    case CmdType::VoiceSeek:
        if (v.clip != nullptr) {
            v.cursor = static_cast<f64>(std::min<u64>(c.frame, v.clip->frames));
        }
        break;
    case CmdType::VoiceLoop:
        v.loop = c.flag != 0;
        break;
    case CmdType::VoiceLoopRegion:
        v.loopBegin = c.frame;
        v.loopEnd = static_cast<u64>(c.aux) | (static_cast<u64>(c.pad) << 32);
        if (v.loopEnd != 0 && v.loopEnd <= v.loopBegin) {
            v.loopEnd = 0;
            v.loopBegin = 0;
        }
        break;
    case CmdType::VoiceVolume: {
        const f32 value = std::clamp(finiteOr(c.f[0], 1.f), 0.f, 4.f);
        const u32 ramp = rampFrames(c.f[1]);
        if (!v.started || ramp == 0) {
            v.volume.reset(value);
        } else {
            v.volume.setTarget(value, ramp);
        }
        break;
    }
    case CmdType::VoicePitch:
        v.pitch = std::clamp(finiteOr(c.f[0], 1.f), 0.01f, 16.f);
        break;
    case CmdType::VoicePan:
        v.pan = std::clamp(finiteOr(c.f[0], 0.f), -1.f, 1.f);
        break;
    case CmdType::VoiceMute:
        v.mute = c.flag != 0;
        break;
    case CmdType::VoicePriority:
        v.priority = static_cast<i32>(c.aux);
        break;
    case CmdType::VoiceBus:
        v.bus = c.aux < m_buses.size() && m_buses[c.aux].active ? c.aux : 0;
        break;
    case CmdType::VoiceFade: {
        if (c.f[0] >= 0.f) {
            v.fadeGain = std::clamp(c.f[0], 0.f, 1.f);
        }
        const f32 target = std::clamp(finiteOr(c.f[1], 1.f), 0.f, 1.f);
        const u64 n = c.frame;
        if (n == 0) {
            v.fadeGain = target;
            v.fadeFramesLeft = 0;
            if (c.flag != 0 && target <= 0.f) {
                endVoice(v);
            }
        } else {
            v.fadeStep = (target - v.fadeGain) / static_cast<f32>(n);
            v.fadeFramesLeft = n;
            v.stopAfterFade = c.flag != 0 && target <= 0.f;
        }
        break;
    }
    case CmdType::VoicePosition:
        v.position = {c.f[0], c.f[1], c.f[2]};
        v.spatial = true;
        break;
    case CmdType::VoiceVelocity:
        v.velocity = {c.f[0], c.f[1], c.f[2]};
        break;
    case CmdType::VoiceSpatial:
        v.settings.model = static_cast<DistanceModel>(c.aux);
        v.settings.minDistance = c.f[0];
        v.settings.maxDistance = c.f[1];
        v.settings.rolloff = c.f[2];
        v.settings.spatialBlend = std::clamp(finiteOr(c.f[3], 1.f), 0.f, 1.f);
        v.settings.dopplerFactor = std::max(finiteOr(c.f[4], 0.f), 0.f);
        v.settings.speedOfSound = c.f[5] > 0.f ? c.f[5] : 343.3f;
        break;
    case CmdType::VoiceSpatialEnable:
        v.spatial = c.flag != 0;
        break;
    case CmdType::VoiceRelease:
        if (v.stream != nullptr) {
            v.stream->consumerActive.store(false, std::memory_order_release);
        }
        v.assigned = false;
        v.state = PublishedState::Ended;
        v.clip = nullptr;
        v.stream = nullptr;
        v.started = false;
        break;
    default:
        break;
    }
    publish(c.index);
}

void Mixer::rebuildBusOrder() noexcept {
    const u32 n = static_cast<u32>(m_buses.size());
    // 깊이 (마스터 0) — 부모 사슬은 제어 쪽이 순환 없이 유지한다. 그래도 n 단계에서 끊는다
    m_busOrderCount = 0;
    m_anySolo = false;
    for (u32 i = 0; i < n; ++i) {
        if (m_buses[i].active && m_buses[i].solo) {
            m_anySolo = true;
        }
    }
    for (u32 i = 0; i < n; ++i) {
        Bus& b = m_buses[i];
        b.audible = !m_anySolo;
        b.passes = true;
    }
    if (m_anySolo) {
        for (u32 i = 0; i < n; ++i) {
            if (!m_buses[i].active) {
                continue;
            }
            // 자기 또는 조상이 솔로면 들린다
            u32 at = i;
            for (u32 step = 0; step < n; ++step) {
                if (m_buses[at].solo) {
                    m_buses[i].audible = true;
                    break;
                }
                if (at == 0) {
                    break;
                }
                at = m_buses[at].parent;
            }
        }
        for (u32 i = 0; i < n; ++i) {
            m_buses[i].passes = m_buses[i].audible || i == 0;
        }
        // 솔로 버스의 조상은 신호를 넘긴다
        for (u32 i = 0; i < n; ++i) {
            if (!m_buses[i].active || !m_buses[i].solo) {
                continue;
            }
            u32 at = m_buses[i].parent;
            for (u32 step = 0; step < n && at != 0; ++step) {
                m_buses[at].passes = true;
                at = m_buses[at].parent;
            }
        }
    }
    // 마스터 아닌 활성 버스를 깊이 내림차순으로 (삽입 정렬 — 할당 없음)
    auto depthOf = [&](u32 i) {
        u32 d = 0;
        u32 at = i;
        while (at != 0 && d < n) {
            at = m_buses[at].parent;
            ++d;
        }
        return d;
    };
    for (u32 i = 1; i < n; ++i) {
        if (!m_buses[i].active) {
            continue;
        }
        const u32 d = depthOf(i);
        u32 pos = m_busOrderCount;
        while (pos > 0 && depthOf(m_busOrder[pos - 1]) < d) {
            m_busOrder[pos] = m_busOrder[pos - 1];
            --pos;
        }
        m_busOrder[pos] = i;
        ++m_busOrderCount;
    }
}

void Mixer::computeGains(const Voice& v, f32& left, f32& right, f32& distanceGain) const noexcept {
    const u16 srcCh = v.clip != nullptr ? v.clip->channels : (v.stream != nullptr ? v.stream->channels : 1);
    const bool stereoClip = srcCh >= 2;
    f32 l2 = 1.f;
    f32 r2 = 1.f;
    if (stereoClip) {
        spatial::balancePan(v.pan, l2, r2);
    } else {
        spatial::equalPowerPan(v.pan, l2, r2);
    }
    distanceGain = 1.f;
    if (!v.spatial) {
        left = l2;
        right = r2;
        return;
    }
    const f32 blend = v.settings.spatialBlend;
    const f32 d = axiontela::length(v.position - m_listener.position);
    const f32 dg = spatial::distanceGain(v.settings.model, d, v.settings.minDistance, v.settings.maxDistance,
                                         v.settings.rolloff);
    const f32 az = spatial::azimuthPan(m_listener.position, m_listenerRight, v.position);
    f32 l3 = 1.f;
    f32 r3 = 1.f;
    if (stereoClip) {
        spatial::balancePan(az, l3, r3);
    } else {
        spatial::equalPowerPan(az, l3, r3);
    }
    left = l2 + (l3 - l2) * blend;
    right = r2 + (r3 - r2) * blend;
    distanceGain = 1.f + (dg - 1.f) * blend;
}

void Mixer::selectAudible(u32 frames) noexcept {
    u32 count = 0;
    u32 active = 0;
    u32 virt = 0;
    for (u32 i = 0; i < m_voices.size(); ++i) {
        Voice& v = m_voices[i];
        if (!v.assigned || (v.clip == nullptr && v.stream == nullptr) ||
            (v.state != PublishedState::Playing && v.state != PublishedState::Virtual)) {
            continue;
        }
        ++active;
        f32 l = 1.f;
        f32 r = 1.f;
        f32 dist = 1.f;
        computeGains(v, l, r, dist);
        v.dopplerPitch = v.spatial ? spatial::dopplerPitch(m_listener.position, m_listener.velocity, v.position,
                                                           v.velocity, v.settings.dopplerFactor,
                                                           v.settings.speedOfSound)
                                   : 1.f;
        const Bus& bus = m_buses[v.bus];
        const f32 g = (v.mute || !bus.audible ? 0.f : 1.f) * m_listener.volume * dist;
        const f32 fadeEnd = v.fadeFramesLeft > 0 ? std::clamp(v.fadeGain + v.fadeStep * static_cast<f32>(
                                                                  std::min<u64>(v.fadeFramesLeft, frames)),
                                                              0.f, 1.f)
                                                 : v.fadeGain;
        const f32 endGain = g * v.volume.valueAfter(frames) * fadeEnd;
        const f32 startGain = g * v.volume.current() * v.fadeGain;
        v.targetL = endGain * l;
        v.targetR = endGain * r;
        v.startL = startGain * l;
        v.startR = startGain * r;
        v.audibility = std::max(v.targetL, v.targetR);
        // 공간 감쇠로 아주 작아진 소리 · 무음 (mute 포함) 은 믹스하지 않고 진행만 (가상화 · 무음 건너뛰기)
        const bool silent = v.audibility <= 0.f && (!v.started || (v.prevL <= 0.f && v.prevR <= 0.f));
        v.isVirtual = silent || (v.spatial && v.audibility < m_virtualThreshold && v.fadeFramesLeft == 0);
        if (!v.isVirtual) {
            m_candidates[count++] = i;
        } else if (!silent) {
            ++virt;
        }
    }
    if (count > m_maxAudible) {
        auto first = m_candidates.begin();
        auto nth = first + m_maxAudible;
        auto last = first + count;
        std::nth_element(first, nth, last, [&](u32 a, u32 b) {
            const Voice& va = m_voices[a];
            const Voice& vb = m_voices[b];
            if (va.priority != vb.priority) {
                return va.priority > vb.priority;
            }
            return va.audibility > vb.audibility;
        });
        for (auto it = nth; it != last; ++it) {
            m_voices[*it].isVirtual = true;
            ++virt;
        }
    }
    const u32 audible = count > m_maxAudible ? m_maxAudible : count;
    m_activeCount.store(active, std::memory_order_relaxed);
    m_audibleCount.store(audible, std::memory_order_relaxed);
    m_virtualCount.store(virt, std::memory_order_relaxed);
}

void Mixer::advanceVirtual(Voice& v, u32 frames) noexcept {
    if (v.stream != nullptr) {
        const f64 step = effectiveStep(v);
        const u32 consume = std::min<u32>(static_cast<u32>(std::max(1.0, step * frames)), m_blockMax * 4);
        const auto r = v.stream->readFrames(m_streamScratch.data(), consume);
        if (r.ended || r.error) {
            endVoice(v);
            return;
        }
        v.volume.skip(frames);
        v.started = false;
        v.prevL = v.prevR = 0.f;
        return;
    }
    const u64 end = loopEndOf(v);
    v.cursor += effectiveStep(v) * frames;
    if (v.cursor >= static_cast<f64>(end)) {
        if (v.loop && end > v.loopBegin) {
            const f64 begin = static_cast<f64>(std::min(v.loopBegin, end - 1));
            v.cursor = begin + std::fmod(v.cursor - begin, static_cast<f64>(end) - begin);
        } else {
            endVoice(v);
            return;
        }
    }
    if (v.fadeFramesLeft > 0) {
        const u64 n = std::min<u64>(v.fadeFramesLeft, frames);
        v.fadeGain = std::clamp(v.fadeGain + v.fadeStep * static_cast<f32>(n), 0.f, 1.f);
        v.fadeFramesLeft -= n;
        if (v.fadeFramesLeft == 0 && v.stopAfterFade) {
            endVoice(v);
            return;
        }
    }
    v.volume.skip(frames);
    v.started = false; // 다시 들릴 때 램프 없이 시작 (가상 동안의 이득은 모른다)
    v.prevL = v.prevR = 0.f;
}

// 이득은 rampLen 프레임 동안 (gL0, gR0) → (gL1, gR1) 직선, 그 뒤로는 (gL1, gR1) 유지 (블록 중간에 끝나는 페이드)
void Mixer::renderVoice(Voice& v, f32* dst, u32 offset, u32 frames, u32 rampLen, f32 gL0, f32 gR0, f32 gL1,
                        f32 gR1) noexcept {
    const ClipData& clip = *v.clip;
    const f32* pcm = clip.samples.data();
    const u16 cc = clip.channels;
    const u16 oc = m_channels;
    const u64 end = loopEndOf(v);
    const u64 begin = v.loop ? std::min(v.loopBegin, end > 0 ? end - 1 : 0) : 0;
    const f64 step = effectiveStep(v);
    const bool cubic = m_config.resampleQuality == ResampleQuality::Cubic;
    rampLen = std::min(rampLen, frames);
    const f32 inv = rampLen > 0 ? 1.f / static_cast<f32>(rampLen) : 0.f;
    const f32 dL = (gL1 - gL0) * inv;
    const f32 dR = (gR1 - gR0) * inv;
    f32* out = dst + static_cast<usize>(offset) * oc;

    auto wrap = [&](u64 i) -> u64 {
        if (i < end) {
            return i;
        }
        if (!v.loop || end <= begin) {
            return end - 1;
        }
        return begin + (i - begin) % (end - begin);
    };
    auto sampleL = [&](u64 i) { return pcm[i * cc]; };
    auto sampleR = [&](u64 i) { return cc >= 2 ? pcm[i * cc + 1] : pcm[i * cc]; };

    for (u32 f = 0; f < frames; ++f) {
        if (v.cursor >= static_cast<f64>(end)) {
            if (v.loop && end > begin) {
                v.cursor = static_cast<f64>(begin) +
                           std::fmod(v.cursor - static_cast<f64>(begin), static_cast<f64>(end - begin));
            } else {
                endVoice(v);
                return;
            }
        }
        const u64 i0 = static_cast<u64>(v.cursor);
        const f32 t = static_cast<f32>(v.cursor - static_cast<f64>(i0));
        f32 l;
        f32 r;
        if (t == 0.f) {
            l = sampleL(i0);
            r = sampleR(i0);
        } else {
            const u64 i1 = wrap(i0 + 1);
            if (cubic) {
                const u64 im1 = i0 > begin ? i0 - 1 : (v.loop ? end - 1 : i0);
                const u64 i2 = wrap(i0 + 2);
                l = dsp::cubicInterpolate(sampleL(im1), sampleL(i0), sampleL(i1), sampleL(i2), t);
                r = cc >= 2 ? dsp::cubicInterpolate(sampleR(im1), sampleR(i0), sampleR(i1), sampleR(i2), t) : l;
            } else {
                const f32 l0 = sampleL(i0);
                l = l0 + (sampleL(i1) - l0) * t;
                if (cc >= 2) {
                    const f32 r0 = sampleR(i0);
                    r = r0 + (sampleR(i1) - r0) * t;
                } else {
                    r = l;
                }
            }
        }
        const f32 k = static_cast<f32>(std::min(f, rampLen));
        const f32 gl = gL0 + dL * k;
        const f32 gr = gR0 + dR * k;
        f32* o = out + static_cast<usize>(f) * oc;
        if (oc == 1) {
            o[0] += (l * gl + r * gr) * 0.5f;
        } else {
            o[0] += l * gl;
            o[1] += r * gr;
        }
        v.cursor += step;
    }
}

void Mixer::renderStreamVoice(Voice& v, f32* dst, u32 offset, u32 frames, u32 rampLen, f32 gL0, f32 gR0, f32 gL1,
                              f32 gR1) noexcept {
    StreamRuntime& st = *v.stream;
    const u16 cc = st.channels;
    const u16 oc = m_channels;
    const f64 step = effectiveStep(v);
    rampLen = std::min(rampLen, frames);
    const f32 inv = rampLen > 0 ? 1.f / static_cast<f32>(rampLen) : 0.f;
    const f32 dL = (gL1 - gL0) * inv;
    const f32 dR = (gR1 - gR0) * inv;
    f32* out = dst + static_cast<usize>(offset) * oc;

    // 1:1 경로 (같은 표본율 · pitch=1 · doppler=1)
    if (std::fabs(step - 1.0) < 1e-6) {
        const auto rr = st.readFrames(m_streamScratch.data(), frames);
        const f32* pcm = m_streamScratch.data();
        const u32 n = rr.ended ? rr.frames : frames;
        for (u32 f = 0; f < n; ++f) {
            const f32 l = pcm[static_cast<usize>(f) * cc];
            const f32 r = cc >= 2 ? pcm[static_cast<usize>(f) * cc + 1] : l;
            const f32 k = static_cast<f32>(std::min(f, rampLen));
            const f32 gl = gL0 + dL * k;
            const f32 gr = gR0 + dR * k;
            f32* o = out + static_cast<usize>(f) * oc;
            if (oc == 1) {
                o[0] += (l * gl + r * gr) * 0.5f;
            } else {
                o[0] += l * gl;
                o[1] += r * gr;
            }
        }
        if (n > 0) {
            v.streamPrevL = pcm[static_cast<usize>(n - 1) * cc];
            v.streamPrevR = cc >= 2 ? pcm[static_cast<usize>(n - 1) * cc + 1] : v.streamPrevL;
            v.hasStreamPrev = true;
        }
        if (rr.ended || rr.error) {
            endVoice(v);
        }
        return;
    }

    // 리샘플 경로 (선형 보간, 스크래치 버퍼 한도 내)
    const u32 maxRead = static_cast<u32>(m_streamScratch.size() / std::max<u16>(cc, 1));
    const u32 need = std::clamp<u32>(static_cast<u32>(std::ceil(v.streamFrac + step * frames)) + 1, 1, maxRead);
    const auto rr = st.readFrames(m_streamScratch.data(), need);
    const f32* pcm = m_streamScratch.data();
    const u32 avail = rr.ended ? rr.frames : need;
    if (avail == 0) {
        if (rr.ended || rr.error) {
            endVoice(v);
        }
        return;
    }
    f64 pos = v.streamFrac;
    for (u32 f = 0; f < frames; ++f) {
        const u32 i0 = static_cast<u32>(pos);
        if (i0 >= avail) {
            if (rr.ended || rr.error) {
                endVoice(v);
                return;
            }
            break;
        }
        const u32 i1 = std::min(i0 + 1, avail - 1);
        const f32 t = static_cast<f32>(pos - static_cast<f64>(i0));
        const f32 l0 = pcm[static_cast<usize>(i0) * cc];
        const f32 l1 = pcm[static_cast<usize>(i1) * cc];
        const f32 l = l0 + (l1 - l0) * t;
        f32 r = l;
        if (cc >= 2) {
            const f32 r0 = pcm[static_cast<usize>(i0) * cc + 1];
            const f32 r1 = pcm[static_cast<usize>(i1) * cc + 1];
            r = r0 + (r1 - r0) * t;
        }
        const f32 k = static_cast<f32>(std::min(f, rampLen));
        const f32 gl = gL0 + dL * k;
        const f32 gr = gR0 + dR * k;
        f32* o = out + static_cast<usize>(f) * oc;
        if (oc == 1) {
            o[0] += (l * gl + r * gr) * 0.5f;
        } else {
            o[0] += l * gl;
            o[1] += r * gr;
        }
        pos += step;
    }
    v.streamFrac = pos - std::floor(pos);
    if (rr.ended || rr.error) {
        endVoice(v);
    }
}

void Mixer::render(f32* out, u32 frames) noexcept {
    u32 done = 0;
    while (done < frames) {
        const u32 n = std::min(frames - done, m_blockMax);
        renderBlock(out + static_cast<usize>(done) * m_channels, n);
        done += n;
    }
    for (u32 i = 0; i < m_voices.size(); ++i) {
        if (m_voices[i].assigned || m_voices[i].state == PublishedState::Ended) {
            publish(i);
        }
    }
    m_appliedSeq.store(m_appliedLocal, std::memory_order_release);
    m_clock.store(m_blockStart, std::memory_order_release);
}

void Mixer::renderBlock(f32* out, u32 n) noexcept {
    const usize samples = static_cast<usize>(n) * m_channels;
    if (m_paused) {
        std::fill(out, out + samples, 0.f);
        return;
    }
    // 1. 버스 버퍼 비우기
    for (Bus& b : m_buses) {
        if (b.active) {
            std::fill(b.buffer, b.buffer + samples, 0.f);
            b.hasSignal = false;
        }
    }
    // 2. 가청 목소리 고르기 · 목소리 렌더
    selectAudible(n);
    for (Voice& v : m_voices) {
        if (!v.assigned || ((v.clip == nullptr || v.clip->frames == 0) && v.stream == nullptr) ||
            (v.state != PublishedState::Playing && v.state != PublishedState::Virtual)) {
            continue;
        }
        // 예약 시작
        u32 offset = 0;
        if (v.startFrame > m_blockStart) {
            if (v.startFrame >= m_blockStart + n) {
                continue; // 아직
            }
            offset = static_cast<u32>(v.startFrame - m_blockStart);
        }
        v.startFrame = 0;
        const u32 len = n - offset;
        if (v.isVirtual) {
            v.state = PublishedState::Virtual;
            advanceVirtual(v, len);
            continue;
        }
        v.state = PublishedState::Playing;
        const f32 g0L = v.started ? v.prevL : v.startL;
        const f32 g0R = v.started ? v.prevR : v.startR;
        Bus& bus = m_buses[m_buses[v.bus].active ? v.bus : 0];
        // 페이드가 이 블록 안에서 끝나면 램프도 거기서 끝난다 (4 ms 디클릭이 블록 길이로 늘어나지 않게)
        const u32 rampLen = v.fadeFramesLeft > 0 && v.fadeFramesLeft < len ? static_cast<u32>(v.fadeFramesLeft) : len;
        if (v.stream != nullptr) {
            renderStreamVoice(v, bus.buffer, offset, len, rampLen, g0L, g0R, v.targetL, v.targetR);
        } else {
            renderVoice(v, bus.buffer, offset, len, rampLen, g0L, g0R, v.targetL, v.targetR);
        }
        bus.hasSignal = true;
        if (v.state != PublishedState::Playing) {
            continue; // 이번 블록에 끝났다
        }
        v.prevL = v.targetL;
        v.prevR = v.targetR;
        v.started = true;
        v.volume.skip(len);
        if (v.fadeFramesLeft > 0) {
            const u64 k = std::min<u64>(v.fadeFramesLeft, len);
            v.fadeGain = std::clamp(v.fadeGain + v.fadeStep * static_cast<f32>(k), 0.f, 1.f);
            v.fadeFramesLeft -= k;
            if (v.fadeFramesLeft == 0 && v.stopAfterFade) {
                endVoice(v);
            }
        }
    }
    // 3. 버스: 자식 → 부모 (이득 램프 · 측정 · 부모에 더하기)
    auto processBus = [&](u32 index) {
        Bus& b = m_buses[index];
        const f32 g0 = b.prevGain;
        b.volume.skip(n);
        const f32 g1 = b.mute ? 0.f : b.volume.current();
        b.prevGain = g1;
        BusPublic& pub = m_busPub[index];
        if (!b.hasSignal) {
            pub.peak[0].store(0.f, std::memory_order_relaxed);
            pub.peak[1].store(0.f, std::memory_order_relaxed);
            pub.rms[0].store(0.f, std::memory_order_relaxed);
            pub.rms[1].store(0.f, std::memory_order_relaxed);
            return;
        }
        const f32 d = (g1 - g0) / static_cast<f32>(n);
        const u16 ch = m_channels;
        if (g0 == g1) {
            dsp::simd::applyGain(b.buffer, g1, samples);
        } else {
            for (u32 f = 0; f < n; ++f) {
                const f32 g = g0 + d * static_cast<f32>(f);
                for (u16 c = 0; c < ch; ++c) {
                    b.buffer[static_cast<usize>(f) * ch + c] *= g;
                }
            }
        }
        // 측정 (앞 두 채널)
        f32 pk[2] = {0.f, 0.f};
        f64 sq[2] = {0.0, 0.0};
        u64 clipped = 0;
        for (u32 f = 0; f < n; ++f) {
            for (u16 c = 0; c < ch; ++c) {
                const f32 s = b.buffer[static_cast<usize>(f) * ch + c];
                const f32 a = std::fabs(s);
                if (a > 1.f) {
                    ++clipped;
                }
                if (c < 2) {
                    pk[c] = a > pk[c] ? a : pk[c];
                    sq[c] += static_cast<f64>(s) * s;
                }
            }
        }
        if (ch == 1) {
            pk[1] = pk[0];
            sq[1] = sq[0];
        }
        for (int c = 0; c < 2; ++c) {
            pub.peak[c].store(pk[c], std::memory_order_relaxed);
            pub.rms[c].store(static_cast<f32>(std::sqrt(sq[c] / n)), std::memory_order_relaxed);
            if (pk[c] > pub.hold[c].load(std::memory_order_relaxed)) {
                pub.hold[c].store(pk[c], std::memory_order_relaxed);
            }
        }
        if (clipped != 0) {
            pub.clipped.fetch_add(clipped, std::memory_order_relaxed);
        }
        if (index != 0 && b.passes) {
            Bus& parent = m_buses[m_buses[b.parent].active ? b.parent : 0];
            dsp::simd::mixAdd(parent.buffer, b.buffer, 1.f, samples);
            parent.hasSignal = true;
        }
    };
    for (u32 k = 0; k < m_busOrderCount; ++k) {
        processBus(m_busOrder[k]);
    }
    processBus(0);
    // 4. 마스터 → 출력
    const Bus& master = m_buses[0];
    std::memcpy(out, master.buffer, samples * sizeof(f32));
    if (m_config.masterLimiter) {
        m_limiter.processInterleaved(out, n, m_channels);
    } else {
        for (usize i = 0; i < samples; ++i) {
            const f32 s = out[i];
            out[i] = std::isfinite(s) ? std::clamp(s, -1.f, 1.f) : 0.f;
        }
    }
    m_blockStart += n;
}

} // namespace sonoryta::detail
