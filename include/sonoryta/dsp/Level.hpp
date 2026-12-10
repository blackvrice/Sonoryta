#pragma once
// 레벨 · 데시벨 유틸리티 (Sonoryta::DSP — 표준 라이브러리만). 실시간 안전: 모두 할당 없음 · noexcept.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>

namespace sonoryta::dsp {

inline constexpr float kSilenceDb = -150.f; // linearToDb(0) 의 값 (−∞ 대신)

[[nodiscard]] inline float dbToLinear(float db) noexcept {
    return std::pow(10.f, db / 20.f);
}

[[nodiscard]] inline float linearToDb(float gain) noexcept {
    return gain > 0.f ? std::max(20.f * std::log10(gain), kSilenceDb) : kSilenceDb;
}

// 절댓값 최대 (NaN 은 건너뛴다)
[[nodiscard]] inline float peak(std::span<const float> x) noexcept {
    float p = 0.f;
    for (const float v : x) {
        const float a = std::fabs(v);
        p = a > p ? a : p;
    }
    return p;
}

// 제곱 평균 제곱근 — 누적은 double
[[nodiscard]] inline float rms(std::span<const float> x) noexcept {
    if (x.empty()) {
        return 0.f;
    }
    double sum = 0.0;
    for (const float v : x) {
        sum += static_cast<double>(v) * static_cast<double>(v);
    }
    return static_cast<float>(std::sqrt(sum / static_cast<double>(x.size())));
}

// |x| >= threshold 인 표본 수 (기본 0 dBFS)
[[nodiscard]] inline std::size_t countClipped(std::span<const float> x, float threshold = 1.f) noexcept {
    return static_cast<std::size_t>(std::count_if(x.begin(), x.end(), [&](float v) { return std::fabs(v) >= threshold; }));
}

// NaN · ±Inf 를 0 으로 바꾼다. 바꾼 표본 수를 돌려준다
inline std::size_t sanitize(std::span<float> x) noexcept {
    std::size_t n = 0;
    for (float& v : x) {
        if (!std::isfinite(v)) {
            v = 0.f;
            ++n;
        }
    }
    return n;
}

// 최대값이 targetPeak 가 되도록 곱한다 (PCM Normalization). 곱한 배율 (무음이면 1)
inline float normalizePeak(std::span<float> x, float targetPeak = 1.f) noexcept {
    const float p = peak(x);
    if (p <= 0.f) {
        return 1.f;
    }
    const float g = targetPeak / p;
    for (float& v : x) {
        v *= g;
    }
    return g;
}

} // namespace sonoryta::dsp
