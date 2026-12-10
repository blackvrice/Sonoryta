#include "sonoryta/dsp/Simd.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>

#if defined(_M_X64) || defined(__x86_64__)
#define SONORYTA_SIMD_X64 1
#include <immintrin.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#elif defined(_M_ARM64) || defined(__aarch64__)
#define SONORYTA_SIMD_NEON 1
#include <arm_neon.h>
#endif

#if defined(SONORYTA_SIMD_X64) && (defined(__GNUC__) || defined(__clang__))
#define SONORYTA_TARGET_AVX2 __attribute__((target("avx2")))
#else
#define SONORYTA_TARGET_AVX2
#endif

namespace sonoryta::dsp::simd {
namespace {

// --- 스칼라 -------------------------------------------------------------------
void mixAddScalar(float* dst, const float* src, float gain, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        dst[i] += src[i] * gain;
    }
}
void applyGainScalar(float* dst, float gain, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        dst[i] *= gain;
    }
}
float peakScalar(const float* src, std::size_t n) noexcept {
    float p = 0.f;
    for (std::size_t i = 0; i < n; ++i) {
        const float a = std::fabs(src[i]);
        p = a > p ? a : p;
    }
    return p;
}

#if defined(SONORYTA_SIMD_X64)
// --- SSE2 (x86-64 기본) ---------------------------------------------------------
void mixAddSse2(float* dst, const float* src, float gain, std::size_t n) noexcept {
    const __m128 g = _mm_set1_ps(gain);
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        _mm_storeu_ps(dst + i, _mm_add_ps(_mm_loadu_ps(dst + i), _mm_mul_ps(_mm_loadu_ps(src + i), g)));
    }
    mixAddScalar(dst + i, src + i, gain, n - i);
}
void applyGainSse2(float* dst, float gain, std::size_t n) noexcept {
    const __m128 g = _mm_set1_ps(gain);
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        _mm_storeu_ps(dst + i, _mm_mul_ps(_mm_loadu_ps(dst + i), g));
    }
    applyGainScalar(dst + i, gain, n - i);
}
float peakSse2(const float* src, std::size_t n) noexcept {
    const __m128 absMask = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
    __m128 m = _mm_setzero_ps();
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        // maxps 는 피연산자에 NaN 이 있으면 두 번째를 돌려준다 — 누적값을 두 번째에 두어 NaN 을 건너뛴다
        m = _mm_max_ps(_mm_and_ps(_mm_loadu_ps(src + i), absMask), m);
    }
    alignas(16) float lanes[4];
    _mm_store_ps(lanes, m);
    const float p = std::max(std::max(lanes[0], lanes[1]), std::max(lanes[2], lanes[3]));
    return std::max(p, peakScalar(src + i, n - i));
}

// --- AVX2 (실행 중 감지) ---------------------------------------------------------
SONORYTA_TARGET_AVX2 void mixAddAvx2(float* dst, const float* src, float gain, std::size_t n) noexcept {
    const __m256 g = _mm256_set1_ps(gain);
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        _mm256_storeu_ps(dst + i, _mm256_add_ps(_mm256_loadu_ps(dst + i), _mm256_mul_ps(_mm256_loadu_ps(src + i), g)));
    }
    mixAddScalar(dst + i, src + i, gain, n - i);
}
SONORYTA_TARGET_AVX2 void applyGainAvx2(float* dst, float gain, std::size_t n) noexcept {
    const __m256 g = _mm256_set1_ps(gain);
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        _mm256_storeu_ps(dst + i, _mm256_mul_ps(_mm256_loadu_ps(dst + i), g));
    }
    applyGainScalar(dst + i, gain, n - i);
}

bool cpuHasAvx2() noexcept {
    int r[4] = {};
#if defined(_MSC_VER) && !defined(__clang__)
    __cpuid(r, 0);
    if (r[0] < 7) {
        return false;
    }
    __cpuid(r, 1);
    const bool osxsave = (r[2] & (1 << 27)) != 0;
    const bool avx = (r[2] & (1 << 28)) != 0;
    if (!osxsave || !avx) {
        return false;
    }
    if ((_xgetbv(0) & 0x6) != 0x6) { // XMM · YMM 상태를 OS 가 저장한다
        return false;
    }
    __cpuidex(r, 7, 0);
    return (r[1] & (1 << 5)) != 0;
#else
    unsigned a, b, c, d;
    if (__get_cpuid_max(0, nullptr) < 7) {
        return false;
    }
    __cpuid(1, a, b, c, d);
    if ((c & (1u << 27)) == 0 || (c & (1u << 28)) == 0) {
        return false;
    }
    unsigned lo, hi;
    __asm__("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    if ((lo & 0x6) != 0x6) {
        return false;
    }
    __cpuid_count(7, 0, a, b, c, d);
    (void)r;
    return (b & (1u << 5)) != 0;
#endif
}
#endif

#if defined(SONORYTA_SIMD_NEON)
void mixAddNeon(float* dst, const float* src, float gain, std::size_t n) noexcept {
    const float32x4_t g = vdupq_n_f32(gain);
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        // vmlaq 는 곱 · 덧셈을 따로 반올림한다 (스칼라와 같다). vfmaq 는 쓰지 않는다
        vst1q_f32(dst + i, vaddq_f32(vld1q_f32(dst + i), vmulq_f32(vld1q_f32(src + i), g)));
    }
    mixAddScalar(dst + i, src + i, gain, n - i);
}
void applyGainNeon(float* dst, float gain, std::size_t n) noexcept {
    const float32x4_t g = vdupq_n_f32(gain);
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        vst1q_f32(dst + i, vmulq_f32(vld1q_f32(dst + i), g));
    }
    applyGainScalar(dst + i, gain, n - i);
}
#endif

Level computeDetected() noexcept {
#if defined(SONORYTA_SIMD_X64)
    return cpuHasAvx2() ? Level::Avx2 : Level::Sse2;
#elif defined(SONORYTA_SIMD_NEON)
    return Level::Neon;
#else
    return Level::Scalar;
#endif
}

std::atomic<Level>& active() noexcept {
    static std::atomic<Level> level{computeDetected()};
    return level;
}

bool supports(Level want) noexcept {
    const Level have = detectedLevel();
    switch (want) {
    case Level::Scalar:
        return true;
    case Level::Sse2:
        return have == Level::Sse2 || have == Level::Avx2;
    case Level::Avx2:
        return have == Level::Avx2;
    case Level::Neon:
        return have == Level::Neon;
    }
    return false;
}

} // namespace

Level detectedLevel() noexcept {
    static const Level level = computeDetected();
    return level;
}

Level activeLevel() noexcept {
    return active().load(std::memory_order_relaxed);
}

void forceLevel(Level level) noexcept {
    if (supports(level)) {
        active().store(level, std::memory_order_relaxed);
    }
}

std::string_view levelName(Level level) noexcept {
    switch (level) {
    case Level::Scalar:
        return "scalar";
    case Level::Sse2:
        return "SSE2";
    case Level::Avx2:
        return "AVX2";
    case Level::Neon:
        return "NEON";
    }
    return "?";
}

void mixAdd(float* dst, const float* src, float gain, std::size_t n) noexcept {
    switch (activeLevel()) {
#if defined(SONORYTA_SIMD_X64)
    case Level::Avx2:
        mixAddAvx2(dst, src, gain, n);
        return;
    case Level::Sse2:
        mixAddSse2(dst, src, gain, n);
        return;
#endif
#if defined(SONORYTA_SIMD_NEON)
    case Level::Neon:
        mixAddNeon(dst, src, gain, n);
        return;
#endif
    default:
        mixAddScalar(dst, src, gain, n);
        return;
    }
}

void applyGain(float* dst, float gain, std::size_t n) noexcept {
    switch (activeLevel()) {
#if defined(SONORYTA_SIMD_X64)
    case Level::Avx2:
        applyGainAvx2(dst, gain, n);
        return;
    case Level::Sse2:
        applyGainSse2(dst, gain, n);
        return;
#endif
#if defined(SONORYTA_SIMD_NEON)
    case Level::Neon:
        applyGainNeon(dst, gain, n);
        return;
#endif
    default:
        applyGainScalar(dst, gain, n);
        return;
    }
}

void applyGainRamp(float* dst, float g0, float g1, std::size_t n) noexcept {
    if (n == 0) {
        return;
    }
    if (g0 == g1) {
        applyGain(dst, g0, n);
        return;
    }
    const float step = (g1 - g0) / static_cast<float>(n);
    for (std::size_t i = 0; i < n; ++i) {
        dst[i] *= g0 + step * static_cast<float>(i);
    }
}

float peakAbs(const float* src, std::size_t n) noexcept {
#if defined(SONORYTA_SIMD_X64)
    if (activeLevel() != Level::Scalar) {
        return peakSse2(src, n);
    }
#endif
    return peakScalar(src, n);
}

} // namespace sonoryta::dsp::simd
