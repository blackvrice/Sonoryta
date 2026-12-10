#pragma once
// SIMD 믹싱 기본 연산 (Sonoryta::DSP). 실행 중에 CPU 기능을 본다 (x86-64: AVX2 → SSE2, ARM64: NEON, 그 밖: 스칼라).
// 모든 함수는 정렬을 요구하지 않는다 · 할당 없음 · noexcept. 스칼라 판과 결과가 같다 (덧셈 순서가 같다).

#include <cstddef>
#include <string_view>

namespace sonoryta::dsp::simd {

enum class Level : unsigned char { Scalar, Sse2, Avx2, Neon };

[[nodiscard]] Level detectedLevel() noexcept;   // 이 CPU 가 지원하는 최고 수준
[[nodiscard]] Level activeLevel() noexcept;     // 지금 쓰는 수준
void forceLevel(Level level) noexcept;          // 시험 · 벤치마크용 (지원하지 않는 수준이면 무시)
[[nodiscard]] std::string_view levelName(Level level) noexcept;

// dst[i] += src[i] * gain
void mixAdd(float* dst, const float* src, float gain, std::size_t n) noexcept;
// dst[i] *= gain
void applyGain(float* dst, float gain, std::size_t n) noexcept;
// dst[i] *= g0 + (g1 - g0) * i / n   (선형 램프 — 마지막 표본은 g1 직전)
void applyGainRamp(float* dst, float g0, float g1, std::size_t n) noexcept;
// 최대 |x|
[[nodiscard]] float peakAbs(const float* src, std::size_t n) noexcept;

} // namespace sonoryta::dsp::simd
