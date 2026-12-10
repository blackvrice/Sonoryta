// WASAPI 백엔드 (Windows) — 공유 모드 · 이벤트 구동 · AUTOCONVERTPCM.
//
// 모든 COM 객체는 백엔드 전용 스레드 (MTA) 가 만들고 쓴다 — 앱 스레드의 COM 아파트에 손대지 않는다.
// 요청한 표본율 · 채널의 f32 형식으로 초기화하고 (OS 가 장치 믹스 형식으로 바꾼다) 장치 버퍼에 직접 렌더한다.
// 장치 손실 (AUDCLNT_E_DEVICE_INVALIDATED · 상태 변경 알림) 과 기본 장치 변경 (IMMNotificationClient) 은
// 원자 플래그로 알리고, 다시 여는 일은 AudioEngine::update 가 한다.
// 배타 모드 · 루프백 캡처 · IAudioClient3 저지연 주기는 [계획] (capabilities 가 false).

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

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <format>
#include <mutex>
#include <string>
#include <thread>

#include <axiontela/threading/Thread.hpp>

#include "backend/Backends.hpp"
#include "sonoryta/format/AudioFormat.hpp"

namespace sonoryta::detail {
namespace {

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
    } else if (hr == E_ACCESSDENIED) {
        e.code = ErrorCode::PermissionDenied;
    } else if (hr == AUDCLNT_E_UNSUPPORTED_FORMAT) {
        e.code = ErrorCode::Unsupported;
    }
    return std::unexpected(std::move(e));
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
            return makeError(ErrorCode::IoError, m_startError.empty() ? "WASAPI: start failed" : m_startError, "wasapi");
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
                    ComPtr<IAudioClient> client;
                    if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                                reinterpret_cast<void**>(client.put())))) {
                        WAVEFORMATEX* mix = nullptr;
                        if (SUCCEEDED(client->GetMixFormat(&mix)) && mix != nullptr) {
                            info.channels = mix->nChannels;
                            info.sampleRate = mix->nSamplesPerSec;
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
        WAVEFORMATEXTENSIBLE fmt{};
        fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        fmt.Format.nChannels = m_request.channels;
        fmt.Format.nSamplesPerSec = m_request.sampleRate;
        fmt.Format.wBitsPerSample = 32;
        fmt.Format.nBlockAlign = static_cast<WORD>(4 * m_request.channels);
        fmt.Format.nAvgBytesPerSec = m_request.sampleRate * fmt.Format.nBlockAlign;
        fmt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        fmt.Samples.wValidBitsPerSample = 32;
        fmt.dwChannelMask = ChannelLayout::defaultFor(m_request.channels).mask;
        fmt.SubFormat = kSubtypeFloat;
        const REFERENCE_TIME duration = static_cast<REFERENCE_TIME>(
            10'000'000.0 * static_cast<double>(m_request.bufferFrames) * 2.0 / m_request.sampleRate);
        hr = m_client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                  AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                      AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                  duration, 0, reinterpret_cast<WAVEFORMATEX*>(&fmt), nullptr);
        if (FAILED(hr)) {
            return hrError(hr, "IAudioClient::Initialize");
        }
        UINT32 bufferFrames = 0;
        hr = m_client->GetBufferSize(&bufferFrames);
        if (FAILED(hr)) {
            return hrError(hr, "GetBufferSize");
        }
        REFERENCE_TIME period = 0;
        m_client->GetDevicePeriod(&period, nullptr);
        hr = m_client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(m_render.put()));
        if (FAILED(hr)) {
            return hrError(hr, "GetService(IAudioRenderClient)");
        }
        hr = m_client->SetEventHandle(m_audioEvent);
        if (FAILED(hr)) {
            return hrError(hr, "SetEventHandle");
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
        m_format.periodFrames =
            period > 0 ? static_cast<u32>(static_cast<double>(period) * m_request.sampleRate / 10'000'000.0)
                       : bufferFrames / 2;
        m_format.deviceName = friendlyName(m_device.p);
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
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
                m_lost = true;
            }
            return false;
        }
        m_cb(m_user, reinterpret_cast<f32*>(data), frames);
        hr = m_render->ReleaseBuffer(frames, 0);
        if (FAILED(hr)) {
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
            UINT32 padding = 0;
            hr = m_client->GetCurrentPadding(&padding);
            if (FAILED(hr)) {
                m_lost = true; // 어떤 실패든 다시 열어야 한다 (엔진이 복구)
                break;
            }
            if (padding == 0 && !first) {
                m_underruns.fetch_add(1, std::memory_order_relaxed); // 장치 버퍼가 다 비었다
            }
            first = false;
            if (!fill(m_format.bufferFrames - padding)) {
                m_lost = true;
                break;
            }
        }
        m_client->Stop();
        m_client->Reset();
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
