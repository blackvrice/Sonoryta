#pragma once
// 실시간 안전 오디오 페이드 및 크로스페이드 유틸리티 (Sonoryta::DSP, v0.3.0).
// 표준 라이브러리만 사용하며 힙 할당 없이 noexcept로 동작한다.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>

namespace sonoryta::dsp {

/// 페이드 곡선 종류.
enum class FadeCurve {
    Linear,     ///< 선형 페이드: g(t) = t
    EqualPower, ///< 등파워(코사인/사인) 페이드: g_in^2 + g_out^2 == 1
    SCurve,     ///< 부드러운 S-곡선(smoothstep): 3t^2 - 2t^3
};

/// 정규화 진행도 t ∈ [0, 1]에 대한 페이드-인 게인을 계산한다.
[[nodiscard]] inline float fadeInGain(FadeCurve curve, float t) noexcept {
    const float u = std::clamp(t, 0.0f, 1.0f);
    constexpr float kHalfPi = 1.5707963267948966f;
    switch (curve) {
        case FadeCurve::Linear:
            return u;
        case FadeCurve::EqualPower:
            return std::sin(u * kHalfPi);
        case FadeCurve::SCurve:
            return u * u * (3.0f - 2.0f * u);
    }
    return u;
}

/// 정규화 진행도 t ∈ [0, 1]에 대한 페이드-아웃 게인을 계산한다.
[[nodiscard]] inline float fadeOutGain(FadeCurve curve, float t) noexcept {
    const float u = std::clamp(t, 0.0f, 1.0f);
    constexpr float kHalfPi = 1.5707963267948966f;
    switch (curve) {
        case FadeCurve::Linear:
            return 1.0f - u;
        case FadeCurve::EqualPower:
            return std::cos(u * kHalfPi);
        case FadeCurve::SCurve: {
            const float r = 1.0f - u;
            return r * r * (3.0f - 2.0f * r);
        }
    }
    return 1.0f - u;
}

/// 버퍼에 제자리(in-place) 페이드-인을 적용한다.
inline void applyFadeIn(std::span<float> samples, FadeCurve curve = FadeCurve::EqualPower) noexcept {
    const std::size_t n = samples.size();
    if (n == 0) return;
    if (n == 1) {
        samples[0] *= fadeInGain(curve, 1.0f);
        return;
    }
    const float inv = 1.0f / static_cast<float>(n - 1);
    for (std::size_t i = 0; i < n; ++i) {
        samples[i] *= fadeInGain(curve, static_cast<float>(i) * inv);
    }
}

/// 버퍼에 제자리(in-place) 페이드-아웃을 적용한다.
inline void applyFadeOut(std::span<float> samples, FadeCurve curve = FadeCurve::EqualPower) noexcept {
    const std::size_t n = samples.size();
    if (n == 0) return;
    if (n == 1) {
        samples[0] *= fadeOutGain(curve, 1.0f);
        return;
    }
    const float inv = 1.0f / static_cast<float>(n - 1);
    for (std::size_t i = 0; i < n; ++i) {
        samples[i] *= fadeOutGain(curve, static_cast<float>(i) * inv);
    }
}

/// from 버퍼에서 to 버퍼로 크로스페이드하여 out에 기록한다.
/// 실제 처리된 샘플 수(min(from.size, to.size, out.size))를 반환한다.
inline std::size_t crossfade(std::span<const float> from,
                             std::span<const float> to,
                             std::span<float> out,
                             FadeCurve curve = FadeCurve::EqualPower) noexcept {
    const std::size_t n = std::min({from.size(), to.size(), out.size()});
    if (n == 0) return 0;
    if (n == 1) {
        out[0] = from[0] * fadeOutGain(curve, 0.5f) + to[0] * fadeInGain(curve, 0.5f);
        return 1;
    }
    const float inv = 1.0f / static_cast<float>(n - 1);
    for (std::size_t i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) * inv;
        out[i] = from[i] * fadeOutGain(curve, t) + to[i] * fadeInGain(curve, t);
    }
    return n;
}

} // namespace sonoryta::dsp
