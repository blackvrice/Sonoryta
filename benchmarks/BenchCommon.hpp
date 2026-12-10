#pragma once
// 벤치마크 공통: 시간 측정 · 백분위 · 실행 환경 (CPU 이름 · 빌드 형식).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#elif (defined(__x86_64__) || defined(__i386__))
#include <cpuid.h>
#endif

namespace bench {

using Clock = std::chrono::steady_clock;

inline double percentile(std::vector<double> v, double p) {
    if (v.empty()) {
        return 0.0;
    }
    std::sort(v.begin(), v.end());
    const auto i = static_cast<std::size_t>(p / 100.0 * static_cast<double>(v.size() - 1) + 0.5);
    return v[std::min(i, v.size() - 1)];
}

inline std::string cpuName() {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    int regs[4] = {};
    char brand[49] = {};
    __cpuid(regs, static_cast<int>(0x80000000));
    if (static_cast<unsigned>(regs[0]) >= 0x80000004u) {
        for (int i = 0; i < 3; ++i) {
            __cpuid(regs, static_cast<int>(0x80000002u + static_cast<unsigned>(i)));
            std::copy_n(reinterpret_cast<const char*>(regs), 16, brand + 16 * i);
        }
    }
    std::string s(brand);
#elif (defined(__x86_64__) || defined(__i386__))
    unsigned regs[4] = {};
    char brand[49] = {};
    if (__get_cpuid_max(0x80000000u, nullptr) >= 0x80000004u) {
        for (unsigned i = 0; i < 3; ++i) {
            __get_cpuid(0x80000002u + i, &regs[0], &regs[1], &regs[2], &regs[3]);
            std::copy_n(reinterpret_cast<const char*>(regs), 16, brand + 16 * i);
        }
    }
    std::string s(brand);
#else
    std::string s = "unknown";
#endif
    const auto b = s.find_first_not_of(' ');
    return b == std::string::npos ? std::string("unknown") : s.substr(b);
}

inline const char* buildType() {
#if defined(NDEBUG)
    return "optimized (NDEBUG)";
#else
    return "DEBUG — numbers are not representative";
#endif
}

inline void printEnvironment(const char* title) {
    std::printf("# %s\n\n", title);
    std::printf("- CPU: %s (%u hardware threads)\n", cpuName().c_str(), std::thread::hardware_concurrency());
    std::printf("- build: %s\n", buildType());
#if defined(_MSC_VER)
    std::printf("- compiler: MSVC %d\n", _MSC_FULL_VER);
#elif defined(__clang__)
    std::printf("- compiler: Clang %s\n", __clang_version__);
#elif defined(__GNUC__)
    std::printf("- compiler: GCC %s\n", __VERSION__);
#endif
}

} // namespace bench
