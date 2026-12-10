#pragma once
// 오디오 백엔드 (Sonoryta::Audio) — 운영체제 오디오 API 를 격리하는 계층. 엔진이 쓰고, 장치 목록 조회 등은 앱도 쓴다.
//
//   Null     장치 없이 실제 시간 속도로 렌더 콜백을 부른다 (서버 · CI · 헤드리스). 출력은 버린다.
//   Offline  스레드 없음 — 앱이 AudioEngine::render 로 직접 당긴다 (결정적 오프라인 렌더링).
//   Wasapi   Windows WASAPI 공유 모드 · 이벤트 구동 (AUTOCONVERTPCM — 요청한 표본율 · 채널을 OS 가 맞춘다).
//   그 밖 (PipeWire · ALSA · CoreAudio) 은 [계획] — docs/ROADMAP.md. 지원하지 않는 종류는 Unsupported.
//
// 렌더 콜백은 오디오 스레드에서 불린다 — 실시간 안전 규칙 (docs/REALTIME-SAFETY.md) 을 지켜야 한다.

#include <memory>
#include <string>
#include <vector>

#include <sonoryta/core/Types.hpp>

namespace sonoryta {

enum class BackendKind : u8 { Default = 0, Null, Offline, Wasapi };

[[nodiscard]] std::string_view backendKindName(BackendKind kind) noexcept;
// 이 빌드 · 이 운영체제에서 만들 수 있는가
[[nodiscard]] bool backendAvailable(BackendKind kind) noexcept;

struct DeviceInfo {
    std::string id;   // 백엔드 고유 문자열 (WASAPI 엔드포인트 ID)
    std::string name; // 사람이 읽는 이름 (UTF-8)
    bool isDefault = false;
    u16 channels = 0;   // 장치 믹스 형식 (모르면 0)
    u32 sampleRate = 0; // 장치 믹스 형식 (모르면 0)
};

struct BackendCapabilities {
    bool realDevice = false;               // 실제 소리가 난다
    bool deviceEnumeration = false;
    bool deviceChangeNotification = false; // 기본 장치 변경 · 장치 손실 알림
    bool exclusiveMode = false;
    bool capture = false;
    bool loopbackCapture = false;
};

struct StreamRequest {
    u32 sampleRate = 48'000;
    u16 channels = 2;
    u32 bufferFrames = 256; // 원하는 주기 (백엔드가 바꿀 수 있다 — StreamFormat 에 실제 값)
    std::string deviceId;   // 비면 기본 장치
};

struct StreamFormat {
    u32 sampleRate = 0;
    u16 channels = 0;
    u32 periodFrames = 0;  // 콜백 한 번의 보통 크기
    u32 bufferFrames = 0;  // 장치 버퍼 전체
    std::string deviceName;
};

// out 은 frames × channels 개 (엇갈린 f32) — 콜백이 전부 채운다. noexcept 여야 한다.
using RenderCallback = void (*)(void* user, f32* out, u32 frames) noexcept;

class AudioBackend {
public:
    virtual ~AudioBackend() = default;

    [[nodiscard]] virtual BackendKind kind() const noexcept = 0;
    [[nodiscard]] virtual std::string_view name() const noexcept = 0;
    [[nodiscard]] virtual BackendCapabilities capabilities() const noexcept = 0;
    [[nodiscard]] virtual Result<std::vector<DeviceInfo>> outputDevices() = 0;

    // 열기 (아직 콜백을 부르지 않는다)
    [[nodiscard]] virtual Result<StreamFormat> open(const StreamRequest& request, RenderCallback callback,
                                                    void* user) = 0;
    [[nodiscard]] virtual Result<void> start() = 0;
    virtual void stop() noexcept = 0;  // 콜백이 더 불리지 않음을 보장하고 돌아온다
    virtual void close() noexcept = 0; // stop + 자원 해제 (두 번 불러도 된다)

    // 상태 (아무 스레드에서나)
    [[nodiscard]] virtual bool deviceLost() const noexcept { return false; }
    // 기본 장치가 바뀌었다 — 한 번 읽으면 지운다
    [[nodiscard]] virtual bool consumeDefaultDeviceChanged() noexcept { return false; }
    // 장치 버퍼가 비었던 횟수 (추정 — 백엔드마다 감지 방식이 다르다)
    [[nodiscard]] virtual u64 underrunCount() const noexcept { return 0; }
};

// kind == Default: 이 OS 의 실제 장치 백엔드 (Windows: WASAPI), 없으면 Null
[[nodiscard]] Result<std::unique_ptr<AudioBackend>> createBackend(BackendKind kind);

// 편의: 기본 백엔드의 출력 장치 목록
[[nodiscard]] Result<std::vector<DeviceInfo>> listOutputDevices(BackendKind kind = BackendKind::Default);

} // namespace sonoryta
