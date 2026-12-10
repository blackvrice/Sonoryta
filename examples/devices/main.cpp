// 사용할 수 있는 백엔드와 출력 장치를 나열한다.
//   sonoryta_devices
#include <cstdio>

#include <sonoryta/audio.hpp>

using namespace sonoryta;

int main() {
    std::printf("Sonoryta %s\n", SONORYTA_VERSION_STRING);
    for (BackendKind kind : {BackendKind::Wasapi, BackendKind::Null, BackendKind::Offline}) {
        const bool available = backendAvailable(kind);
        std::printf("\n[%.*s] %s\n", static_cast<int>(backendKindName(kind).size()), backendKindName(kind).data(),
                    available ? "available" : "not built / not available");
        if (!available) {
            continue;
        }
        auto devices = listOutputDevices(kind);
        if (!devices) {
            std::printf("  error: %s\n", devices.error().describe().c_str());
            continue;
        }
        for (const DeviceInfo& d : *devices) {
            std::printf("  %s %s  (%u ch, %u Hz)\n    id: %s\n", d.isDefault ? "*" : " ", d.name.c_str(),
                        static_cast<unsigned>(d.channels), d.sampleRate, d.id.c_str());
        }
    }
    return 0;
}
