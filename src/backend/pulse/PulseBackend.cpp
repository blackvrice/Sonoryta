// Linux PulseAudio 백엔드 (Sonoryta::Audio) — libpulse-simple.so.0 동적 로드.
//
// - 데스크톱 Linux 환경(PulseAudio 및 PipeWire 의 pipewire-pulse 호환 계층)을 지원한다.
// - Native PipeWire 와는 별개의 백엔드로 명확히 구분한다.
// - 빌드 시 libpulse-dev 헤더 없이도 Linux 에서 컴파일 가능하며, 실행 시 데몬이 없으면 오류를 반환한다.

#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>
#include <thread>
#include <vector>

#include <axiontela/threading/Thread.hpp>

#include "backend/Backends.hpp"

namespace sonoryta::detail {
namespace {

using pa_simple = struct pa_simple;
using pa_usec_t = uint64_t;

constexpr int kPaStreamPlayback = 1;
constexpr int kPaSampleFloat32Le = 5;

struct PaSampleSpec {
    int format;
    uint32_t rate;
    uint8_t channels;
};

struct PaBufferAttr {
    uint32_t maxlength;
    uint32_t tlength;
    uint32_t prebuf;
    uint32_t minreq;
    uint32_t fragsize;
};

struct PulseApi {
    void* lib = nullptr;
    pa_simple* (*simple_new)(const char* server, const char* name, int dir, const char* dev, const char* stream_name,
                             const PaSampleSpec* ss, const void* map, const PaBufferAttr* attr, int* error) = nullptr;
    void (*simple_free)(pa_simple* s) = nullptr;
    int (*simple_write)(pa_simple* s, const void* data, size_t bytes, int* error) = nullptr;
    int (*simple_flush)(pa_simple* s, int* error) = nullptr;
    pa_usec_t (*simple_get_latency)(pa_simple* s, int* error) = nullptr;
    const char* (*strerror_fn)(int error) = nullptr;

    template <class F>
    static F loadSym(void* handle, const char* name) noexcept {
        static_assert(sizeof(F) == sizeof(void*));
        void* p = dlsym(handle, name);
        F fn = nullptr;
        std::memcpy(&fn, &p, sizeof(fn));
        return fn;
    }

    bool load() {
        if (lib != nullptr) {
            return true;
        }
        lib = dlopen("libpulse-simple.so.0", RTLD_NOW | RTLD_LOCAL);
        if (lib == nullptr) {
            return false;
        }
        simple_new = loadSym<decltype(simple_new)>(lib, "pa_simple_new");
        simple_free = loadSym<decltype(simple_free)>(lib, "pa_simple_free");
        simple_write = loadSym<decltype(simple_write)>(lib, "pa_simple_write");
        simple_flush = loadSym<decltype(simple_flush)>(lib, "pa_simple_flush");
        simple_get_latency = loadSym<decltype(simple_get_latency)>(lib, "pa_simple_get_latency");
        strerror_fn = loadSym<decltype(strerror_fn)>(lib, "pa_strerror");
        if (!simple_new || !simple_free || !simple_write || !simple_flush) {
            unload();
            return false;
        }
        return true;
    }

    void unload() {
        if (lib != nullptr) {
            dlclose(lib);
            lib = nullptr;
        }
    }

    std::string errText(int err) const {
        if (strerror_fn != nullptr) {
            const char* s = strerror_fn(err);
            if (s != nullptr) {
                return s;
            }
        }
        return std::format("PulseAudio error {}", err);
    }
};

class PulseAudioBackend final : public AudioBackend {
public:
    ~PulseAudioBackend() override {
        close();
        m_api.unload();
    }

    BackendKind kind() const noexcept override { return BackendKind::PulseAudio; }
    std::string_view name() const noexcept override { return "PulseAudio"; }
    BackendCapabilities capabilities() const noexcept override {
        BackendCapabilities c;
        c.realDevice = true;
        return c;
    }

    Result<std::vector<DeviceInfo>> outputDevices() override {
        if (!m_api.load()) {
            return makeError(ErrorCode::Unsupported, "PulseAudio: libpulse-simple.so.0 not found", "pulseaudio");
        }
        DeviceInfo def;
        def.id = "";
        def.name = "PulseAudio Default Output";
        def.isDefault = true;
        return std::vector<DeviceInfo>{std::move(def)};
    }

    Result<StreamFormat> open(const StreamRequest& r, RenderCallback cb, void* user) override {
        close();
        if (cb == nullptr || r.channels == 0 || r.channels > 8 || r.sampleRate == 0) {
            return makeError(ErrorCode::InvalidArgument, "PulseAudio: bad stream request", "pulseaudio");
        }
        if (!m_api.load()) {
            return makeError(ErrorCode::Unsupported, "PulseAudio: libpulse-simple.so.0 not found", "pulseaudio");
        }
        PaSampleSpec ss{};
        ss.format = kPaSampleFloat32Le;
        ss.rate = r.sampleRate;
        ss.channels = static_cast<uint8_t>(r.channels);

        const u32 periodFrames = std::max<u32>(r.bufferFrames, 128);
        const uint32_t frameBytes = static_cast<uint32_t>(r.channels * sizeof(f32));
        PaBufferAttr attr{};
        attr.maxlength = static_cast<uint32_t>(-1);
        attr.tlength = periodFrames * 2 * frameBytes;
        attr.prebuf = static_cast<uint32_t>(-1);
        attr.minreq = periodFrames * frameBytes;
        attr.fragsize = static_cast<uint32_t>(-1);

        int err = 0;
        const char* dev = r.deviceId.empty() ? nullptr : r.deviceId.c_str();
        m_pa = m_api.simple_new(nullptr, "Sonoryta", kPaStreamPlayback, dev, "Sonoryta Playback", &ss, nullptr, &attr,
                                &err);
        if (m_pa == nullptr) {
            return makeDeviceError(ErrorCode::IoError, std::format("PulseAudio: pa_simple_new failed: {}", m_api.errText(err)),
                             "pulseaudio", err);
        }

        m_cb = cb;
        m_user = user;
        m_format = {};
        m_format.sampleRate = r.sampleRate;
        m_format.channels = r.channels;
        m_format.periodFrames = periodFrames;
        m_format.bufferFrames = periodFrames * 2;
        m_format.deviceName = r.deviceId.empty() ? "PulseAudio Default Output" : r.deviceId;
        m_format.sampleFormat = SampleFormat::F32;
        m_format.estimatedLatencyMs = static_cast<f64>(m_format.bufferFrames) * 1000.0 / static_cast<f64>(r.sampleRate);
        if (m_api.simple_get_latency != nullptr) {
            int lerr = 0;
            const pa_usec_t us = m_api.simple_get_latency(m_pa, &lerr);
            if (lerr == 0 && us > 0 && us < 10'000'000ULL) {
                m_format.estimatedLatencyMs = static_cast<f64>(us) / 1000.0;
            }
        }
        m_mixBuffer.assign(static_cast<usize>(periodFrames) * r.channels, 0.f);
        m_lost.store(false, std::memory_order_release);
        return m_format;
    }

    Result<void> start() override {
        if (m_pa == nullptr) {
            return makeError(ErrorCode::InvalidArgument, "PulseAudio: not open", "pulseaudio");
        }
        if (m_running.load(std::memory_order_acquire)) {
            return {};
        }
        m_running.store(true, std::memory_order_release);
        m_thread = std::thread([this] { threadLoop(); });
        return {};
    }

    void stop() noexcept override {
        m_running.store(false, std::memory_order_release);
        if (m_thread.joinable()) {
            m_thread.join();
        }
        if (m_pa != nullptr) {
            int err = 0;
            (void)m_api.simple_flush(m_pa, &err);
        }
    }

    void close() noexcept override {
        stop();
        if (m_pa != nullptr) {
            m_api.simple_free(m_pa);
            m_pa = nullptr;
        }
    }

    bool deviceLost() const noexcept override { return m_lost.load(std::memory_order_acquire); }
    u64 errorCount() const noexcept override { return m_errors.load(std::memory_order_relaxed); }

private:
    void threadLoop() {
        (void)axiontela::threading::setCurrentThreadName("sonoryta-pulse");
        const u32 frames = m_format.periodFrames;
        const usize bytes = static_cast<usize>(frames) * m_format.channels * sizeof(f32);
        while (m_running.load(std::memory_order_acquire)) {
            m_cb(m_user, m_mixBuffer.data(), frames);
            int err = 0;
            if (m_api.simple_write(m_pa, m_mixBuffer.data(), bytes, &err) < 0) {
                m_errors.fetch_add(1, std::memory_order_relaxed);
                m_lost.store(true, std::memory_order_release);
                break;
            }
        }
    }

    PulseApi m_api;
    pa_simple* m_pa = nullptr;
    RenderCallback m_cb = nullptr;
    void* m_user = nullptr;
    StreamFormat m_format;
    std::vector<f32> m_mixBuffer;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_lost{false};
    std::atomic<u64> m_errors{0};
    std::thread m_thread;
};

} // namespace

Result<std::unique_ptr<AudioBackend>> makePulseAudioBackend() {
    return std::unique_ptr<AudioBackend>(std::make_unique<PulseAudioBackend>());
}

} // namespace sonoryta::detail
