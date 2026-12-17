#pragma once
// 오디오 엔진 (Sonoryta::Audio) — 클립 · 소스 · 버스 · 리스너 · 장치를 묶는다.
//
//   sonoryta::AudioEngine engine({.sampleRate = 48000, .bufferSize = 256, .channels = 2});
//   if (auto r = engine.start(); !r) { /* r.error().describe() */ }
//   auto clip = engine.loadClip("explosion.wav");          // Result<ClipHandle>
//   auto sfx = engine.createBus("Effects");                 // Result<BusHandle>
//   sonoryta::Source s = engine.createSource(*clip);        // 소유 (RAII) — 없어지면 목소리를 돌려준다
//   s.setBus(*sfx); s.setPosition({10, 0, 5}); s.play();
//   engine.update();                                        // 게임 루프마다 (지연 해제 · 장치 복구)
//
// 스레드 계약
//   - AudioEngine · Source 의 메서드는 "제어 스레드" 하나에서만 부른다 (보통 게임 · UI 메인 스레드).
//     명령은 잠금 없는 SPSC 큐로 오디오 스레드에 간다 (한 생산자). 여러 스레드에서 부르려면 바깥에서 직렬화한다.
//   - 상태 조회 (Source::state · position, stats, busMeter, currentFrame) 는 원자 변수라 어느 스레드에서나 된다.
//   - render() (Offline 백엔드) 는 오디오 스레드 역할 — 제어 스레드와 같은 스레드여도 된다.
// 실시간 계약
//   - 오디오 스레드는 할당 · 잠금 · 파일 I/O · 로그를 하지 않는다 (docs/REALTIME-SAFETY.md, 시험이 할당을 센다).
//   - 클립 메모리는 오디오 스레드가 놓았음을 확인한 뒤 update() 가 해제한다 (지연 해제).
// 시간
//   - 엔진 시계 = 렌더한 프레임 수 (currentFrame). 게임 틱과는 따로 간다 — 예약 재생 (playAt) 은 이 시계 기준.
//   - 오디오는 표시 쪽만: 시뮬레이션 · WorldHash 에 닿지 않는다.

#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <axiontela/math/Vec3.hpp>

#include <sonoryta/backend/Backend.hpp>
#include <sonoryta/codec/Codec.hpp>
#include <sonoryta/engine/AudioStream.hpp>

namespace sonoryta {

using Vec3 = axiontela::Vec3;

using ClipHandle = Handle<struct ClipTag>;
using BusHandle = Handle<struct BusTag>;
using VoiceHandle = Handle<struct VoiceTag>;

enum class EngineState : u8 { Stopped, Running, Paused, DeviceLost };
enum class PlaybackState : u8 { Stopped = 0, Playing, Paused, Virtual };
enum class DistanceModel : u8 { None, Linear, Inverse, Exponential };
enum class ResampleQuality : u8 { Linear, Cubic };

[[nodiscard]] std::string_view engineStateName(EngineState s) noexcept;
[[nodiscard]] std::string_view playbackStateName(PlaybackState s) noexcept;

struct EngineConfig {
    u32 sampleRate = 48'000;
    u32 bufferSize = 256;        // 원하는 장치 주기 · 내부 처리 블록 상한
    u16 channels = 2;            // 출력 채널 (1 ~ 8). 패닝은 앞 L · R 두 채널에 (서라운드 패닝은 [계획])
    u32 maxVoices = 256;         // 소스 · 원샷 목소리 자리 (미리 할당)
    u32 maxAudibleVoices = 0;    // 실제로 믹스하는 상한 (0 = maxVoices). 넘으면 우선순위 · 크기가 낮은 것을 가상화
    u32 maxBuses = 64;           // 마스터 포함
    u32 commandQueueCapacity = 8'192; // 명령 큐 용량 (2 의 거듭제곱으로 올림, 256 ~ 262144)
    usize streamingMemoryBudgetBytes = 64 * 1024 * 1024; // 스트리밍 전체 메모리 예산 (기본 64 MiB)
    u32 streamingWorkerThreads = 2;   // 백그라운드 스트리밍 디코드 워커 수 (1 ~ 4)
    BackendKind backend = BackendKind::Default;
    std::string deviceId;        // 비면 기본 장치 (기본 장치가 바뀌면 따라간다)
    ResampleQuality resampleQuality = ResampleQuality::Linear;
    bool masterLimiter = true;   // 마스터 출력 피크 리미터 (−0.3 dBFS)
    bool fallbackToNull = true;  // Default 백엔드가 실패하면 Null 로 (장치 없는 PC)
    bool exclusiveMode = false;  // WASAPI 배타 모드 요청 (다른 앱의 오디오 출력에 영향을 줄 수 있음)
    bool fallbackToShared = true; // 배타 모드 실패 시 공유 모드로 자동 전환
    bool lowLatencyShared = true; // 지원 시 IAudioClient3 등 저지연 공유 모드 시도
    f32 virtualizeBelowDb = -70.f; // 공간 감쇠 후 이보다 작으면 믹스하지 않고 위치만 진행 (가상화)
};

struct ClipInfo {
    std::string name;
    u32 sampleRate = 0;
    u16 channels = 0;
    u64 frames = 0;
    [[nodiscard]] f64 seconds() const noexcept { return framesToSeconds(frames, sampleRate); }
};

struct Listener {
    Vec3 position{0.f, 0.f, 0.f};
    Vec3 forward{0.f, 0.f, -1.f}; // 오른손 좌표 (OpenAL 관례): 앞 −Z, 위 +Y, 오른쪽 +X
    Vec3 up{0.f, 1.f, 0.f};
    Vec3 velocity{0.f, 0.f, 0.f};
    f32 volume = 1.f;
};

struct SpatialSettings {
    DistanceModel model = DistanceModel::Inverse;
    f32 minDistance = 1.f;
    f32 maxDistance = 100.f;
    f32 rolloff = 1.f;
    f32 spatialBlend = 1.f;   // 0 = 2D (pan 만), 1 = 완전 3D
    f32 dopplerFactor = 0.f;  // 0 = 끔, 1 = 물리값
    f32 speedOfSound = 343.3f;
};

struct OneShotParams {
    BusHandle bus;            // 비면 마스터
    f32 volume = 1.f;
    f32 pitch = 1.f;
    f32 pan = 0.f;
    i32 priority = 0;         // 클수록 중요 (가상화 · 자리 빼앗기에서 마지막)
    std::optional<Vec3> position; // 있으면 3D
    SpatialSettings spatial;
    u64 startFrame = 0;       // 0 = 바로, 아니면 엔진 시계 그 프레임에 (표본 정확)
};

struct BusMeter {
    f32 peak[2] = {0.f, 0.f}; // 마지막 블록의 최대 |x| (L, R — 모노 출력이면 둘이 같다)
    f32 rms[2] = {0.f, 0.f};
    f32 peakHold[2] = {0.f, 0.f}; // resetMeters 이후 최대
    u64 clippedSamples = 0;       // |x| > 1 (마스터는 리미터 앞에서 센다)
};

struct EngineStats {
    u64 callbacks = 0;
    u64 framesRendered = 0;
    f64 minCallbackUs = 0;
    f64 averageCallbackUs = 0;
    f64 p50CallbackUs = 0;
    f64 p95CallbackUs = 0;
    f64 p99CallbackUs = 0;
    f64 p999CallbackUs = 0;
    f64 maxCallbackUs = 0;
    f64 periodUs = 0;            // 장치 주기 (bufferSize / sampleRate)
    f64 load = 0;                // 평균 처리 시간 / 주기 (Callback Utilization)
    f64 estimatedOutputLatencyMs = 0; // 추정 출력 지연 (ms)
    u32 bufferedFrames = 0;      // 현재 장치 버퍼 대기 프레임 (추정)
    u64 overruns = 0;            // 처리 시간 > 주기 (Callback Deadline Miss)
    u64 deviceUnderruns = 0;     // 백엔드가 본 장치 버퍼 비움 (추정)
    u64 backendErrors = 0;       // 백엔드 오류 누적
    u32 activeVoices = 0;        // 재생 중 (가상 포함)
    u32 audibleVoices = 0;       // 실제 믹스 중인 가청 목소리
    u32 virtualVoices = 0;
    u32 commandQueueCapacity = 0;
    u32 commandQueueDepth = 0;
    u32 commandQueuePeak = 0;
    u64 droppedCommands = 0;     // 명령 큐가 가득 차 버린 명령
    u64 coalescedCommands = 0;   // 배치 병합으로 절약된 명령
    u64 acknowledgedCommands = 0; // 오디오 스레드가 적용 완료한 명령 수
    u64 deviceRecoveries = 0;
    u32 activeStreams = 0;
    u64 streamUnderruns = 0;
    usize streamMemoryBytes = 0;
    f64 averageStreamDecodeUs = 0;
};

// 여러 오디오 객체의 갱신을 묶어 제출하는 배치 명령 컨테이너 (제어 스레드 전용)
struct BatchResult {
    u32 submitted = 0;
    u32 failed = 0;     // 무효/만료된 핸들 등
    u32 overflowed = 0; // 명령 큐 포화로 제출 불가
    u32 coalesced = 0;  // 동일 대상 중복 파라미터 갱신 병합 수
};

class CommandBatch {
public:
    static constexpr usize kMaxCommands = 4096;

    enum class Op : u8 { SetVolume, SetPosition, SetPitch, Play, Stop, SetListener };
    struct Entry {
        Op op = Op::Play;
        VoiceHandle voice;
        f32 f[7] = {};
        Vec3 v0{};
        Vec3 v1{};
        Vec3 v2{};
        Vec3 v3{};
    };

    bool setVolume(VoiceHandle voice, f32 volume, f32 rampSeconds = 0.f);
    bool setPosition(VoiceHandle voice, const Vec3& position);
    bool setPitch(VoiceHandle voice, f32 pitch);
    bool play(VoiceHandle voice);
    bool stop(VoiceHandle voice);
    bool setListener(const Listener& listener);

    void clear() noexcept { m_entries.clear(); }
    [[nodiscard]] usize size() const noexcept { return m_entries.size(); }
    [[nodiscard]] bool empty() const noexcept { return m_entries.empty(); }
    [[nodiscard]] std::span<const Entry> entries() const noexcept { return m_entries; }

private:
    std::vector<Entry> m_entries;
};

class AudioEngine;
namespace detail {
struct EngineImpl;
}

// 재생 객체 (move-only RAII). 클립 데이터는 공유되고, Source 는 목소리 자리 하나를 가진다.
// 유효하지 않은 Source (만들기 실패 · 옮겨진 뒤) 의 메서드는 아무 일도 하지 않는다.
class Source {
public:
    Source() = default;
    ~Source();
    Source(Source&& other) noexcept;
    Source& operator=(Source&& other) noexcept;
    Source(const Source&) = delete;
    Source& operator=(const Source&) = delete;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] VoiceHandle handle() const noexcept { return m_voice; }
    [[nodiscard]] ClipHandle clip() const noexcept;
    [[nodiscard]] StreamHandle stream() const noexcept;

    void play();                    // 멈춤 · 끝 → 처음부터, 일시정지 → 이어서
    void playAt(u64 engineFrame);   // 엔진 시계 그 프레임에서 시작 (표본 정확)
    void pause();
    void resume();
    void stop();
    void restart();
    void seek(u64 frame);
    void seekSeconds(f64 seconds);

    void setLoop(bool loop);
    void setLoopRegion(u64 beginFrame, u64 endFrame); // [begin, end) — end 0 = 클립 끝
    void setVolume(f32 volume, f32 rampSeconds = 0.f); // 0 ~ 4 로 자른다
    void setPitch(f32 pitch);       // 재생 속도 배율 (0.01 ~ 16)
    void setPan(f32 pan);           // −1 왼쪽 ~ 1 오른쪽 (2D · spatialBlend < 1)
    void setMute(bool mute);
    void setPriority(i32 priority);
    void setBus(BusHandle bus);     // 무효 · 지운 버스면 마스터

    void fadeIn(f32 seconds);       // 0 에서 현재 볼륨까지 (재생도 시작)
    void fadeOut(f32 seconds, bool stopWhenSilent = true);

    void setPosition(const Vec3& position); // 3D 를 켠다
    void setVelocity(const Vec3& velocity);
    void setSpatial(const SpatialSettings& settings);
    void setSpatialEnabled(bool enabled);

    [[nodiscard]] PlaybackState state() const noexcept;
    [[nodiscard]] bool playing() const noexcept; // Playing 또는 Virtual
    [[nodiscard]] u64 position() const noexcept; // 클립 프레임 (오디오 스레드가 블록마다 갱신)
    [[nodiscard]] f64 positionSeconds() const noexcept;

    // 목소리를 돌려준다 (소리도 멈춘다)
    void release();

private:
    friend class AudioEngine;
    Source(std::weak_ptr<detail::EngineImpl> impl, VoiceHandle voice) noexcept
        : m_impl(std::move(impl)), m_voice(voice) {}

    std::weak_ptr<detail::EngineImpl> m_impl; // 엔진이 먼저 없어져도 안전하다 (메서드가 아무 일도 하지 않는다)
    VoiceHandle m_voice;
};

class AudioEngine {
public:
    explicit AudioEngine(const EngineConfig& config = {});
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    // --- 수명 · 장치 ---
    [[nodiscard]] Result<void> start();
    void stop();                       // 장치를 닫는다 (상태 · 클립 · 소스는 남는다 — 다시 start 할 수 있다)
    void pause();                      // 장치는 열린 채 무음 (시계도 멈춘다)
    void resume();
    [[nodiscard]] EngineState state() const noexcept;
    [[nodiscard]] const EngineConfig& config() const noexcept;
    [[nodiscard]] u32 sampleRate() const noexcept;
    [[nodiscard]] u16 channels() const noexcept;
    [[nodiscard]] BackendKind backendKind() const noexcept;
    [[nodiscard]] std::string_view backendName() const noexcept;
    [[nodiscard]] std::string deviceName() const;
    [[nodiscard]] Result<std::vector<DeviceInfo>> outputDevices();
    // 다른 장치로 (빈 문자열 = 기본 장치를 따른다). 재생 상태는 이어진다
    [[nodiscard]] Result<void> switchDevice(std::string_view deviceId);
    // 제어 스레드에서 자주 (프레임마다): 지연 해제 · 끝난 원샷 회수 · 장치 손실 / 기본 장치 변경 복구
    void update();

    // Offline 백엔드: out 에 frames × channels 를 렌더한다 (실시간 안전 — 할당 없음)
    [[nodiscard]] Result<void> render(f32* interleaved, u32 frames);

    // --- 클립 ---
    [[nodiscard]] Result<ClipHandle> loadClip(const std::filesystem::path& path);
    [[nodiscard]] Result<ClipHandle> loadClipFromMemory(std::span<const u8> encoded, std::string_view name = {});
    // 이미 디코드된 PCM (엇갈린 f32, 채널 1 ~ 8)
    [[nodiscard]] Result<ClipHandle> createClip(std::span<const f32> interleaved, u32 sampleRate, u16 channels,
                                                std::string_view name = {});
    void unloadClip(ClipHandle clip); // 그 클립을 쓰는 소스는 멈춘다
    [[nodiscard]] std::optional<ClipInfo> clipInfo(ClipHandle clip) const;
    [[nodiscard]] usize clipCount() const noexcept;

    // --- 스트리밍 ---
    [[nodiscard]] Result<StreamHandle> openStream(const std::filesystem::path& path, const StreamConfig& config = {});
    [[nodiscard]] Result<StreamHandle> openStreamFromMemory(std::span<const u8> encoded,
                                                            const StreamConfig& config = {},
                                                            std::string_view name = {});
    [[nodiscard]] Result<StreamHandle> openStream(std::unique_ptr<AudioDecoder> decoder,
                                                  const StreamConfig& config = {}, std::string_view name = {});
    void closeStream(StreamHandle stream); // 사용 중인 소스를 멈추고 지연 해제
    [[nodiscard]] Source createStreamSource(StreamHandle stream);
    [[nodiscard]] std::optional<StreamStats> streamStats(StreamHandle stream) const;
    [[nodiscard]] std::optional<AudioMetadata> streamMetadata(StreamHandle stream) const;
    [[nodiscard]] usize streamCount() const noexcept;
    [[nodiscard]] usize streamingMemoryUsed() const noexcept;
    [[nodiscard]] usize streamingMemoryBudget() const noexcept;

    // --- 버스 ---
    [[nodiscard]] BusHandle masterBus() const noexcept;
    [[nodiscard]] Result<BusHandle> createBus(std::string_view name, BusHandle parent = {}); // parent 비면 마스터
    void destroyBus(BusHandle bus); // 자식 버스 · 소스는 부모로 옮긴다
    [[nodiscard]] Result<void> setBusParent(BusHandle bus, BusHandle parent); // 순환이면 InvalidArgument
    void setBusVolume(BusHandle bus, f32 volume, f32 rampSeconds = 0.f);
    void setBusMute(BusHandle bus, bool mute);
    void setBusSolo(BusHandle bus, bool solo); // 솔로 버스가 하나라도 있으면 솔로 아닌 형제 · 그 자손은 무음
    [[nodiscard]] std::optional<BusHandle> findBus(std::string_view name) const;
    [[nodiscard]] std::optional<BusMeter> busMeter(BusHandle bus) const;
    void resetMeters();
    void setMasterVolume(f32 volume, f32 rampSeconds = 0.f);

    // --- 소스 ---
    [[nodiscard]] Source createSource(ClipHandle clip);
    // 다 쓰면 스스로 돌아오는 목소리. 자리가 없으면 우선순위가 더 낮은 원샷을 빼앗고, 그도 없으면 false
    bool playOneShot(ClipHandle clip, const OneShotParams& params = {});
    void setListener(const Listener& listener);
    // 배치 명령 제출 (coalesce=true 시 동일 대상 연속 파라미터 갱신 병합; Play/Stop 은 보존)
    [[nodiscard]] BatchResult submitBatch(const CommandBatch& batch, bool coalesce = true);
    [[nodiscard]] usize activeVoiceCount() const noexcept;

    // --- 시간 · 진단 ---
    [[nodiscard]] u64 currentFrame() const noexcept; // 렌더한 프레임 (엔진 시계)
    [[nodiscard]] f64 currentTime() const noexcept;  // 초
    [[nodiscard]] EngineStats stats() const;
    void resetStats();
    // 마지막 장치 오류 · 대체 (Null 로 떨어짐 등) 설명 — 없으면 빈 문자열
    [[nodiscard]] std::string lastWarning() const;


private:
    friend class Source;
    std::shared_ptr<detail::EngineImpl> m_impl;
};

} // namespace sonoryta
