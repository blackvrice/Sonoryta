#pragma once
// 비정규 (denormal) 부동소수 처리 — 오디오 스레드에서 FTZ (flush-to-zero) · DAZ 를 켠다.
// x86-64: MXCSR 의 FTZ · DAZ 비트. ARM64: FPCR 의 FZ 비트. 그 밖: 아무 일 없음 (supported() == false).
// 스코프를 벗어나면 이전 값을 되돌린다. 실시간 안전 (레지스터 읽기 · 쓰기만).

namespace sonoryta::dsp {

class ScopedFlushDenormals {
public:
    ScopedFlushDenormals() noexcept;
    ~ScopedFlushDenormals();
    ScopedFlushDenormals(const ScopedFlushDenormals&) = delete;
    ScopedFlushDenormals& operator=(const ScopedFlushDenormals&) = delete;

    [[nodiscard]] static bool supported() noexcept;

private:
    unsigned long long m_saved = 0;
};

} // namespace sonoryta::dsp
