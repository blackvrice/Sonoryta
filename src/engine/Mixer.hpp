#pragma once
// 내부: 오디오 스레드 쪽 믹서. 제어 스레드와는 설정 가능한 잠금 없는 SPSC 명령 큐와 원자 변수로만 만난다.
// 이 파일의 모든 render · apply 경로는 실시간 안전 — 할당 · 잠금 · 예외 · 로그 없음.

#include <algorithm>
#include <atomic>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "engine/StreamScheduler.hpp"
#include "sonoryta/dsp/Dynamics.hpp"
#include "sonoryta/engine/AudioEngine.hpp"

namespace sonoryta::detail {

struct ClipData {
    std::string name;
    u32 sampleRate = 0;
    u16 channels = 0;
    u64 frames = 0;
    std::vector<f32> samples; // 엇갈림 — 만든 뒤 바뀌지 않는다 (불변)
};

enum class CmdType : u8 {
    VoiceAssign,
    VoiceAssignStream,
    VoicePlay,
    VoicePause,
    VoiceResume,
    VoiceStop,
    VoiceSeek,
    VoiceLoop,
    VoiceLoopRegion,
    VoiceVolume,
    VoicePitch,
    VoicePan,
    VoiceMute,
    VoicePriority,
    VoiceBus,
    VoiceFade,
    VoicePosition,
    VoiceVelocity,
    VoiceSpatial,
    VoiceSpatialEnable,
    VoiceRelease,
    ClipRelease,
    StreamRelease,
    BusCreate,
    BusDestroy,
    BusParent,
    BusVolume,
    BusMute,
    BusSolo,
    ListenerPose,
    ListenerMotion,
    ResetMeters,
    SetPaused,
};

// 64 바이트 — 복사만으로 옮긴다 (할당 없음)
struct Command {
    CmdType type = CmdType::VoicePlay;
    u8 flag = 0;
    u16 pad = 0;
    u32 index = 0;
    u32 generation = 0;
    u32 aux = 0;
    u64 frame = 0;
    f32 f[8] = {};
    const void* ptr = nullptr;
};
static_assert(sizeof(Command) <= 64);

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)
#endif

// 런타임 설정 가능한 잠금 없는 SPSC 명령 큐 (생성 시 1 회 할당, 실행 중 0 할당 · 0 잠금).
class CommandQueue {
public:
    explicit CommandQueue(u32 requestedCapacity = 8192) {
        u32 cap = 256;
        const u32 clamped = std::clamp<u32>(requestedCapacity, 256, 262'144);
        while (cap < clamped) {
            cap <<= 1;
        }
        m_mask = cap - 1;
        m_slots.resize(cap);
    }

    CommandQueue(const CommandQueue&) = delete;
    CommandQueue& operator=(const CommandQueue&) = delete;

    [[nodiscard]] u32 capacity() const noexcept { return m_mask; }

    bool tryPush(const Command& c) noexcept {
        const u32 head = m_head.load(std::memory_order_relaxed);
        const u32 next = (head + 1) & m_mask;
        if (next == m_tail.load(std::memory_order_acquire)) {
            return false;
        }
        m_slots[head] = c;
        m_head.store(next, std::memory_order_release);
        const u32 depth = (next - m_tail.load(std::memory_order_relaxed)) & m_mask;
        u32 prevPeak = m_peak.load(std::memory_order_relaxed);
        while (depth > prevPeak && !m_peak.compare_exchange_weak(prevPeak, depth, std::memory_order_relaxed)) {}
        return true;
    }

    [[nodiscard]] std::optional<Command> tryPop() noexcept {
        const u32 tail = m_tail.load(std::memory_order_relaxed);
        if (tail == m_head.load(std::memory_order_acquire)) {
            return std::nullopt;
        }
        Command out = m_slots[tail];
        m_tail.store((tail + 1) & m_mask, std::memory_order_release);
        return out;
    }

    [[nodiscard]] u32 sizeApprox() const noexcept {
        const u32 head = m_head.load(std::memory_order_acquire);
        const u32 tail = m_tail.load(std::memory_order_acquire);
        return (head - tail) & m_mask;
    }

    [[nodiscard]] u32 peakSize() const noexcept { return m_peak.load(std::memory_order_relaxed); }
    void resetPeak() noexcept { m_peak.store(0, std::memory_order_relaxed); }

private:
    u32 m_mask = 0;
    std::vector<Command> m_slots;
    alignas(64) std::atomic<u32> m_head{0};
    alignas(64) std::atomic<u32> m_tail{0};
    alignas(64) std::atomic<u32> m_peak{0};
    static_assert(std::atomic<u32>::is_always_lock_free, "CommandQueue requires lock-free u32 atomics");
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

// 오디오 → 제어: 목소리마다 공개 상태
enum class PublishedState : u8 { Stopped = 0, Playing, Paused, Virtual, Ended };

struct VoicePublic {
    std::atomic<u64> stateGen{0}; // (generation << 8) | PublishedState
    std::atomic<u64> position{0};
};

struct BusPublic {
    std::atomic<f32> peak[2] = {};
    std::atomic<f32> rms[2] = {};
    std::atomic<f32> hold[2] = {};
    std::atomic<u64> clipped{0};
};
static_assert(std::atomic<u64>::is_always_lock_free, "Mixer requires lock-free u64 atomics");
static_assert(std::atomic<u32>::is_always_lock_free, "Mixer requires lock-free u32 atomics");
static_assert(std::atomic<f32>::is_always_lock_free, "Mixer requires lock-free f32 atomics");

// 콜백 시간 분포 (1 µs 칸, 10 ms 까지 + 넘침 칸)
struct CallbackHistogram {
    static constexpr usize kBuckets = 10'000;
    std::unique_ptr<std::atomic<u32>[]> buckets{new std::atomic<u32>[kBuckets + 1]{}};
    std::atomic<u64> count{0};
    std::atomic<u64> totalNs{0};
    std::atomic<u64> minNs{std::numeric_limits<u64>::max()};
    std::atomic<u64> maxNs{0};
    std::atomic<u64> overruns{0};
    std::atomic<u64> frames{0};

    void record(u64 ns, u64 periodNs, u32 frameCount) noexcept;
    void reset() noexcept;
    [[nodiscard]] f64 percentileUs(f64 p) const noexcept;
    [[nodiscard]] f64 minUs() const noexcept;
};

class Mixer {
public:
    Mixer(const EngineConfig& config, u32 sampleRate);

    // 오디오 스레드 (또는 시작 전 · 멈춘 뒤의 제어 스레드)
    void applyCommand(const Command& c) noexcept;
    void drainCommands(CommandQueue& queue) noexcept;
    void render(f32* out, u32 frames) noexcept;

    // 장치가 바뀌어 표본율이 달라질 때 (오디오 스레드가 없을 때만)
    void setSampleRate(u32 rate) noexcept;

    // 공개 상태 (아무 스레드)
    [[nodiscard]] const VoicePublic& voicePublic(u32 i) const noexcept { return m_voicePub[i]; }
    [[nodiscard]] const BusPublic& busPublic(u32 i) const noexcept { return m_busPub[i]; }
    [[nodiscard]] u64 frameClock() const noexcept { return m_clock.load(std::memory_order_acquire); }
    [[nodiscard]] u64 releasedClipSeq() const noexcept { return m_clipAck.load(std::memory_order_acquire); }
    [[nodiscard]] u64 releasedStreamSeq() const noexcept { return m_streamAck.load(std::memory_order_acquire); }
    [[nodiscard]] u32 activeVoices() const noexcept { return m_activeCount.load(std::memory_order_relaxed); }
    [[nodiscard]] u32 audibleVoices() const noexcept { return m_audibleCount.load(std::memory_order_relaxed); }
    [[nodiscard]] u32 virtualVoices() const noexcept { return m_virtualCount.load(std::memory_order_relaxed); }
    [[nodiscard]] u32 maxBlock() const noexcept { return m_blockMax; }
    // 적용한 명령 수 — 목소리 상태와 함께 render 끝에 공개된다 (제어 쪽 "아직 반영 안 됨" 판단)
    [[nodiscard]] u64 appliedCommands() const noexcept { return m_appliedSeq.load(std::memory_order_acquire); }

private:
    struct Voice {
        u32 generation = 0;
        bool assigned = false;
        bool oneShot = false;
        bool loop = false;
        bool mute = false;
        bool spatial = false;
        bool stopAfterFade = false;
        bool started = false; // 지난 블록에 소리를 냈다 (이득 램프의 시작점이 있다)
        bool isVirtual = false;
        PublishedState state = PublishedState::Stopped;
        const ClipData* clip = nullptr;
        StreamRuntime* stream = nullptr;
        f64 cursor = 0.0;
        f64 streamFrac = 0.0;
        f32 streamPrevL = 0.f;
        f32 streamPrevR = 0.f;
        bool hasStreamPrev = false;
        u64 loopBegin = 0;
        u64 loopEnd = 0; // 0 = 클립 끝
        u64 startFrame = 0;
        dsp::SmoothedValue volume;
        f32 pitch = 1.f;
        f32 pan = 0.f;
        i32 priority = 0;
        u32 bus = 0;
        f32 fadeGain = 1.f;
        f32 fadeStep = 0.f; // 프레임당
        u64 fadeFramesLeft = 0;
        f32 prevL = 0.f;
        f32 prevR = 0.f;
        f32 audibility = 0.f; // 이번 블록의 예상 이득 (가상화 판단)
        f32 startL = 0.f;     // 이번 블록 첫 프레임의 이득 (새로 시작하는 목소리 — selectAudible 이 계산)
        f32 startR = 0.f;
        f32 targetL = 0.f;    // 이번 블록 끝의 이득
        f32 targetR = 0.f;
        f32 dopplerPitch = 1.f;
        Vec3 position{};
        Vec3 velocity{};
        SpatialSettings settings;
    };

    struct Bus {
        bool active = false;
        bool mute = false;
        bool solo = false;
        bool audible = true;     // 솔로 규칙: 자기 입력이 들린다
        bool passes = true;      // 솔로 규칙: 자식 신호를 위로 넘긴다
        u32 parent = 0;
        dsp::SmoothedValue volume;
        f32* buffer = nullptr;   // m_busBuffers 안 (blockMax × channels)
        f32 prevGain = 1.f;      // 지난 블록 끝에 쓴 이득 (램프 시작)
        bool hasSignal = false;  // 이번 블록에 무엇이든 더해졌다 (무음 버스 건너뛰기)
    };

    void renderBlock(f32* out, u32 frames) noexcept;
    void renderVoice(Voice& v, f32* dst, u32 offset, u32 frames, u32 rampLen, f32 gL0, f32 gR0, f32 gL1,
                     f32 gR1) noexcept;
    void renderStreamVoice(Voice& v, f32* dst, u32 offset, u32 frames, u32 rampLen, f32 gL0, f32 gR0, f32 gL1,
                           f32 gR1) noexcept;
    void advanceVirtual(Voice& v, u32 frames) noexcept;
    void computeGains(const Voice& v, f32& left, f32& right, f32& distanceGain) const noexcept;
    void endVoice(Voice& v) noexcept;
    void publish(u32 index) noexcept;
    void rebuildBusOrder() noexcept;
    void selectAudible(u32 frames) noexcept;
    [[nodiscard]] Voice* voiceAt(u32 index, u32 generation) noexcept;
    [[nodiscard]] u32 rampFrames(f32 seconds) const noexcept;
    [[nodiscard]] f64 effectiveStep(const Voice& v) const noexcept;
    [[nodiscard]] u64 loopEndOf(const Voice& v) const noexcept;

    EngineConfig m_config;
    u32 m_rate;
    u16 m_channels;
    u32 m_blockMax;
    u32 m_maxAudible;
    f32 m_virtualThreshold;
    bool m_paused = false;

    std::vector<Voice> m_voices;
    std::unique_ptr<VoicePublic[]> m_voicePub;
    std::vector<Bus> m_buses;
    std::unique_ptr<BusPublic[]> m_busPub;
    std::vector<f32> m_busBuffers;
    std::vector<f32> m_streamScratch; // 스트리밍 리드/리샘플용 사전 할당 버퍼 (오디오 스레드 무할당)
    std::vector<u32> m_busOrder; // 자식 → 부모 순 (마스터 제외), 크기 maxBuses (m_busOrderCount 만 유효)
    u32 m_busOrderCount = 0;
    std::vector<u32> m_candidates; // 가청 목소리 고르기 (미리 할당)
    bool m_anySolo = false;

    Listener m_listener;
    Vec3 m_listenerRight{1.f, 0.f, 0.f};
    Vec3 m_listenerForward{0.f, 0.f, -1.f};
    dsp::PeakLimiter m_limiter;

    u64 m_blockStart = 0; // 이번 블록 첫 프레임의 엔진 시계
    std::atomic<u64> m_clock{0};
    std::atomic<u64> m_clipAck{0};
    std::atomic<u64> m_streamAck{0};
    u64 m_appliedLocal = 0;              // 소비자 (오디오 스레드 · 멈춘 동안 제어 스레드) 만 쓴다
    std::atomic<u64> m_appliedSeq{0};
    std::atomic<u32> m_activeCount{0};
    std::atomic<u32> m_audibleCount{0};
    std::atomic<u32> m_virtualCount{0};
};

} // namespace sonoryta::detail
