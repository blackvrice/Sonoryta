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
        DeviceInfo d;
        d.id = "offline";
        d.name = "Offline renderer";
        d.isDefault = true;
        return std::vector<DeviceInfo>{std::move(d)};
    }
    Result<StreamFormat> open(const StreamRequest& r, RenderCallback, void*) override {
        StreamFormat f;
        f.sampleRate = r.sampleRate;
        f.channels = r.channels;
        f.periodFrames = r.bufferFrames;
        f.bufferFrames = r.bufferFrames;
        f.deviceName = "Offline renderer";
        f.sampleFormat = SampleFormat::F32;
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
    case BackendKind::Alsa:
        return "ALSA";
    case BackendKind::PulseAudio:
        return "PulseAudio";
    case BackendKind::PipeWire:
        return "PipeWire";
    case BackendKind::CoreAudio:
        return "CoreAudio";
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
    case BackendKind::Alsa:
#if defined(SONORYTA_HAS_ALSA)
        return true;
#else
        return false;
#endif
    case BackendKind::PulseAudio:
#if defined(SONORYTA_HAS_PULSEAUDIO)
        return true;
#else
        return false;
#endif
    case BackendKind::PipeWire:
#if defined(SONORYTA_HAS_PIPEWIRE)
        return true;
#else
        return false;
#endif
    case BackendKind::CoreAudio:
#if defined(SONORYTA_HAS_COREAUDIO)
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
#elif defined(SONORYTA_HAS_COREAUDIO)
        return detail::makeCoreAudioBackend();
#elif defined(SONORYTA_HAS_PULSEAUDIO)
        if (auto pa = detail::makePulseAudioBackend(); pa) {
            return pa;
        }
#if defined(SONORYTA_HAS_ALSA)
        return detail::makeAlsaBackend();
#else
        return makeError(ErrorCode::Unsupported, "PulseAudio unavailable and ALSA not built");
#endif
#elif defined(SONORYTA_HAS_ALSA)
        return detail::makeAlsaBackend();
#else
        return makeError(ErrorCode::Unsupported, "no device backend built for this platform");
#endif
    case BackendKind::Wasapi:
#if defined(SONORYTA_HAS_WASAPI)
        return detail::makeWasapiBackend();
#else
        return makeError(ErrorCode::Unsupported, "WASAPI backend is not built (Windows only)");
#endif
    case BackendKind::Alsa:
#if defined(SONORYTA_HAS_ALSA)
        return detail::makeAlsaBackend();
#else
        return makeError(ErrorCode::Unsupported, "ALSA backend is not built (Linux only)");
#endif
    case BackendKind::PulseAudio:
#if defined(SONORYTA_HAS_PULSEAUDIO)
        return detail::makePulseAudioBackend();
#else
        return makeError(ErrorCode::Unsupported, "PulseAudio backend is not built (Linux only)");
#endif
    case BackendKind::PipeWire:
        return makeError(ErrorCode::Unsupported,
                         "Native PipeWire backend is not built; use PulseAudio for pipewire-pulse compatibility");
    case BackendKind::CoreAudio:
#if defined(SONORYTA_HAS_COREAUDIO)
        return detail::makeCoreAudioBackend();
#else
        return makeError(ErrorCode::Unsupported, "CoreAudio backend is not built (macOS only)");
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
