#pragma once
// Sonoryta 공통 형식 (Sonoryta::Core). 정수 별칭 · 오류 · 핸들은 Axiontela Base 의 것을 그대로 쓴다 (중복 구현 없음).
//
// 오류 정책 (Axiontela 와 같다):
//   - 외부 입력 (파일 · 장치 · 사용자 값) 의 실패는 Result<T> (= std::expected<T, Error>) 로 돌려준다.
//   - SDK 는 예외를 밖으로 던지지 않는다. 오디오 스레드에서는 예외를 쓰지 않는다.
//   - 지원하지 않는 기능은 ErrorCode::Unsupported.

#include <axiontela/base/Error.hpp>
#include <axiontela/base/Handle.hpp>
#include <axiontela/base/Types.hpp>

#include <string_view>

#include <sonoryta/core/Version.hpp>

namespace sonoryta {

using axiontela::f32;
using axiontela::f64;
using axiontela::i16;
using axiontela::i32;
using axiontela::i64;
using axiontela::i8;
using axiontela::u16;
using axiontela::u32;
using axiontela::u64;
using axiontela::u8;
using axiontela::usize;

using axiontela::Error;
using axiontela::ErrorCode;
using axiontela::makeError;
using axiontela::Result;

template <class Tag>
using Handle = axiontela::Handle<Tag>;

struct VersionInfo {
    u32 major = 0;
    u32 minor = 0;
    u32 patch = 0;
    std::string_view string;
    std::string_view gitCommit;
};

// 링크된 라이브러리의 버전 (헤더의 SONORYTA_VERSION_* 와 비교해 ABI 불일치를 찾는다)
[[nodiscard]] VersionInfo version() noexcept;

} // namespace sonoryta
