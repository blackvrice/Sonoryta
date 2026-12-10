#include "backend/Backends.hpp"

namespace sonoryta {
namespace detail {
namespace {

// 스레드 없는 백엔드 — AudioEngine::render 가 콜백을 직접 부른다
class OfflineBackend final : public AudioBackend {
public:
    BackendKind kind() const noexcept override { return BackendKind::Offline; }
    std::string_view name() const noexcept override { return "Offline"; }
    BackendCapabilities capabilities() const noexcept override { return {}; }
    Result<std::vector<DeviceInfo>> outputDevices() override {
        return std::vector<DeviceInfo>{{"offline", "Offline renderer", true, 0, 0}};
    }
    Result<StreamFormat> open(const StreamRequest& r, RenderCallback, void*) override {
        StreamFormat f;
        f.sampleRate = r.sampleRate;
        f.channels = r.channels;
        f.periodFrames = r.bufferFrames;
        f.bufferFrames = r.bufferFrames;
        f.deviceName = "Offline renderer";
        return f;
    }
    Result<void> start() override { return {}; }
    void stop() noexcept override {}
    void close() noexcept override {}
};

} // namespace

std::unique_ptr<AudioBackend> makeOfflineBackend() {
    return std::make_unique<OfflineBackend>();
}

} // namespace detail

std::string_view backendKindName(BackendKind kind) noexcept {
    switch (kind) {
    case BackendKind::Default:
        return "Default";
    case BackendKind::Null:
        return "Null";
    case BackendKind::Offline:
        return "Offline";
    case BackendKind::Wasapi:
        return "WASAPI";
    }
    return "?";
}

bool backendAvailable(BackendKind kind) noexcept {
    switch (kind) {
    case BackendKind::Default:
    case BackendKind::Null:
    case BackendKind::Offline:
        return true;
    case BackendKind::Wasapi:
#if defined(SONORYTA_HAS_WASAPI)
        return true;
#else
        return false;
#endif
    }
    return false;
}

Result<std::unique_ptr<AudioBackend>> createBackend(BackendKind kind) {
    switch (kind) {
    case BackendKind::Null:
        return detail::makeNullBackend();
    case BackendKind::Offline:
        return detail::makeOfflineBackend();
    case BackendKind::Default:
#if defined(SONORYTA_HAS_WASAPI)
        return detail::makeWasapiBackend();
#else
        // 이 OS 의 장치 백엔드는 아직 없다 (PipeWire · ALSA · CoreAudio — ROADMAP v0.2)
        return makeError(ErrorCode::Unsupported, "no device backend for this platform yet");
#endif
    case BackendKind::Wasapi:
#if defined(SONORYTA_HAS_WASAPI)
        return detail::makeWasapiBackend();
#else
        return makeError(ErrorCode::Unsupported, "WASAPI backend is not built (Windows only)");
#endif
    }
    return makeError(ErrorCode::InvalidArgument, "unknown backend kind");
}

Result<std::vector<DeviceInfo>> listOutputDevices(BackendKind kind) {
    auto b = createBackend(kind);
    if (!b) {
        return std::unexpected(b.error());
    }
    return (*b)->outputDevices();
}

} // namespace sonoryta
