// WASAPI 백엔드 (Windows) — 공유 모드 · IAudioClient3 저지연 공유 모드 · 배타 모드 · 이벤트 구동.
//
// 모든 COM 객체는 백엔드 전용 스레드 (MTA) 가 만들고 쓴다 — 앱 스레드의 COM 아파트에 손대지 않는다.
// - 공유 모드: 가능하면 IAudioClient3::InitializeSharedAudioStream 로 저지연 주기를 협상하고,
//   불가하면 IAudioClient::Initialize (AUTOCONVERTPCM) 로 폴백한다.
// - 배타 모드: AUDCLNT_SHAREMODE_EXCLUSIVE + IsFormatSupported 협상 (F32 → S32 → S24 → S16).
//   배타 모드는 다른 앱의 오디오 출력을 차단할 수 있으며, 실패 시 fallbackToShared=true 이면 공유 모드로 전환한다.
// - 장치 손실 (AUDCLNT_E_DEVICE_INVALIDATED · 상태 변경 알림) 과 기본 장치 변경 (IMMNotificationClient) 은
//   원자 플래그로 알리고, 다시 여는 일은 AudioEngine::update 가 한다.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// windows.h 다음
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <axiontela/threading/Thread.hpp>

#include "backend/Backends.hpp"
#include "sonoryta/buffer/SampleConvert.hpp"
#include "sonoryta/format/AudioFormat.hpp"

namespace sonoryta::detail {
namespace {

// {00000001-0000-0010-8000-00AA00389B71} KSDATAFORMAT_SUBTYPE_PCM
constexpr GUID kSubtypePcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
// {00000003-0000-0010-8000-00AA00389B71} KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
constexpr GUID kSubtypeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
// PKEY_Device_FriendlyName
constexpr PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}},
                                       14};

template <class T>
struct ComPtr {
    T* p = nullptr;
    ComPtr() = default;
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ~ComPtr() { reset(); }
    void reset() {
        if (p != nullptr) {
            p->Release();
            p = nullptr;
        }
    }
    T** put() {
        reset();
        return &p;
    }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

std::string narrow(const wchar_t* w) {
    if (w == nullptr) {
        return {};
    }
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) {
        return {};
    }
    std::string s(static_cast<usize>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring widen(std::string_view s) {
    if (s.empty()) {
        return {};
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<usize>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::unexpected<Error> hrError(HRESULT hr, std::string_view what) {
    Error e{ErrorCode::SystemError, std::format("WASAPI: {} failed (HRESULT 0x{:08X})", what, static_cast<u32>(hr)),
            "wasapi", static_cast<i32>(hr)};
    if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == static_cast<HRESULT>(0x80070490) /* E_NOTFOUND */) {
        e.code = ErrorCode::NotFound;
    } else if (hr == E_ACCESSDENIED || hr == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED || hr == AUDCLNT_E_DEVICE_IN_USE) {
        e.code = ErrorCode::PermissionDenied;
    } else if (hr == AUDCLNT_E_UNSUPPORTED_FORMAT) {
        e.code = ErrorCode::Unsupported;
    }
    return std::unexpected(std::move(e));
}

SampleFormat waveFormatToSampleFormat(const WAVEFORMATEX* wfx) noexcept {
    if (wfx == nullptr) {
        return SampleFormat::Unknown;
    }
    if (wfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        return wfx->wBitsPerSample == 64 ? SampleFormat::F64 : SampleFormat::F32;
    }
    if (wfx->wFormatTag == WAVE_FORMAT_PCM) {
        switch (wfx->wBitsPerSample) {
        case 8: return SampleFormat::U8;
        case 16: return SampleFormat::S16;
        case 24: return SampleFormat::S24;
        case 32: return SampleFormat::S32;
        default: return SampleFormat::Unknown;
        }
    }
    if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
        wfx->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wfx);
        if (std::memcmp(&ext->SubFormat, &kSubtypeFloat, sizeof(GUID)) == 0) {
            return wfx->wBitsPerSample == 64 ? SampleFormat::F64 : SampleFormat::F32;
        }
        if (std::memcmp(&ext->SubFormat, &kSubtypePcm, sizeof(GUID)) == 0) {
            switch (wfx->wBitsPerSample) {
            case 8: return SampleFormat::U8;
            case 16: return SampleFormat::S16;
            case 24: return SampleFormat::S24;
            case 32: return SampleFormat::S32;
            default: return SampleFormat::Unknown;
            }
        }
    }
    return SampleFormat::Unknown;
}

WAVEFORMATEXTENSIBLE makeWaveFormat(u32 sampleRate, u16 channels, SampleFormat sf) noexcept {
    WAVEFORMATEXTENSIBLE fmt{};
    const u16 bytesPerSampleVal = static_cast<u16>(bytesPerSample(sf));
    const u16 bits = static_cast<u16>(bytesPerSampleVal * 8);
    fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    fmt.Format.nChannels = channels;
    fmt.Format.nSamplesPerSec = sampleRate;
    fmt.Format.wBitsPerSample = bits;
    fmt.Format.nBlockAlign = static_cast<WORD>(bytesPerSampleVal * channels);
    fmt.Format.nAvgBytesPerSec = sampleRate * fmt.Format.nBlockAlign;
    fmt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    fmt.Samples.wValidBitsPerSample = bits;
    fmt.dwChannelMask = ChannelLayout::defaultFor(channels).mask;
    fmt.SubFormat = isFloat(sf) ? kSubtypeFloat : kSubtypePcm;
    return fmt;
}

std::string friendlyName(IMMDevice* dev) {
    ComPtr<IPropertyStore> props;
    if (FAILED(dev->OpenPropertyStore(STGM_READ, props.put()))) {
        return {};
    }
    PROPVARIANT v;
    PropVariantInit(&v);
    std::string name;
    if (SUCCEEDED(props->GetValue(kFriendlyName, &v)) && v.vt == VT_LPWSTR) {
        name = narrow(v.pwszVal);
    }
    PropVariantClear(&v);
    return name;
}

std::string deviceId(IMMDevice* dev) {
    LPWSTR id = nullptr;
    std::string s;
    if (SUCCEEDED(dev->GetId(&id))) {
        s = narrow(id);
        CoTaskMemFree(id);
    }
    return s;
}

// 기본 장치 변경 · 장치 상태 알림 → 원자 플래그
class NotificationClient final : public IMMNotificationClient {
public:
    NotificationClient(std::atomic<bool>* lost, std::atomic<bool>* defaultChanged, std::wstring deviceId)
        : m_lost(lost), m_defaultChanged(defaultChanged), m_deviceId(std::move(deviceId)) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        const long r = --m_ref;
        if (r == 0) {
            delete this;
        }
        return static_cast<ULONG>(r);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
            *out = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == eRender && role == eConsole) {
            m_defaultChanged->store(true, std::memory_order_release);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR id, DWORD state) override {
        if (id != nullptr && m_deviceId == id && state != DEVICE_STATE_ACTIVE) {
            m_lost->store(true, std::memory_order_release);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR id) override {
        if (id != nullptr && m_deviceId == id) {
            m_lost->store(true, std::memory_order_release);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
    std::atomic<long> m_ref{1};
    std::atomic<bool>* m_lost;
    std::atomic<bool>* m_defaultChanged;
    std::wstring m_deviceId;
};

class WasapiBackend final : public AudioBackend {
public:
    WasapiBackend() {
        m_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        m_audioEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    ~WasapiBackend() override {
        close();
        CloseHandle(m_wake);
        CloseHandle(m_audioEvent);
    }

    BackendKind kind() const noexcept override { return BackendKind::Wasapi; }
    std::string_view name() const noexcept override { return "WASAPI"; }
    BackendCapabilities capabilities() const noexcept override {
        BackendCapabilities c;
        c.realDevice = true;
        c.deviceEnumeration = true;
        c.deviceChangeNotification = true;
        c.exclusiveMode = true;
        c.lowLatencyShared = true;
        return c;
    }

    Result<std::vector<DeviceInfo>> outputDevices() override {
        // 호출 스레드의 COM 아파트를 건드리지 않도록 잠깐 쓰는 MTA 스레드에서 연다
        Result<std::vector<DeviceInfo>> result = std::vector<DeviceInfo>{};
        std::thread t([&] { result = enumerate(); });
        t.join();
        return result;
    }

    Result<StreamFormat> open(const StreamRequest& r, RenderCallback cb, void* user) override {
        close();
        if (cb == nullptr || r.channels == 0 || r.channels > 8 || r.sampleRate == 0) {
            return makeError(ErrorCode::InvalidArgument, "WASAPI: bad stream request");
        }
        m_request = r;
        m_cb = cb;
        m_user = user;
        m_quit = false;
        m_runRequested = false;
        m_lost = false;
        m_defaultChanged = false;
        m_bufferedFrames = 0;
        {
            std::unique_lock lock(m_mutex);
            m_phase = Phase::Opening;
        }
        m_thread = std::thread([this] { threadMain(); });
        std::unique_lock lock(m_mutex);
        m_cv.wait(lock, [&] { return m_phase != Phase::Opening; });
        if (m_phase == Phase::Failed) {
            lock.unlock();
            m_thread.join();
            return std::unexpected(m_openError);
        }
        return m_format;
    }

    Result<void> start() override {
        if (!m_thread.joinable()) {
            return makeError(ErrorCode::InvalidArgument, "WASAPI: not open");
        }
        m_runRequested = true;
        SetEvent(m_wake);
        std::unique_lock lock(m_mutex);
        const bool ok = m_cv.wait_for(lock, std::chrono::seconds(3),
                                      [&] { return m_phase == Phase::Running || m_phase == Phase::Lost; });
        if (!ok || m_phase != Phase::Running) {
            m_runRequested = false;
            return makeError(ErrorCode::IoError, m_startError.empty() ? "WASAPI: start failed" : m_startError,
                             "wasapi");
        }
        return {};
    }

    void stop() noexcept override {
        if (!m_thread.joinable()) {
            return;
        }
        m_runRequested = false;
        SetEvent(m_wake);
        std::unique_lock lock(m_mutex);
        m_cv.wait(lock, [&] { return m_phase != Phase::Running; });
    }

    void close() noexcept override {
        if (!m_thread.joinable()) {
            return;
        }
        m_runRequested = false;
        m_quit = true;
        SetEvent(m_wake);
        m_thread.join();
    }

    bool deviceLost() const noexcept override { return m_lost.load(std::memory_order_acquire); }
    bool consumeDefaultDeviceChanged() noexcept override { return m_defaultChanged.exchange(false); }
    u64 underrunCount() const noexcept override { return m_underruns.load(std::memory_order_relaxed); }
    u64 errorCount() const noexcept override { return m_errors.load(std::memory_order_relaxed); }
    u32 bufferedFrames() const noexcept override { return m_bufferedFrames.load(std::memory_order_relaxed); }

private:
    enum class Phase { Idle, Opening, Opened, Failed, Running, Lost };

    void setPhase(Phase p) {
        {
            std::lock_guard lock(m_mutex);
            m_phase = p;
        }
        m_cv.notify_all();
    }

    static Result<std::vector<DeviceInfo>> enumerate() {
        const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::vector<DeviceInfo> out;
        Result<std::vector<DeviceInfo>> result = out;
        {
            ComPtr<IMMDeviceEnumerator> en;
            HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                          __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(en.put()));
            if (FAILED(hr)) {
                result = hrError(hr, "CoCreateInstance(MMDeviceEnumerator)");
            } else {
                std::string defaultId;
                {
                    ComPtr<IMMDevice> def;
                    if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, def.put()))) {
                        defaultId = deviceId(def.p);
                    }
                }
                ComPtr<IMMDeviceCollection> col;
                hr = en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, col.put());
                UINT count = 0;
                if (SUCCEEDED(hr)) {
                    col->GetCount(&count);
                }
                for (UINT i = 0; i < count; ++i) {
                    ComPtr<IMMDevice> dev;
                    if (FAILED(col->Item(i, dev.put()))) {
                        continue;
                    }
                    DeviceInfo info;
                    info.id = deviceId(dev.p);
                    info.name = friendlyName(dev.p);
                    info.isDefault = info.id == defaultId;
                    info.supportsExclusive = true;
                    ComPtr<IAudioClient3> client3;
                    ComPtr<IAudioClient> client;
                    if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr,
                                                reinterpret_cast<void**>(client3.put())))) {
                        WAVEFORMATEX* mix = nullptr;
                        if (SUCCEEDED(client3->GetMixFormat(&mix)) && mix != nullptr) {
                            info.channels = mix->nChannels;
                            info.sampleRate = mix->nSamplesPerSec;
                            info.sampleFormat = waveFormatToSampleFormat(mix);
                            UINT32 defP = 0, fundP = 0, minP = 0, maxP = 0;
                            if (SUCCEEDED(client3->GetSharedModeEnginePeriod(mix, &defP, &fundP, &minP, &maxP))) {
                                info.defaultPeriodFrames = defP;
                                info.minPeriodFrames = minP;
                                info.maxPeriodFrames = maxP;
                                if (info.sampleRate > 0) {
                                    info.estimatedLatencyMs =
                                        static_cast<f64>(defP) * 1000.0 / static_cast<f64>(info.sampleRate);
                                }
                            }
                            CoTaskMemFree(mix);
                        }
                    } else if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                                       reinterpret_cast<void**>(client.put())))) {
                        WAVEFORMATEX* mix = nullptr;
                        if (SUCCEEDED(client->GetMixFormat(&mix)) && mix != nullptr) {
                            info.channels = mix->nChannels;
                            info.sampleRate = mix->nSamplesPerSec;
                            info.sampleFormat = waveFormatToSampleFormat(mix);
                            REFERENCE_TIME defRt = 0, minRt = 0;
                            if (SUCCEEDED(client->GetDevicePeriod(&defRt, &minRt)) && info.sampleRate > 0) {
                                info.defaultPeriodFrames =
                                    static_cast<u32>(static_cast<f64>(defRt) * info.sampleRate / 10'000'000.0);
                                info.minPeriodFrames =
                                    static_cast<u32>(static_cast<f64>(minRt) * info.sampleRate / 10'000'000.0);
                                info.estimatedLatencyMs = static_cast<f64>(defRt) / 10'000.0;
                            }
                            CoTaskMemFree(mix);
                        }
                    }
                    out.push_back(std::move(info));
                }
                if (FAILED(hr)) {
                    result = hrError(hr, "EnumAudioEndpoints");
                } else {
                    result = std::move(out);
                }
            }
        }
        if (SUCCEEDED(co)) {
            CoUninitialize();
        }
        return result;
    }

    Result<void> initExclusive() {
        // 배타 모드 지원 표본 형식 협상: F32 → S32 → S24 → S16
        constexpr SampleFormat kCandidates[] = {SampleFormat::F32, SampleFormat::S32, SampleFormat::S24,
                                                SampleFormat::S16};
        WAVEFORMATEXTENSIBLE chosen{};
        SampleFormat chosenSf = SampleFormat::Unknown;
        for (SampleFormat sf : kCandidates) {
            WAVEFORMATEXTENSIBLE cand = makeWaveFormat(m_request.sampleRate, m_request.channels, sf);
            const HRESULT hr = m_client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE,
                                                           reinterpret_cast<WAVEFORMATEX*>(&cand), nullptr);
            if (hr == S_OK) {
                chosen = cand;
                chosenSf = sf;
                break;
            }
        }
        if (chosenSf == SampleFormat::Unknown) {
            return makeError(ErrorCode::Unsupported, "WASAPI: exclusive mode does not support requested format",
                             "wasapi");
        }
        REFERENCE_TIME defPeriod = 0, minPeriod = 0;
        m_client->GetDevicePeriod(&defPeriod, &minPeriod);
        REFERENCE_TIME reqPeriod =
            static_cast<REFERENCE_TIME>(10'000'000.0 * static_cast<double>(m_request.bufferFrames) /
                                        static_cast<double>(m_request.sampleRate));
        if (minPeriod > 0 && reqPeriod < minPeriod) {
            reqPeriod = minPeriod;
        }
        if (reqPeriod <= 0) {
            reqPeriod = defPeriod > 0 ? defPeriod : 100'000;
        }
        HRESULT hr = m_client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, reqPeriod,
                                          reqPeriod, reinterpret_cast<WAVEFORMATEX*>(&chosen), nullptr);
        if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
            UINT32 alignedFrames = 0;
            if (SUCCEEDED(m_client->GetBufferSize(&alignedFrames)) && alignedFrames > 0) {
                reqPeriod = static_cast<REFERENCE_TIME>(
                    (10'000'000.0 * static_cast<double>(alignedFrames) / static_cast<double>(m_request.sampleRate)) +
                    0.5);
                m_client.reset();
                hr = m_device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                        reinterpret_cast<void**>(m_client.put()));
                if (SUCCEEDED(hr)) {
                    hr = m_client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                              reqPeriod, reqPeriod, reinterpret_cast<WAVEFORMATEX*>(&chosen), nullptr);
                }
            }
        }
        if (FAILED(hr)) {
            return hrError(hr, "IAudioClient::Initialize(Exclusive)");
        }
        m_exclusiveActive = true;
        m_lowLatencyActive = true;
        m_deviceSampleFormat = chosenSf;
        return {};
    }

    Result<void> initShared() {
        m_exclusiveActive = false;
        m_lowLatencyActive = false;
        m_deviceSampleFormat = SampleFormat::F32;

        // 저지연 공유 모드 (IAudioClient3) 시도: 장치 믹스 포맷과 샘플레이트/채널이 같고 f32 일 때
        if (m_request.lowLatency) {
            ComPtr<IAudioClient3> client3;
            if (SUCCEEDED(m_device->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr,
                                             reinterpret_cast<void**>(client3.put())))) {
                WAVEFORMATEX* mix = nullptr;
                if (SUCCEEDED(client3->GetMixFormat(&mix)) && mix != nullptr) {
                    const SampleFormat mixSf = waveFormatToSampleFormat(mix);
                    if (mixSf == SampleFormat::F32 && mix->nSamplesPerSec == m_request.sampleRate &&
                        mix->nChannels == m_request.channels) {
                        UINT32 defP = 0, fundP = 0, minP = 0, maxP = 0;
                        if (SUCCEEDED(client3->GetSharedModeEnginePeriod(mix, &defP, &fundP, &minP, &maxP)) &&
                            fundP > 0) {
                            UINT32 target = std::clamp<UINT32>(m_request.bufferFrames, minP, maxP);
                            // fundamental 배수로 올림 정렬
                            target = ((target + fundP - 1) / fundP) * fundP;
                            target = std::clamp<UINT32>(target, minP, maxP);
                            if (SUCCEEDED(client3->InitializeSharedAudioStream(
                                    AUDCLNT_STREAMFLAGS_EVENTCALLBACK, target, mix, nullptr))) {
                                m_client.reset();
                                if (SUCCEEDED(client3->QueryInterface(__uuidof(IAudioClient),
                                                                      reinterpret_cast<void**>(m_client.put())))) {
                                    m_lowLatencyActive = true;
                                    m_lowLatencyPeriod = target;
                                    CoTaskMemFree(mix);
                                    return {};
                                }
                            }
                        }
                    }
                    CoTaskMemFree(mix);
                }
            }
        }

        // 표준 공유 모드 (AUTOCONVERTPCM)
        if (!m_client) {
            HRESULT hr = m_device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                            reinterpret_cast<void**>(m_client.put()));
            if (FAILED(hr)) {
                return hrError(hr, "IMMDevice::Activate(IAudioClient)");
            }
        }
        WAVEFORMATEXTENSIBLE fmt = makeWaveFormat(m_request.sampleRate, m_request.channels, SampleFormat::F32);
        const REFERENCE_TIME duration = static_cast<REFERENCE_TIME>(
            10'000'000.0 * static_cast<double>(m_request.bufferFrames) * 2.0 / m_request.sampleRate);
        const HRESULT hr = m_client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                                AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                                    AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                                duration, 0, reinterpret_cast<WAVEFORMATEX*>(&fmt), nullptr);
        if (FAILED(hr)) {
            return hrError(hr, "IAudioClient::Initialize(Shared)");
        }
        return {};
    }

    Result<void> initialize() {
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                      reinterpret_cast<void**>(m_enumerator.put()));
        if (FAILED(hr)) {
            return hrError(hr, "CoCreateInstance(MMDeviceEnumerator)");
        }
        if (m_request.deviceId.empty()) {
            hr = m_enumerator->GetDefaultAudioEndpoint(eRender, eConsole, m_device.put());
        } else {
            const std::wstring id = widen(m_request.deviceId);
            hr = m_enumerator->GetDevice(id.c_str(), m_device.put());
        }
        if (FAILED(hr)) {
            return hrError(hr, m_request.deviceId.empty() ? "GetDefaultAudioEndpoint" : "GetDevice");
        }
        hr = m_device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(m_client.put()));
        if (FAILED(hr)) {
            return hrError(hr, "IMMDevice::Activate(IAudioClient)");
        }

        m_lowLatencyPeriod = 0;
        if (m_request.exclusive) {
            auto ex = initExclusive();
            if (!ex) {
                if (!m_request.fallbackToShared) {
                    return ex;
                }
                // 배타 모드 실패 → IAudioClient 재생성 후 공유 모드 폴백
                m_client.reset();
                if (auto sh = initShared(); !sh) {
                    return sh;
                }
            }
        } else {
            if (auto sh = initShared(); !sh) {
                return sh;
            }
        }

        UINT32 bufferFrames = 0;
        hr = m_client->GetBufferSize(&bufferFrames);
        if (FAILED(hr)) {
            return hrError(hr, "GetBufferSize");
        }
        REFERENCE_TIME period = 0;
        m_client->GetDevicePeriod(&period, nullptr);
        REFERENCE_TIME streamLatency = 0;
        const bool haveLatency = SUCCEEDED(m_client->GetStreamLatency(&streamLatency)) && streamLatency > 0;

        hr = m_client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(m_render.put()));
        if (FAILED(hr)) {
            return hrError(hr, "GetService(IAudioRenderClient)");
        }
        hr = m_client->SetEventHandle(m_audioEvent);
        if (FAILED(hr)) {
            return hrError(hr, "SetEventHandle");
        }

        // 배타 모드에서 f32 가 아닌 형식으로 열렸으면 콜백 무할당을 위해 변환용 중간 버퍼를 미리 할당한다
        if (m_deviceSampleFormat != SampleFormat::F32) {
            m_convertScratch.assign(static_cast<usize>(bufferFrames) * m_request.channels, 0.f);
        } else {
            m_convertScratch.clear();
        }

        const std::string id = deviceId(m_device.p);
        m_notify = new NotificationClient(&m_lost, &m_defaultChanged, widen(id));
        if (FAILED(m_enumerator->RegisterEndpointNotificationCallback(m_notify))) {
            m_notify->Release();
            m_notify = nullptr; // 알림 없이도 동작한다 (손실은 HRESULT 로 안다)
        }
        m_format.sampleRate = m_request.sampleRate;
        m_format.channels = m_request.channels;
        m_format.bufferFrames = bufferFrames;
        if (m_lowLatencyPeriod > 0) {
            m_format.periodFrames = m_lowLatencyPeriod;
        } else if (m_exclusiveActive) {
            m_format.periodFrames = bufferFrames;
        } else {
            m_format.periodFrames =
                period > 0 ? static_cast<u32>(static_cast<double>(period) * m_request.sampleRate / 10'000'000.0)
                           : bufferFrames / 2;
        }
        m_format.deviceName = friendlyName(m_device.p);
        m_format.sampleFormat = m_deviceSampleFormat;
        m_format.exclusive = m_exclusiveActive;
        m_format.lowLatency = m_lowLatencyActive;
        if (haveLatency) {
            m_format.estimatedLatencyMs = static_cast<f64>(streamLatency) / 10'000.0;
        } else if (m_format.sampleRate > 0) {
            m_format.estimatedLatencyMs =
                static_cast<f64>(bufferFrames) * 1000.0 / static_cast<f64>(m_format.sampleRate);
        }
        return {};
    }

    void release() {
        if (m_notify != nullptr && m_enumerator) {
            m_enumerator->UnregisterEndpointNotificationCallback(m_notify);
        }
        if (m_notify != nullptr) {
            m_notify->Release();
            m_notify = nullptr;
        }
        m_render.reset();
        m_client.reset();
        m_device.reset();
        m_enumerator.reset();
    }

    bool fill(UINT32 frames) {
        if (frames == 0) {
            return true;
        }
        BYTE* data = nullptr;
        HRESULT hr = m_render->GetBuffer(frames, &data);
        if (FAILED(hr)) {
            m_errors.fetch_add(1, std::memory_order_relaxed);
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
                m_lost = true;
            }
            return false;
        }
        if (m_deviceSampleFormat == SampleFormat::F32) {
            m_cb(m_user, reinterpret_cast<f32*>(data), frames);
        } else {
            m_cb(m_user, m_convertScratch.data(), frames);
            convertFromF32(m_convertScratch.data(), m_deviceSampleFormat, Endian::Little, data,
                           static_cast<usize>(frames) * m_format.channels);
        }
        hr = m_render->ReleaseBuffer(frames, 0);
        if (FAILED(hr)) {
            m_errors.fetch_add(1, std::memory_order_relaxed);
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
                m_lost = true;
            }
            return false;
        }
        return true;
    }

    void runLoop() {
        DWORD taskIndex = 0;
        HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
        // 처음 버퍼를 채우고 시작
        if (!fill(m_format.bufferFrames)) {
            m_startError = "WASAPI: initial buffer fill failed";
            setPhase(Phase::Lost);
            if (task != nullptr) {
                AvRevertMmThreadCharacteristics(task);
            }
            return;
        }
        HRESULT hr = m_client->Start();
        if (FAILED(hr)) {
            m_errors.fetch_add(1, std::memory_order_relaxed);
            m_startError = hrError(hr, "IAudioClient::Start").error().describe();
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
                m_lost = true;
            }
            setPhase(Phase::Lost);
            if (task != nullptr) {
                AvRevertMmThreadCharacteristics(task);
            }
            return;
        }
        setPhase(Phase::Running);
        bool first = true;
        const HANDLE waits[2] = {m_audioEvent, m_wake};
        while (m_runRequested.load(std::memory_order_acquire) && !m_quit.load(std::memory_order_acquire)) {
            const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 200);
            if (!m_runRequested.load(std::memory_order_acquire) || m_quit.load(std::memory_order_acquire)) {
                break;
            }
            if (w == WAIT_TIMEOUT) {
                continue; // 장치가 멈췄을 수 있다 — 손실이면 다음 호출이 알려 준다
            }
            if (m_exclusiveActive) {
                // 배타 이벤트 구동 모드에서는 매 이벤트마다 bufferFrames 전체를 채운다
                m_bufferedFrames.store(m_format.bufferFrames, std::memory_order_relaxed);
                if (!fill(m_format.bufferFrames)) {
                    m_lost = true;
                    break;
                }
            } else {
                UINT32 padding = 0;
                hr = m_client->GetCurrentPadding(&padding);
                if (FAILED(hr)) {
                    m_errors.fetch_add(1, std::memory_order_relaxed);
                    m_lost = true; // 어떤 실패든 다시 열어야 한다 (엔진이 복구)
                    break;
                }
                m_bufferedFrames.store(padding, std::memory_order_relaxed);
                if (padding == 0 && !first) {
                    m_underruns.fetch_add(1, std::memory_order_relaxed); // 장치 버퍼가 다 비었다
                }
                first = false;
                if (!fill(m_format.bufferFrames - padding)) {
                    m_lost = true;
                    break;
                }
            }
        }
        m_client->Stop();
        m_client->Reset();
        m_bufferedFrames.store(0, std::memory_order_relaxed);
        if (task != nullptr) {
            AvRevertMmThreadCharacteristics(task);
        }
        setPhase(m_lost ? Phase::Lost : Phase::Opened);
    }

    void threadMain() {
        (void)axiontela::threading::setCurrentThreadName("sonoryta-wasapi");
        const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (auto r = initialize(); !r) {
            m_openError = r.error();
            release();
            if (SUCCEEDED(co)) {
                CoUninitialize();
            }
            setPhase(Phase::Failed);
            return;
        }
        setPhase(Phase::Opened);
        while (!m_quit.load(std::memory_order_acquire)) {
            if (!m_runRequested.load(std::memory_order_acquire) || m_lost.load(std::memory_order_acquire)) {
                WaitForSingleObject(m_wake, INFINITE);
                continue;
            }
            runLoop();
            if (m_lost.load(std::memory_order_acquire)) {
                // 장치를 잃었다 — 엔진이 닫고 다시 열 때까지 기다린다
                continue;
            }
        }
        release();
        if (SUCCEEDED(co)) {
            CoUninitialize();
        }
        setPhase(Phase::Idle);
    }

    StreamRequest m_request;
    RenderCallback m_cb = nullptr;
    void* m_user = nullptr;
    StreamFormat m_format;
    Error m_openError;
    std::string m_startError;
    bool m_exclusiveActive = false;
    bool m_lowLatencyActive = false;
    u32 m_lowLatencyPeriod = 0;
    SampleFormat m_deviceSampleFormat = SampleFormat::F32;
    std::vector<f32> m_convertScratch;

    HANDLE m_wake = nullptr;
    HANDLE m_audioEvent = nullptr;
    std::thread m_thread;
    std::mutex m_mutex; // 제어 스레드 ↔ 백엔드 스레드 상태 전환에만 (렌더 경로에서는 잡지 않는다)
    std::condition_variable m_cv;
    Phase m_phase = Phase::Idle;
    std::atomic<bool> m_quit{false};
    std::atomic<bool> m_runRequested{false};
    std::atomic<bool> m_lost{false};
    std::atomic<bool> m_defaultChanged{false};
    std::atomic<u64> m_underruns{0};
    std::atomic<u64> m_errors{0};
    std::atomic<u32> m_bufferedFrames{0};

    ComPtr<IMMDeviceEnumerator> m_enumerator;
    ComPtr<IMMDevice> m_device;
    ComPtr<IAudioClient> m_client;
    ComPtr<IAudioRenderClient> m_render;
    NotificationClient* m_notify = nullptr;
};

} // namespace

Result<std::unique_ptr<AudioBackend>> makeWasapiBackend() {
    return std::unique_ptr<AudioBackend>(std::make_unique<WasapiBackend>());
}

} // namespace sonoryta::detail
