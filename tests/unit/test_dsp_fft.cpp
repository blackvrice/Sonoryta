// FFT 정확성 — 직접 DFT 와 비교 · 역변환 항등 · 사인파 bin · Parseval
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <vector>

#include <sonoryta/dsp/Fft.hpp>
#include <sonoryta/dsp/Oscillator.hpp>
#include <sonoryta/dsp/Window.hpp>

using namespace sonoryta::dsp;
using cf = std::complex<float>;

namespace {
std::vector<cf> randomComplex(std::size_t n, std::uint32_t seed) {
    WhiteNoise w(seed);
    std::vector<cf> v(n);
    for (auto& x : v) {
        x = {w.next(), w.next()};
    }
    return v;
}
double maxError(const std::vector<cf>& a, const std::vector<cf>& b) {
    double e = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        e = std::max(e, static_cast<double>(std::abs(a[i] - b[i])));
    }
    return e;
}
} // namespace

TEST_CASE("fft: rejects sizes that are not powers of two") {
    CHECK_FALSE(Fft(0).valid());
    CHECK_FALSE(Fft(1).valid());
    CHECK_FALSE(Fft(3).valid());
    CHECK_FALSE(Fft(1000).valid());
    CHECK(Fft(2).valid());
    CHECK(Fft(4096).valid());
    Fft bad(12);
    std::vector<cf> d(12);
    CHECK_FALSE(bad.forward(d));
}

TEST_CASE("fft: matches direct DFT for sizes 2 to 1024") {
    for (std::size_t n = 2; n <= 1024; n *= 2) {
        auto in = randomComplex(n, static_cast<std::uint32_t>(n));
        std::vector<cf> ref(n);
        dft(in, ref);
        Fft fft(n);
        auto data = in;
        REQUIRE(fft.forward(data));
        // 오차는 N 에 따라 커진다 — 상대 오차 1e-5 · N 의 여유
        CHECK(maxError(data, ref) < 1e-4 * static_cast<double>(n));
    }
}

TEST_CASE("fft: forward then inverse is identity") {
    const std::size_t n = 2048;
    auto in = randomComplex(n, 7);
    Fft fft(n);
    auto data = in;
    fft.forward(data);
    fft.inverse(data);
    CHECK(maxError(data, in) < 1e-5);
}

TEST_CASE("fft: real transform round-trips and matches complex transform") {
    const std::size_t n = 512;
    WhiteNoise w(3);
    std::vector<float> x(n);
    w.fill(x);
    Fft fft(n);
    std::vector<cf> spec(n / 2 + 1);
    REQUIRE(fft.forwardReal(x, spec));
    std::vector<cf> full(n);
    for (std::size_t i = 0; i < n; ++i) {
        full[i] = {x[i], 0.f};
    }
    fft.forward(full);
    for (std::size_t k = 0; k <= n / 2; ++k) {
        CHECK(std::abs(spec[k] - full[k]) < 1e-4f);
    }
    std::vector<float> back(n);
    REQUIRE(fft.inverseReal(spec, back));
    for (std::size_t i = 0; i < n; ++i) {
        CHECK(back[i] == doctest::Approx(x[i]).epsilon(1e-4));
    }
}

TEST_CASE("fft: sine at an exact bin has amplitude N/2 there") {
    const std::size_t n = 1024;
    const double rate = 48000.0;
    const std::size_t bin = 37;
    Oscillator osc(Waveform::Sine, rate, bin * rate / n, 1.f);
    std::vector<float> x(n);
    osc.fill(x);
    Fft fft(n);
    auto spec = fft.forward(x);
    REQUIRE(spec.size() == n / 2 + 1);
    CHECK(std::abs(spec[bin]) == doctest::Approx(n / 2.0).epsilon(1e-3));
    for (std::size_t k = 1; k < spec.size(); ++k) {
        if (k != bin) {
            CHECK(std::abs(spec[k]) < 0.05f);
        }
    }
}

TEST_CASE("fft: Parseval energy is preserved") {
    const std::size_t n = 256;
    auto in = randomComplex(n, 11);
    double timeEnergy = 0;
    for (auto v : in) {
        timeEnergy += std::norm(std::complex<double>(v));
    }
    Fft fft(n);
    auto data = in;
    fft.forward(data);
    double freqEnergy = 0;
    for (auto v : data) {
        freqEnergy += std::norm(std::complex<double>(v));
    }
    CHECK(freqEnergy / n == doctest::Approx(timeEnergy).epsilon(1e-4));
}

TEST_CASE("window: Hann is zero at start, one at centre, coherent gain one half") {
    std::vector<float> w(1024);
    fillWindow(w, WindowType::Hann);
    CHECK(w[0] == doctest::Approx(0.0));
    CHECK(w[512] == doctest::Approx(1.0));
    CHECK(coherentGain(w) == doctest::Approx(0.5).epsilon(1e-4));
    fillWindow(w, WindowType::Hann, false);
    CHECK(w.back() == doctest::Approx(0.0).epsilon(1e-6));
    fillWindow(w, WindowType::Rectangular);
    CHECK(coherentGain(w) == doctest::Approx(1.0));
    fillWindow(w, WindowType::BlackmanHarris);
    CHECK(coherentGain(w) == doctest::Approx(0.35875).epsilon(1e-3));
}
