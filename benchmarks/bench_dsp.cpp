// DSP 커널 처리량: SIMD 수준별 mixAdd · applyGain · peakAbs, Biquad, FFT, 리샘플러.
//   sonoryta_bench_dsp
#include <complex>
#include <cstdio>
#include <vector>

#include <sonoryta/dsp.hpp>

#include "BenchCommon.hpp"

using namespace sonoryta::dsp;

namespace {

volatile float g_sink = 0.f;

template <class F>
double nsPerSample(std::size_t samplesPerCall, F&& f) {
    for (int i = 0; i < 50; ++i) {
        f();
    }
    std::vector<double> runs;
    for (int r = 0; r < 7; ++r) {
        const auto t0 = bench::Clock::now();
        int calls = 0;
        while (bench::Clock::now() - t0 < std::chrono::milliseconds(60)) {
            f();
            ++calls;
        }
        const double ns = std::chrono::duration<double, std::nano>(bench::Clock::now() - t0).count();
        runs.push_back(ns / (static_cast<double>(calls) * static_cast<double>(samplesPerCall)));
    }
    return bench::percentile(runs, 50);
}

} // namespace

int main() {
    const ScopedFlushDenormals ftz; // 오디오 콜백과 같은 조건 (엔진은 콜백마다 FTZ/DAZ)
    bench::printEnvironment("Sonoryta DSP kernel benchmark");
    std::printf("- detected SIMD: %.*s\n\n", static_cast<int>(simd::levelName(simd::detectedLevel()).size()),
                simd::levelName(simd::detectedLevel()).data());

    const std::size_t n = 4096;
    std::vector<float> a(n);
    std::vector<float> b(n);
    WhiteNoise w(3);
    w.fill(a);
    w.fill(b);

    std::printf("| kernel | level | ns/sample | Msamples/s |\n|---|---|---:|---:|\n");
    for (simd::Level l : {simd::Level::Scalar, simd::Level::Sse2, simd::Level::Avx2, simd::Level::Neon}) {
        simd::forceLevel(l);
        if (simd::activeLevel() != l) {
            continue;
        }
        const auto name = simd::levelName(l);
        auto row = [&](const char* k, double ns) {
            std::printf("| %s | %.*s | %.3f | %.0f |\n", k, static_cast<int>(name.size()), name.data(), ns, 1e3 / ns);
        };
        row("mixAdd", nsPerSample(n, [&] { simd::mixAdd(a.data(), b.data(), 0.5f, n); }));
        // 이득을 번갈아 (g, 1/g) 곱해 값이 비정규 수로 줄어들지 않게 한다 (측정 왜곡 방지)
        bool flip = false;
        row("applyGain", nsPerSample(n, [&] {
            simd::applyGain(a.data(), flip ? 1.f / 0.999f : 0.999f, n);
            flip = !flip;
        }));
        row("applyGainRamp", nsPerSample(n, [&] {
            if (flip) {
                simd::applyGainRamp(a.data(), 1.f / 0.9f, 1.f, n);
            } else {
                simd::applyGainRamp(a.data(), 0.9f, 1.f, n);
            }
            flip = !flip;
        }));
        row("peakAbs", nsPerSample(n, [&] { g_sink = simd::peakAbs(a.data(), n); }));
        w.fill(a); // 이득을 거듭 곱해 비정규 수로 가지 않게
    }
    simd::forceLevel(simd::detectedLevel());

    std::printf("\n| kernel | ns/sample | Msamples/s |\n|---|---:|---:|\n");
    auto row = [](const char* k, double ns) { std::printf("| %s | %.3f | %.0f |\n", k, ns, 1e3 / ns); };
    Biquad bq(BiquadCoefficients::design(BiquadType::LowPass, 48000.0, 1000.0, 0.707));
    row("Biquad (1 stage, mono)", nsPerSample(n, [&] { bq.process(std::span<float>(a)); }));
    BiquadCascade cascade;
    for (int i = 0; i < 4; ++i) {
        (void)cascade.addStage(BiquadCoefficients::design(BiquadType::Peak, 48000.0, 500.0 * (i + 1), 1.0, 3.0));
    }
    row("BiquadCascade (4 stages)", nsPerSample(n, [&] { cascade.process(std::span<float>(a)); }));

    for (std::size_t size : {256u, 1024u, 4096u}) {
        Fft fft(size);
        std::vector<std::complex<float>> buf(size);
        for (std::size_t i = 0; i < size; ++i) {
            buf[i] = {a[i % n], 0.f};
        }
        const double ns = nsPerSample(size, [&] { (void)fft.forward(buf); (void)fft.inverse(buf); });
        std::printf("| FFT %zu forward+inverse | %.3f | %.0f |\n", size, ns, 1e3 / ns);
    }

    for (Interpolation q : {Interpolation::Linear, Interpolation::Cubic}) {
        StreamResampler rs(1, 44100.0, 48000.0, q);
        std::vector<float> out(n * 2);
        const double ns = nsPerSample(n, [&] { (void)rs.process(a.data(), n, out.data(), out.size()); });
        std::printf("| Resampler 44.1k->48k %s (per input sample) | %.3f | %.0f |\n",
                    q == Interpolation::Linear ? "linear" : "cubic", ns, 1e3 / ns);
    }
    return 0;
}
