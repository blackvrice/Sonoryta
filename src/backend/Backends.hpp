#pragma once
// 내부: 백엔드 생성 함수 (backend/Backend.cpp 가 고른다)
#include <memory>

#include "sonoryta/backend/Backend.hpp"

namespace sonoryta::detail {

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
