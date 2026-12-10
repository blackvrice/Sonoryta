#include "sonoryta/dsp/Denormal.hpp"

#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
#include <xmmintrin.h>
#define SONORYTA_DENORMAL_X86 1
#elif defined(_M_ARM64) || defined(__aarch64__)
#define SONORYTA_DENORMAL_ARM64 1
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif
#endif

namespace sonoryta::dsp {
namespace {

#if defined(SONORYTA_DENORMAL_ARM64)
unsigned long long readFpcr() noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
    return static_cast<unsigned long long>(_ReadStatusReg(ARM64_FPCR));
#else
    unsigned long long v;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(v));
    return v;
#endif
}
void writeFpcr(unsigned long long v) noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
    _WriteStatusReg(ARM64_FPCR, static_cast<__int64>(v));
#else
    __asm__ __volatile__("msr fpcr, %0" : : "r"(v));
#endif
}
#endif

} // namespace

bool ScopedFlushDenormals::supported() noexcept {
#if defined(SONORYTA_DENORMAL_X86) || defined(SONORYTA_DENORMAL_ARM64)
    return true;
#else
    return false;
#endif
}

ScopedFlushDenormals::ScopedFlushDenormals() noexcept {
#if defined(SONORYTA_DENORMAL_X86)
    m_saved = _mm_getcsr();
    _mm_setcsr(static_cast<unsigned int>(m_saved) | 0x8040u); // FTZ (bit 15) | DAZ (bit 6)
#elif defined(SONORYTA_DENORMAL_ARM64)
    m_saved = readFpcr();
    writeFpcr(m_saved | (1ull << 24)); // FZ
#endif
}

ScopedFlushDenormals::~ScopedFlushDenormals() {
#if defined(SONORYTA_DENORMAL_X86)
    _mm_setcsr(static_cast<unsigned int>(m_saved));
#elif defined(SONORYTA_DENORMAL_ARM64)
    writeFpcr(m_saved);
#endif
}

} // namespace sonoryta::dsp
