#pragma once
// 창 함수 (Sonoryta::DSP). STFT · 스펙트럼 분석 · FIR 설계에 쓴다.

#include <cstddef>
#include <span>
#include <string_view>

namespace sonoryta::dsp {

enum class WindowType : unsigned char { Rectangular, Hann, Hamming, Blackman, BlackmanHarris };

[[nodiscard]] std::string_view windowName(WindowType type) noexcept;

// periodic = true: 스펙트럼 분석용 (N 주기, DFT-even). false: 대칭 (필터 설계용)
void fillWindow(std::span<float> out, WindowType type, bool periodic = true) noexcept;

// 창의 평균 (coherent gain) — 사인파 진폭 보정에 쓴다
[[nodiscard]] float coherentGain(std::span<const float> window) noexcept;

// out[i] = in[i] * window[i]
void applyWindow(std::span<const float> in, std::span<const float> window, std::span<float> out) noexcept;

} // namespace sonoryta::dsp
