// Sonoryta::DSP 만 — 표준 라이브러리 위의 신호 처리. Axiontela 헤더를 포함하지 않는다.
#include <cmath>
#include <cstdio>
#include <span>
#include <vector>

#include <sonoryta/dsp.hpp>

int main() {
    using namespace sonoryta::dsp;
    Oscillator osc(Waveform::Sine, 48000.0, 1000.0, 1.f);
    std::vector<float> x(4096);
    osc.fill(x);
    Biquad lp(BiquadCoefficients::design(BiquadType::LowPass, 48000.0, 100.0, 0.707));
    for (float& v : x) {
        v = lp.process(v);
    }
    const float p = peak(std::span<const float>(x).subspan(2048));
    std::printf("1 kHz through 100 Hz low-pass: %.1f dB\n", linearToDb(p));
    return p < 0.02f ? 0 : 1; // 약 -40 dB
}
