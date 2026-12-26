// macOS CoreAudio AudioUnit 백엔드 (Sonoryta::Audio) — HALOutput / DefaultOutput.
//
// - AudioObjectGetPropertyData 로 출력 장치 열거, 기본 장치, 표본율, 버퍼 크기를 조회한다.
// - AudioUnit RenderCallback 은 CoreAudio 실시간 오디오 스레드에서 불리며 힙 할당 · 잠금이 없다.
// - kAudioHardwarePropertyDefaultOutputDevice 및 kAudioDevicePropertyDeviceIsAlive 리스너로
//   기본 장치 변경과 장치 손실을 원자 플래그로 알린다.

#include <AudioToolbox/AudioToolbox.h>
#include <AudioUnit/AudioUnit.h>
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#include "backend/Backends.hpp"

namespace sonoryta::detail {
namespace {

std::string cfToUtf8(CFStringRef s) {
    if (s == nullptr) {
        return {};
    }
    const CFIndex len = CFStringGetLength(s);
    const CFIndex maxSize = CFStringGetMaximumSizeForEncoding(len, kCFStringEncodingUTF8) + 1;
    std::string out(static_cast<usize>(maxSize), '\0');
    if (CFStringGetCString(s, out.data(), maxSize, kCFStringEncodingUTF8)) {
        out.resize(std::strlen(out.c_str()));
        return out;
    }
    return {};
}

u16 queryOutputChannels(AudioDeviceID dev) {
    AudioObjectPropertyAddress addr{kAudioDevicePropertyStreamConfiguration, kAudioDevicePropertyScopeOutput,
                                    kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(dev, &addr, 0, nullptr, &size) != noErr || size == 0) {
        return 0;
    }
    std::vector<u8> buf(size);
    if (AudioObjectGetPropertyData(dev, &addr, 0, nullptr, &size, buf.data()) != noErr) {
        return 0;
    }
    const auto* list = reinterpret_cast<const AudioBufferList*>(buf.data());
    u32 channels = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i) {
        channels += list->mBuffers[i].mNumberChannels;
    }
    return static_cast<u16>(std::min<u32>(channels, 64));
}

AudioDeviceID defaultOutputDevice() {
    AudioDeviceID dev = kAudioObjectUnknown;
    UInt32 size = sizeof(dev);
    AudioObjectPropertyAddress addr{kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr, &size, &dev) != noErr) {
        return kAudioObjectUnknown;
    }
    return dev;
}

class CoreAudioBackend final : public AudioBackend {
public:
    ~CoreAudioBackend() override { close(); }

    BackendKind kind() const noexcept override { return BackendKind::CoreAudio; }
    std::string_view name() const noexcept override { return "CoreAudio"; }
    BackendCapabilities capabilities() const noexcept override {
        BackendCapabilities c;
        c.realDevice = true;
        c.deviceEnumeration = true;
        c.deviceChangeNotification = true;
        return c;
    }

    Result<std::vector<DeviceInfo>> outputDevices() override {
        AudioObjectPropertyAddress addr{kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal,
                                        kAudioObjectPropertyElementMain};
        UInt32 size = 0;
        OSStatus st = AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0, nullptr, &size);
        if (st != noErr) {
            return makeDeviceError(ErrorCode::SystemError, std::format("CoreAudio: device list size failed ({})", st),
                             "coreaudio", static_cast<i32>(st));
        }
        const usize count = size / sizeof(AudioDeviceID);
        std::vector<AudioDeviceID> ids(count);
        if (count > 0) {
            st = AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr, &size, ids.data());
            if (st != noErr) {
                return makeDeviceError(ErrorCode::SystemError, std::format("CoreAudio: device list failed ({})", st),
                                 "coreaudio", static_cast<i32>(st));
            }
        }
        const AudioDeviceID defDev = defaultOutputDevice();
        std::vector<DeviceInfo> out;
        for (AudioDeviceID dev : ids) {
            const u16 ch = queryOutputChannels(dev);
            if (ch == 0) {
                continue;
            }
            DeviceInfo info;
            info.id = std::to_string(dev);
            info.channels = ch;
            info.isDefault = (dev == defDev);
            info.sampleFormat = SampleFormat::F32;

            CFStringRef cfName = nullptr;
            UInt32 nameSize = sizeof(cfName);
            AudioObjectPropertyAddress nameAddr{kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal,
                                                kAudioObjectPropertyElementMain};
            if (AudioObjectGetPropertyData(dev, &nameAddr, 0, nullptr, &nameSize, &cfName) == noErr &&
                cfName != nullptr) {
                info.name = cfToUtf8(cfName);
                CFRelease(cfName);
            } else {
                info.name = "CoreAudio Device " + info.id;
            }

            Float64 rate = 0.0;
            UInt32 rateSize = sizeof(rate);
            AudioObjectPropertyAddress rateAddr{kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeOutput,
                                                kAudioObjectPropertyElementMain};
            if (AudioObjectGetPropertyData(dev, &rateAddr, 0, nullptr, &rateSize, &rate) == noErr && rate > 0.0) {
                info.sampleRate = static_cast<u32>(rate);
            }

            UInt32 bufFrames = 0;
            UInt32 bufSize = sizeof(bufFrames);
            AudioObjectPropertyAddress bufAddr{kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeOutput,
                                               kAudioObjectPropertyElementMain};
            if (AudioObjectGetPropertyData(dev, &bufAddr, 0, nullptr, &bufSize, &bufFrames) == noErr && bufFrames > 0) {
                info.defaultPeriodFrames = bufFrames;
                if (info.sampleRate > 0) {
                    info.estimatedLatencyMs = static_cast<f64>(bufFrames) * 1000.0 / static_cast<f64>(info.sampleRate);
                }
            }
            out.push_back(std::move(info));
        }
        return out;
    }

    Result<StreamFormat> open(const StreamRequest& r, RenderCallback cb, void* user) override {
        close();
        if (cb == nullptr || r.channels == 0 || r.channels > 8 || r.sampleRate == 0) {
            return makeError(ErrorCode::InvalidArgument, "CoreAudio: bad stream request", "coreaudio");
        }

        AudioDeviceID targetDev = defaultOutputDevice();
        if (!r.deviceId.empty()) {
            try {
                targetDev = static_cast<AudioDeviceID>(std::stoul(r.deviceId));
            } catch (...) {
                return makeError(ErrorCode::InvalidArgument, "CoreAudio: invalid deviceId", "coreaudio");
            }
        }
        if (targetDev == kAudioObjectUnknown) {
            return makeError(ErrorCode::NotFound, "CoreAudio: no output audio device found", "coreaudio");
        }

        AudioComponentDescription desc{};
        desc.componentType = kAudioUnitType_Output;
        desc.componentSubType = r.deviceId.empty() ? kAudioUnitSubType_DefaultOutput : kAudioUnitSubType_HALOutput;
        desc.componentManufacturer = kAudioUnitManufacturer_Apple;
        AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
        if (comp == nullptr) {
            return makeError(ErrorCode::Unsupported, "CoreAudio: Output AudioComponent not found", "coreaudio");
        }

        OSStatus st = AudioComponentInstanceNew(comp, &m_unit);
        if (st != noErr || m_unit == nullptr) {
            return makeDeviceError(ErrorCode::SystemError, std::format("CoreAudio: AudioComponentInstanceNew failed ({})", st),
                             "coreaudio", static_cast<i32>(st));
        }

        if (!r.deviceId.empty()) {
            st = AudioUnitSetProperty(m_unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0,
                                      &targetDev, sizeof(targetDev));
            if (st != noErr) {
                close();
                return makeDeviceError(ErrorCode::NotFound, std::format("CoreAudio: set device failed ({})", st), "coreaudio",
                                 static_cast<i32>(st));
            }
        }

        // 요청 버퍼 크기 협상 (실패해도 무시하고 장치 값 사용)
        UInt32 reqFrames = std::clamp<u32>(r.bufferFrames, 64, 4096);
        AudioObjectPropertyAddress bufAddr{kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeOutput,
                                           kAudioObjectPropertyElementMain};
        (void)AudioObjectSetPropertyData(targetDev, &bufAddr, 0, nullptr, sizeof(reqFrames), &reqFrames);

        AudioStreamBasicDescription asbd{};
        asbd.mSampleRate = static_cast<Float64>(r.sampleRate);
        asbd.mFormatID = kAudioFormatLinearPCM;
        asbd.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
        asbd.mFramesPerPacket = 1;
        asbd.mChannelsPerFrame = r.channels;
        asbd.mBitsPerChannel = 32;
        asbd.mBytesPerFrame = static_cast<UInt32>(r.channels * sizeof(f32));
        asbd.mBytesPerPacket = asbd.mBytesPerFrame;

        st = AudioUnitSetProperty(m_unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &asbd,
                                  sizeof(asbd));
        if (st != noErr) {
            close();
            return makeDeviceError(ErrorCode::Unsupported, std::format("CoreAudio: set stream format failed ({})", st),
                             "coreaudio", static_cast<i32>(st));
        }

        m_cb = cb;
        m_user = user;
        m_device = targetDev;
        m_lost.store(false, std::memory_order_release);
        m_defaultChanged.store(false, std::memory_order_release);

        AURenderCallbackStruct cbStruct{};
        cbStruct.inputProc = &CoreAudioBackend::renderProc;
        cbStruct.inputProcRefCon = this;
        st = AudioUnitSetProperty(m_unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cbStruct,
                                  sizeof(cbStruct));
        if (st != noErr) {
            close();
            return makeDeviceError(ErrorCode::SystemError, std::format("CoreAudio: set render callback failed ({})", st),
                             "coreaudio", static_cast<i32>(st));
        }

        st = AudioUnitInitialize(m_unit);
        if (st != noErr) {
            close();
            return makeDeviceError(ErrorCode::SystemError, std::format("CoreAudio: AudioUnitInitialize failed ({})", st),
                             "coreaudio", static_cast<i32>(st));
        }

        // 기본 장치 변경 · 장치 생존 리스너 등록
        AudioObjectPropertyAddress defAddr{kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal,
                                           kAudioObjectPropertyElementMain};
        if (AudioObjectAddPropertyListener(kAudioObjectSystemObject, &defAddr, &CoreAudioBackend::onDefaultChanged,
                                           this) == noErr) {
            m_hasDefaultListener = true;
        }
        AudioObjectPropertyAddress aliveAddr{kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal,
                                             kAudioObjectPropertyElementMain};
        if (AudioObjectAddPropertyListener(m_device, &aliveAddr, &CoreAudioBackend::onDeviceAliveChanged, this) ==
            noErr) {
            m_hasAliveListener = true;
        }

        UInt32 actualBuf = reqFrames;
        UInt32 actualSize = sizeof(actualBuf);
        (void)AudioObjectGetPropertyData(m_device, &bufAddr, 0, nullptr, &actualSize, &actualBuf);

        CFStringRef cfName = nullptr;
        UInt32 nameSize = sizeof(cfName);
        AudioObjectPropertyAddress nameAddr{kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal,
                                            kAudioObjectPropertyElementMain};
        std::string devName = "CoreAudio Output";
        if (AudioObjectGetPropertyData(m_device, &nameAddr, 0, nullptr, &nameSize, &cfName) == noErr &&
            cfName != nullptr) {
            devName = cfToUtf8(cfName);
            CFRelease(cfName);
        }

        m_format = {};
        m_format.sampleRate = r.sampleRate;
        m_format.channels = r.channels;
        m_format.periodFrames = actualBuf;
        m_format.bufferFrames = actualBuf;
        m_format.deviceName = std::move(devName);
        m_format.sampleFormat = SampleFormat::F32;
        m_format.estimatedLatencyMs =
            r.sampleRate > 0 ? static_cast<f64>(actualBuf) * 1000.0 / static_cast<f64>(r.sampleRate) : 0.0;
        return m_format;
    }

    Result<void> start() override {
        if (m_unit == nullptr) {
            return makeError(ErrorCode::InvalidArgument, "CoreAudio: not open", "coreaudio");
        }
        const OSStatus st = AudioOutputUnitStart(m_unit);
        if (st != noErr) {
            m_errors.fetch_add(1, std::memory_order_relaxed);
            return makeDeviceError(ErrorCode::IoError, std::format("CoreAudio: AudioOutputUnitStart failed ({})", st),
                             "coreaudio", static_cast<i32>(st));
        }
        m_running.store(true, std::memory_order_release);
        return {};
    }

    void stop() noexcept override {
        if (m_unit != nullptr && m_running.exchange(false, std::memory_order_acq_rel)) {
            AudioOutputUnitStop(m_unit);
        }
    }

    void close() noexcept override {
        stop();
        if (m_hasDefaultListener) {
            AudioObjectPropertyAddress defAddr{kAudioHardwarePropertyDefaultOutputDevice,
                                               kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
            AudioObjectRemovePropertyListener(kAudioObjectSystemObject, &defAddr, &CoreAudioBackend::onDefaultChanged,
                                              this);
            m_hasDefaultListener = false;
        }
        if (m_hasAliveListener && m_device != kAudioObjectUnknown) {
            AudioObjectPropertyAddress aliveAddr{kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal,
                                                 kAudioObjectPropertyElementMain};
            AudioObjectRemovePropertyListener(m_device, &aliveAddr, &CoreAudioBackend::onDeviceAliveChanged, this);
            m_hasAliveListener = false;
        }
        if (m_unit != nullptr) {
            AudioUnitUninitialize(m_unit);
            AudioComponentInstanceDispose(m_unit);
            m_unit = nullptr;
        }
        m_device = kAudioObjectUnknown;
    }

    bool deviceLost() const noexcept override { return m_lost.load(std::memory_order_acquire); }
    bool consumeDefaultDeviceChanged() noexcept override { return m_defaultChanged.exchange(false); }
    u64 errorCount() const noexcept override { return m_errors.load(std::memory_order_relaxed); }

private:
    static OSStatus renderProc(void* inRefCon, AudioUnitRenderActionFlags* /*ioActionFlags*/,
                               const AudioTimeStamp* /*inTimeStamp*/, UInt32 /*inBusNumber*/, UInt32 inNumberFrames,
                               AudioBufferList* ioData) noexcept {
        auto* self = static_cast<CoreAudioBackend*>(inRefCon);
        if (ioData == nullptr || ioData->mNumberBuffers == 0 || ioData->mBuffers[0].mData == nullptr) {
            return noErr;
        }
        auto* out = static_cast<f32*>(ioData->mBuffers[0].mData);
        if (self->m_cb != nullptr && self->m_running.load(std::memory_order_relaxed)) {
            self->m_cb(self->m_user, out, inNumberFrames);
        } else {
            std::memset(out, 0, static_cast<usize>(inNumberFrames) * self->m_format.channels * sizeof(f32));
        }
        return noErr;
    }

    static OSStatus onDefaultChanged(AudioObjectID, UInt32, const AudioObjectPropertyAddress*, void* client) {
        auto* self = static_cast<CoreAudioBackend*>(client);
        self->m_defaultChanged.store(true, std::memory_order_release);
        return noErr;
    }

    static OSStatus onDeviceAliveChanged(AudioObjectID dev, UInt32, const AudioObjectPropertyAddress*, void* client) {
        auto* self = static_cast<CoreAudioBackend*>(client);
        UInt32 alive = 1;
        UInt32 size = sizeof(alive);
        AudioObjectPropertyAddress addr{kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal,
                                        kAudioObjectPropertyElementMain};
        if (AudioObjectGetPropertyData(dev, &addr, 0, nullptr, &size, &alive) != noErr || alive == 0) {
            self->m_lost.store(true, std::memory_order_release);
        }
        return noErr;
    }

    AudioUnit m_unit = nullptr;
    AudioDeviceID m_device = kAudioObjectUnknown;
    bool m_hasDefaultListener = false;
    bool m_hasAliveListener = false;
    RenderCallback m_cb = nullptr;
    void* m_user = nullptr;
    StreamFormat m_format;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_lost{false};
    std::atomic<bool> m_defaultChanged{false};
    std::atomic<u64> m_errors{0};
};

} // namespace

Result<std::unique_ptr<AudioBackend>> makeCoreAudioBackend() {
    return std::unique_ptr<AudioBackend>(std::make_unique<CoreAudioBackend>());
}

} // namespace sonoryta::detail
