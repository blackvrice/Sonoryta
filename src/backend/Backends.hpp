#pragma once
// 내부: 백엔드 생성 함수 (backend/Backend.cpp 가 고른다)
#include <memory>
#include <string>
#include <utility>

#include "sonoryta/backend/Backend.hpp"

namespace sonoryta::detail {

// makeError + 운영체제 · 드라이버 오류 번호 (Error::systemCode)
[[nodiscard]] inline std::unexpected<axiontela::Error> makeDeviceError(ErrorCode code, std::string message,
                                                                       std::string context, i32 systemCode) {
    return std::unexpected<axiontela::Error>(
        axiontela::Error{code, std::move(message), std::move(context), systemCode});
}

[[nodiscard]] std::unique_ptr<AudioBackend> makeNullBackend();
[[nodiscard]] std::unique_ptr<AudioBackend> makeOfflineBackend();
#if defined(SONORYTA_HAS_WASAPI)
[[nodiscard]] Result<std::unique_ptr<AudioBackend>> makeWasapiBackend();
#endif
#if defined(SONORYTA_HAS_ALSA)
[[nodiscard]] Result<std::unique_ptr<AudioBackend>> makeAlsaBackend();
#endif
#if defined(SONORYTA_HAS_PULSEAUDIO)
[[nodiscard]] Result<std::unique_ptr<AudioBackend>> makePulseAudioBackend();
#endif
#if defined(SONORYTA_HAS_COREAUDIO)
[[nodiscard]] Result<std::unique_ptr<AudioBackend>> makeCoreAudioBackend();
#endif

} // namespace sonoryta::detail
