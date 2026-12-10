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

} // namespace sonoryta::detail
