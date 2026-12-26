// Linux ALSA PCM 백엔드 (Sonoryta::Audio) — libasound.so.2 를 실행 시 동적 로드(dlopen)한다.
//
// - 빌드 시 libasound2-dev 헤더가 없어도 Linux 에서 컴파일 가능하다.
// - 장치 열거(snd_device_name_hint), hw_params / sw_params 협상(FLOAT_LE → S32_LE → S16_LE),
//   표본율 · 채널 · period · buffer 협상, XRUN(underrun) 복구, suspend 복구, 장치 손실(-ENODEV) 감지를 지원한다.
// - 오디오 스레드 루프에서는 사전 할당 버퍼만 사용하며 힙 할당 및 잠금을 수행하지 않는다.

#include <dlfcn.h>
#include <cerrno>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <format>
#include <string>
#include <thread>
#include <vector>

#include <axiontela/threading/Thread.hpp>

#include "backend/Backends.hpp"
#include "sonoryta/buffer/SampleConvert.hpp"

namespace sonoryta::detail {
namespace {

using snd_pcm_t = struct _snd_pcm;
using snd_pcm_hw_params_t = struct _snd_pcm_hw_params;
using snd_pcm_sw_params_t = struct _snd_pcm_sw_params;
using snd_pcm_sframes_t = long;
using snd_pcm_uframes_t = unsigned long;

constexpr int kStreamPlayback = 0;      // SND_PCM_STREAM_PLAYBACK
constexpr int kAccessRwInterleaved = 3; // SND_PCM_ACCESS_RW_INTERLEAVED
constexpr int kFormatS16Le = 2;         // SND_PCM_FORMAT_S16_LE
constexpr int kFormatS32Le = 10;        // SND_PCM_FORMAT_S32_LE
constexpr int kFormatFloatLe = 14;      // SND_PCM_FORMAT_FLOAT_LE

struct AlsaApi {
    void* lib = nullptr;
    int (*pcm_open)(snd_pcm_t**, const char*, int, int) = nullptr;
    int (*pcm_close)(snd_pcm_t*) = nullptr;
    int (*pcm_prepare)(snd_pcm_t*) = nullptr;
    int (*pcm_drop)(snd_pcm_t*) = nullptr;
    int (*pcm_pause)(snd_pcm_t*, int) = nullptr;
    int (*pcm_resume)(snd_pcm_t*) = nullptr;
    int (*pcm_recover)(snd_pcm_t*, int, int) = nullptr;
    snd_pcm_sframes_t (*pcm_writei)(snd_pcm_t*, const void*, snd_pcm_uframes_t) = nullptr;
    int (*pcm_delay)(snd_pcm_t*, snd_pcm_sframes_t*) = nullptr;
    const char* (*strerror_fn)(int) = nullptr;

    int (*hw_params_malloc)(snd_pcm_hw_params_t**) = nullptr;
    void (*hw_params_free)(snd_pcm_hw_params_t*) = nullptr;
    int (*hw_params_any)(snd_pcm_t*, snd_pcm_hw_params_t*) = nullptr;
    int (*hw_params_set_access)(snd_pcm_t*, snd_pcm_hw_params_t*, int) = nullptr;
    int (*hw_params_set_format)(snd_pcm_t*, snd_pcm_hw_params_t*, int) = nullptr;
    int (*hw_params_set_channels)(snd_pcm_t*, snd_pcm_hw_params_t*, unsigned int) = nullptr;
    int (*hw_params_set_rate_near)(snd_pcm_t*, snd_pcm_hw_params_t*, unsigned int*, int*) = nullptr;
    int (*hw_params_set_period_size_near)(snd_pcm_t*, snd_pcm_hw_params_t*, snd_pcm_uframes_t*, int*) = nullptr;
    int (*hw_params_set_buffer_size_near)(snd_pcm_t*, snd_pcm_hw_params_t*, snd_pcm_uframes_t*) = nullptr;
    int (*hw_params)(snd_pcm_t*, snd_pcm_hw_params_t*) = nullptr;

    int (*sw_params_malloc)(snd_pcm_sw_params_t**) = nullptr;
    void (*sw_params_free)(snd_pcm_sw_params_t*) = nullptr;
    int (*sw_params_current)(snd_pcm_t*, snd_pcm_sw_params_t*) = nullptr;
    int (*sw_params_set_start_threshold)(snd_pcm_t*, snd_pcm_sw_params_t*, snd_pcm_uframes_t) = nullptr;
    int (*sw_params)(snd_pcm_t*, snd_pcm_sw_params_t*) = nullptr;

    int (*device_name_hint)(int, const char*, void***) = nullptr;
    int (*device_name_free_hint)(void**) = nullptr;
    char* (*device_name_get_hint)(const void*, const char*) = nullptr;
    int (*config_update_free_global)() = nullptr;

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
        lib = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
        if (lib == nullptr) {
            return false;
        }
        pcm_open = loadSym<decltype(pcm_open)>(lib, "snd_pcm_open");
        pcm_close = loadSym<decltype(pcm_close)>(lib, "snd_pcm_close");
        pcm_prepare = loadSym<decltype(pcm_prepare)>(lib, "snd_pcm_prepare");
        pcm_drop = loadSym<decltype(pcm_drop)>(lib, "snd_pcm_drop");
        pcm_pause = loadSym<decltype(pcm_pause)>(lib, "snd_pcm_pause");
        pcm_resume = loadSym<decltype(pcm_resume)>(lib, "snd_pcm_resume");
        pcm_recover = loadSym<decltype(pcm_recover)>(lib, "snd_pcm_recover");
        pcm_writei = loadSym<decltype(pcm_writei)>(lib, "snd_pcm_writei");
        pcm_delay = loadSym<decltype(pcm_delay)>(lib, "snd_pcm_delay");
        strerror_fn = loadSym<decltype(strerror_fn)>(lib, "snd_strerror");

        hw_params_malloc = loadSym<decltype(hw_params_malloc)>(lib, "snd_pcm_hw_params_malloc");
        hw_params_free = loadSym<decltype(hw_params_free)>(lib, "snd_pcm_hw_params_free");
        hw_params_any = loadSym<decltype(hw_params_any)>(lib, "snd_pcm_hw_params_any");
        hw_params_set_access = loadSym<decltype(hw_params_set_access)>(lib, "snd_pcm_hw_params_set_access");
        hw_params_set_format = loadSym<decltype(hw_params_set_format)>(lib, "snd_pcm_hw_params_set_format");
        hw_params_set_channels = loadSym<decltype(hw_params_set_channels)>(lib, "snd_pcm_hw_params_set_channels");
        hw_params_set_rate_near = loadSym<decltype(hw_params_set_rate_near)>(lib, "snd_pcm_hw_params_set_rate_near");
        hw_params_set_period_size_near =
            loadSym<decltype(hw_params_set_period_size_near)>(lib, "snd_pcm_hw_params_set_period_size_near");
        hw_params_set_buffer_size_near =
            loadSym<decltype(hw_params_set_buffer_size_near)>(lib, "snd_pcm_hw_params_set_buffer_size_near");
        hw_params = loadSym<decltype(hw_params)>(lib, "snd_pcm_hw_params");

        sw_params_malloc = loadSym<decltype(sw_params_malloc)>(lib, "snd_pcm_sw_params_malloc");
        sw_params_free = loadSym<decltype(sw_params_free)>(lib, "snd_pcm_sw_params_free");
        sw_params_current = loadSym<decltype(sw_params_current)>(lib, "snd_pcm_sw_params_current");
        sw_params_set_start_threshold =
            loadSym<decltype(sw_params_set_start_threshold)>(lib, "snd_pcm_sw_params_set_start_threshold");
        sw_params = loadSym<decltype(sw_params)>(lib, "snd_pcm_sw_params");

        device_name_hint = loadSym<decltype(device_name_hint)>(lib, "snd_device_name_hint");
        device_name_free_hint = loadSym<decltype(device_name_free_hint)>(lib, "snd_device_name_free_hint");
        device_name_get_hint = loadSym<decltype(device_name_get_hint)>(lib, "snd_device_name_get_hint");
        config_update_free_global = loadSym<decltype(config_update_free_global)>(lib, "snd_config_update_free_global");

        const bool ok = pcm_open && pcm_close && pcm_prepare && pcm_drop && pcm_recover && pcm_writei &&
                        hw_params_malloc && hw_params_free && hw_params_any && hw_params_set_access &&
                        hw_params_set_format && hw_params_set_channels && hw_params_set_rate_near &&
                        hw_params_set_period_size_near && hw_params_set_buffer_size_near && hw_params;
        if (!ok) {
            unload();
        }
        return ok;
    }

    void unload() {
        if (lib != nullptr) {
            if (config_update_free_global != nullptr) {
                config_update_free_global();
            }
            dlclose(lib);
            lib = nullptr;
        }
    }

    std::string errText(int rc) const {
        if (strerror_fn != nullptr) {
            const char* s = strerror_fn(rc);
            if (s != nullptr) {
                return s;
            }
        }
        return std::format("ALSA error {}", rc);
    }
};

class AlsaBackend final : public AudioBackend {
public:
    ~AlsaBackend() override {
        close();
        m_api.unload();
    }

    BackendKind kind() const noexcept override { return BackendKind::Alsa; }
    std::string_view name() const noexcept override { return "ALSA"; }
    BackendCapabilities capabilities() const noexcept override {
        BackendCapabilities c;
        c.realDevice = true;
        c.deviceEnumeration = true;
        return c;
    }

    Result<std::vector<DeviceInfo>> outputDevices() override {
        if (!m_api.load()) {
            return makeError(ErrorCode::Unsupported, "ALSA: libasound.so.2 not found", "alsa");
        }
        std::vector<DeviceInfo> out;
        if (m_api.device_name_hint != nullptr && m_api.device_name_get_hint != nullptr &&
            m_api.device_name_free_hint != nullptr) {
            void** hints = nullptr;
            if (m_api.device_name_hint(-1, "pcm", &hints) == 0 && hints != nullptr) {
                for (void** cur = hints; *cur != nullptr; ++cur) {
                    char* name = m_api.device_name_get_hint(*cur, "NAME");
                    char* desc = m_api.device_name_get_hint(*cur, "DESC");
                    char* ioid = m_api.device_name_get_hint(*cur, "IOID");
                    const bool isOutput = ioid == nullptr || std::strcmp(ioid, "Output") == 0;
                    if (name != nullptr && isOutput && std::strcmp(name, "null") != 0) {
                        DeviceInfo info;
                        info.id = name;
                        info.name = desc != nullptr ? desc : name;
                        // 줄바꿈을 공백으로 정리
                        for (char& ch : info.name) {
                            if (ch == '\n' || ch == '\r') {
                                ch = ' ';
                            }
                        }
                        info.isDefault = info.id == "default";
                        out.push_back(std::move(info));
                    }
                    std::free(name);
                    std::free(desc);
                    std::free(ioid);
                }
                m_api.device_name_free_hint(hints);
            }
        }
        if (out.empty()) {
            DeviceInfo def;
            def.id = "default";
            def.name = "ALSA Default";
            def.isDefault = true;
            out.push_back(std::move(def));
        }
        return out;
    }

    Result<StreamFormat> open(const StreamRequest& r, RenderCallback cb, void* user) override {
        close();
        if (cb == nullptr || r.channels == 0 || r.channels > 8 || r.sampleRate == 0) {
            return makeError(ErrorCode::InvalidArgument, "ALSA: bad stream request", "alsa");
        }
        if (!m_api.load()) {
            return makeError(ErrorCode::Unsupported, "ALSA: libasound.so.2 not found", "alsa");
        }
        const std::string devName = r.deviceId.empty() ? "default" : r.deviceId;
        int rc = m_api.pcm_open(&m_pcm, devName.c_str(), kStreamPlayback, 0);
        if (rc < 0) {
            m_pcm = nullptr;
            return makeDeviceError(ErrorCode::IoError, std::format("ALSA: snd_pcm_open({}) failed: {}", devName, m_api.errText(rc)),
                             "alsa", rc);
        }

        snd_pcm_hw_params_t* hw = nullptr;
        if (m_api.hw_params_malloc(&hw) < 0 || hw == nullptr) {
            close();
            return makeError(ErrorCode::OutOfMemory, "ALSA: hw_params_malloc failed", "alsa");
        }
        auto freeHw = [&] {
            if (hw != nullptr) {
                m_api.hw_params_free(hw);
                hw = nullptr;
            }
        };

        if ((rc = m_api.hw_params_any(m_pcm, hw)) < 0 ||
            (rc = m_api.hw_params_set_access(m_pcm, hw, kAccessRwInterleaved)) < 0) {
            freeHw();
            close();
            return makeDeviceError(ErrorCode::IoError, std::format("ALSA: hw access failed: {}", m_api.errText(rc)), "alsa", rc);
        }

        // 형식 협상: FLOAT_LE → S32_LE → S16_LE
        SampleFormat sf = SampleFormat::Unknown;
        if (m_api.hw_params_set_format(m_pcm, hw, kFormatFloatLe) == 0) {
            sf = SampleFormat::F32;
        } else if (m_api.hw_params_set_format(m_pcm, hw, kFormatS32Le) == 0) {
            sf = SampleFormat::S32;
        } else if (m_api.hw_params_set_format(m_pcm, hw, kFormatS16Le) == 0) {
            sf = SampleFormat::S16;
        } else {
            freeHw();
            close();
            return makeError(ErrorCode::Unsupported, "ALSA: no supported PCM format (F32/S32/S16)", "alsa");
        }

        if ((rc = m_api.hw_params_set_channels(m_pcm, hw, r.channels)) < 0) {
            freeHw();
            close();
            return makeDeviceError(ErrorCode::Unsupported, std::format("ALSA: channels {} unsupported: {}", r.channels, m_api.errText(rc)),
                             "alsa", rc);
        }

        unsigned int rate = r.sampleRate;
        int dir = 0;
        if ((rc = m_api.hw_params_set_rate_near(m_pcm, hw, &rate, &dir)) < 0) {
            freeHw();
            close();
            return makeDeviceError(ErrorCode::Unsupported, std::format("ALSA: rate {} unsupported: {}", r.sampleRate, m_api.errText(rc)),
                             "alsa", rc);
        }

        snd_pcm_uframes_t period = std::max<u32>(r.bufferFrames, 64);
        snd_pcm_uframes_t buffer = period * 3;
        (void)m_api.hw_params_set_period_size_near(m_pcm, hw, &period, &dir);
        (void)m_api.hw_params_set_buffer_size_near(m_pcm, hw, &buffer);

        if ((rc = m_api.hw_params(m_pcm, hw)) < 0) {
            freeHw();
            close();
            return makeDeviceError(ErrorCode::IoError, std::format("ALSA: snd_pcm_hw_params failed: {}", m_api.errText(rc)),
                             "alsa", rc);
        }
        freeHw();

        if (m_api.sw_params_malloc && m_api.sw_params_free && m_api.sw_params_current &&
            m_api.sw_params_set_start_threshold && m_api.sw_params) {
            snd_pcm_sw_params_t* sw = nullptr;
            if (m_api.sw_params_malloc(&sw) == 0 && sw != nullptr) {
                if (m_api.sw_params_current(m_pcm, sw) == 0) {
                    (void)m_api.sw_params_set_start_threshold(m_pcm, sw, period);
                    (void)m_api.sw_params(m_pcm, sw);
                }
                m_api.sw_params_free(sw);
            }
        }

        m_cb = cb;
        m_user = user;
        m_format = {};
        m_format.sampleRate = rate;
        m_format.channels = r.channels;
        m_format.periodFrames = static_cast<u32>(period);
        m_format.bufferFrames = static_cast<u32>(buffer);
        m_format.deviceName = devName;
        m_format.sampleFormat = sf;
        m_format.estimatedLatencyMs =
            rate > 0 ? static_cast<f64>(buffer) * 1000.0 / static_cast<f64>(rate) : 0.0;

        // 오디오 스레드 무할당을 위해 사전 할당
        m_mixBuffer.assign(static_cast<usize>(m_format.periodFrames) * m_format.channels, 0.f);
        if (sf != SampleFormat::F32) {
            m_outBytes.assign(static_cast<usize>(m_format.periodFrames) * m_format.channels * bytesPerSample(sf), 0);
        } else {
            m_outBytes.clear();
        }
        m_lost.store(false, std::memory_order_release);
        m_bufferedFrames.store(0, std::memory_order_relaxed);
        return m_format;
    }

    Result<void> start() override {
        if (m_pcm == nullptr) {
            return makeError(ErrorCode::InvalidArgument, "ALSA: not open", "alsa");
        }
        if (m_running.load(std::memory_order_acquire)) {
            return {};
        }
        const int rc = m_api.pcm_prepare(m_pcm);
        if (rc < 0) {
            return makeDeviceError(ErrorCode::IoError, std::format("ALSA: snd_pcm_prepare failed: {}", m_api.errText(rc)),
                             "alsa", rc);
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
        if (m_pcm != nullptr) {
            m_api.pcm_drop(m_pcm);
        }
        m_bufferedFrames.store(0, std::memory_order_relaxed);
    }

    void close() noexcept override {
        stop();
        if (m_pcm != nullptr) {
            m_api.pcm_close(m_pcm);
            m_pcm = nullptr;
        }
    }

    bool deviceLost() const noexcept override { return m_lost.load(std::memory_order_acquire); }
    u64 underrunCount() const noexcept override { return m_underruns.load(std::memory_order_relaxed); }
    u64 errorCount() const noexcept override { return m_errors.load(std::memory_order_relaxed); }
    u32 bufferedFrames() const noexcept override { return m_bufferedFrames.load(std::memory_order_relaxed); }

private:
    void threadLoop() {
        (void)axiontela::threading::setCurrentThreadName("sonoryta-alsa");
        const u32 frames = m_format.periodFrames;
        const usize samples = static_cast<usize>(frames) * m_format.channels;
        while (m_running.load(std::memory_order_acquire)) {
            m_cb(m_user, m_mixBuffer.data(), frames);
            const void* srcPtr = m_mixBuffer.data();
            if (m_format.sampleFormat != SampleFormat::F32) {
                convertFromF32(m_mixBuffer.data(), m_format.sampleFormat, Endian::Little, m_outBytes.data(), samples);
                srcPtr = m_outBytes.data();
            }

            if (m_api.pcm_delay != nullptr) {
                snd_pcm_sframes_t delay = 0;
                if (m_api.pcm_delay(m_pcm, &delay) == 0 && delay >= 0) {
                    m_bufferedFrames.store(static_cast<u32>(delay), std::memory_order_relaxed);
                }
            }

            const snd_pcm_sframes_t written = m_api.pcm_writei(m_pcm, srcPtr, frames);
            if (written < 0) {
                const int err = static_cast<int>(written);
                if (err == -EPIPE) {
                    m_underruns.fetch_add(1, std::memory_order_relaxed);
                    if (m_api.pcm_prepare(m_pcm) < 0) {
                        m_errors.fetch_add(1, std::memory_order_relaxed);
                        m_lost.store(true, std::memory_order_release);
                        break;
                    }
                } else if (err == -ESTRPIPE) {
                    // 시스템 절전/일시중지 복구
                    int r = m_api.pcm_resume ? m_api.pcm_resume(m_pcm) : -ENOSYS;
                    if (r < 0) {
                        r = m_api.pcm_prepare(m_pcm);
                    }
                    if (r < 0) {
                        m_errors.fetch_add(1, std::memory_order_relaxed);
                        m_lost.store(true, std::memory_order_release);
                        break;
                    }
                } else if (err == -ENODEV) {
                    m_errors.fetch_add(1, std::memory_order_relaxed);
                    m_lost.store(true, std::memory_order_release);
                    break;
                } else {
                    m_errors.fetch_add(1, std::memory_order_relaxed);
                    if (m_api.pcm_recover(m_pcm, err, 1) < 0) {
                        m_lost.store(true, std::memory_order_release);
                        break;
                    }
                }
            }
        }
    }

    AlsaApi m_api;
    snd_pcm_t* m_pcm = nullptr;
    RenderCallback m_cb = nullptr;
    void* m_user = nullptr;
    StreamFormat m_format;
    std::vector<f32> m_mixBuffer;
    std::vector<u8> m_outBytes;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_lost{false};
    std::atomic<u64> m_underruns{0};
    std::atomic<u64> m_errors{0};
    std::atomic<u32> m_bufferedFrames{0};
    std::thread m_thread;
};

} // namespace

Result<std::unique_ptr<AudioBackend>> makeAlsaBackend() {
    return std::unique_ptr<AudioBackend>(std::make_unique<AlsaBackend>());
}

} // namespace sonoryta::detail
