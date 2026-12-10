#pragma once
// 표본 형식 변환 · 엇갈림 ↔ 평면 (Sonoryta::Core). 실시간 안전: 할당 · 잠금 없음, noexcept.
//
// 정수 → f32: v / 2^(bits-1)  (s16: −32768 → −1.0, 32767 → 0.99997). U8 은 (v − 128) / 128.
// f32 → 정수: clamp(x, −1, 1) × 2^(bits-1) 을 반올림하고 최댓값으로 자른다 — 정수 → f32 → 정수 는 정확히 같은 값.
// NaN 은 0, ±Inf 는 ±끝값. f64 ↔ f32 는 그대로 (범위를 자르지 않는다 — f32 → f64 → f32 가 같은 값).

#include <bit>

#include <sonoryta/format/AudioFormat.hpp>

namespace sonoryta {

enum class Endian : u8 { Little, Big };

[[nodiscard]] constexpr Endian nativeEndian() noexcept {
    return std::endian::native == std::endian::little ? Endian::Little : Endian::Big;
}

// src: samples 개의 fmt 표본 (바이트 · endian 그대로) → dst f32
void convertToF32(const void* src, SampleFormat fmt, Endian endian, f32* dst, usize samples) noexcept;
// src f32 → dst: samples 개의 fmt 표본
void convertFromF32(const f32* src, SampleFormat fmt, Endian endian, void* dst, usize samples) noexcept;
// 임의 형식 간 (f32 를 거친다 — 정수 비트 깊이를 줄이면 반올림)
void convertSamples(const void* src, SampleFormat srcFmt, Endian srcEndian, void* dst, SampleFormat dstFmt,
                    Endian dstEndian, usize samples) noexcept;

// 평면 → 엇갈림, 엇갈림 → 평면
void interleave(const f32* const* planar, u16 channels, u32 frames, f32* out) noexcept;
void deinterleave(const f32* interleaved, u16 channels, u32 frames, f32* const* out) noexcept;

// 바이트 순서 뒤집기 (제자리) — bytesPerSample 1 · 2 · 3 · 4 · 8
void swapEndianInPlace(void* data, u32 bytesPerSample, usize samples) noexcept;

} // namespace sonoryta
