// 필터 — 주파수 · 위상 응답, 시간 영역 정상 상태, 임펄스 응답, 수치 안정성
#include <doctest/doctest.h>

#include <cmath>
#include <numbers>
#include <vector>

#include <sonoryta/dsp/Biquad.hpp>
#include <sonoryta/dsp/Level.hpp>
#include <sonoryta/dsp/Oscillator.hpp>

using namespace sonoryta::dsp;

namespace {
constexpr double kRate = 48000.0;
constexpr double kButterworthQ = 0.70710678118654752;

// 정상 상태 진폭 (dB) — 사인파를 통과시켜 뒤쪽 절반의 최댓값
double measuredGainDb(const BiquadCoefficients& c, double freq) {
    Biquad f(c);
    Oscillator osc(Waveform::Sine, kRate, freq, 0.5f);
    const std::size_t n = 48000;
    float peakOut = 0.f;
    for (std::size_t i = 0; i < n; ++i) {
        const float y = f.process(osc.next());
        if (i > n / 2) {
            peakOut = std::max(peakOut, std::fabs(y));
        }
    }
    return 20.0 * std::log10(peakOut / 0.5);
}
} // namespace

TEST_CASE("biquad: low-pass is -3 dB at cutoff and rolls off 12 dB per octave") {
    const auto c = BiquadCoefficients::design(BiquadType::LowPass, kRate, 1000.0, kButterworthQ);
    CHECK(c.stable());
    CHECK(c.magnitudeDb(1000.0, kRate) == doctest::Approx(-3.0103).epsilon(1e-3));
    CHECK(c.magnitudeDb(20.0, kRate) == doctest::Approx(0.0).scale(1.0).epsilon(0.01));
    const double oct2 = c.magnitudeDb(4000.0, kRate);
    const double oct3 = c.magnitudeDb(8000.0, kRate);
    CHECK(oct2 < -23.0);
    CHECK(oct3 - oct2 == doctest::Approx(-12.0).epsilon(0.15)); // 쌍선형 변환이라 높을수록 더 가파르다
    CHECK(measuredGainDb(c, 1000.0) == doctest::Approx(-3.01).epsilon(0.03));
    CHECK(measuredGainDb(c, 4000.0) == doctest::Approx(oct2).epsilon(0.02));
}

TEST_CASE("biquad: high-pass mirrors low-pass") {
    const auto c = BiquadCoefficients::design(BiquadType::HighPass, kRate, 1000.0, kButterworthQ);
    CHECK(c.magnitudeDb(1000.0, kRate) == doctest::Approx(-3.0103).epsilon(1e-3));
    CHECK(c.magnitudeDb(20000.0, kRate) > -0.1);
    CHECK(c.magnitudeDb(100.0, kRate) < -35.0);
}

TEST_CASE("biquad: peak, shelf, notch and band-pass gains") {
    const auto peak = BiquadCoefficients::design(BiquadType::Peak, kRate, 2000.0, 1.0, 6.0);
    CHECK(peak.magnitudeDb(2000.0, kRate) == doctest::Approx(6.0).epsilon(1e-4));
    CHECK(std::fabs(peak.magnitudeDb(30.0, kRate)) < 0.05);
    const auto cut = BiquadCoefficients::design(BiquadType::Peak, kRate, 2000.0, 1.0, -9.0);
    CHECK(cut.magnitudeDb(2000.0, kRate) == doctest::Approx(-9.0).epsilon(1e-4));

    const auto low = BiquadCoefficients::design(BiquadType::LowShelf, kRate, 300.0, kButterworthQ, 6.0);
    CHECK(low.magnitudeDb(10.0, kRate) == doctest::Approx(6.0).epsilon(0.01));
    CHECK(std::fabs(low.magnitudeDb(15000.0, kRate)) < 0.05);
    const auto high = BiquadCoefficients::design(BiquadType::HighShelf, kRate, 5000.0, kButterworthQ, -6.0);
    CHECK(high.magnitudeDb(23000.0, kRate) == doctest::Approx(-6.0).epsilon(0.01));
    CHECK(std::fabs(high.magnitudeDb(50.0, kRate)) < 0.05);

    const auto notch = BiquadCoefficients::design(BiquadType::Notch, kRate, 1000.0, 10.0);
    CHECK(notch.magnitudeDb(1000.0, kRate) < -100.0);
    CHECK(std::fabs(notch.magnitudeDb(3000.0, kRate)) < 0.1);

    const auto bp = BiquadCoefficients::design(BiquadType::BandPass, kRate, 1000.0, 2.0);
    CHECK(bp.magnitudeDb(1000.0, kRate) == doctest::Approx(0.0).scale(1.0).epsilon(1e-6));
    CHECK(bp.magnitudeDb(100.0, kRate) < -20.0);
}

TEST_CASE("biquad: all-pass has unit magnitude and -180 degrees at centre") {
    const auto ap = BiquadCoefficients::design(BiquadType::AllPass, kRate, 1000.0, kButterworthQ);
    for (double f = 20.0; f < 23000.0; f *= 1.5) {
        CHECK(std::fabs(ap.magnitudeDb(f, kRate)) < 1e-9);
    }
    CHECK(std::fabs(ap.phase(1000.0, kRate)) == doctest::Approx(std::numbers::pi).epsilon(1e-6));
    // 낮은 주파수는 위상 0 근처, 높은 주파수는 −2π 근처 (arg 는 [−π, π])
    CHECK(std::fabs(ap.phase(10.0, kRate)) < 0.05);
}

TEST_CASE("biquad: low-pass phase is -90 degrees at cutoff") {
    const auto c = BiquadCoefficients::design(BiquadType::LowPass, kRate, 1000.0, kButterworthQ);
    CHECK(c.phase(1000.0, kRate) == doctest::Approx(-std::numbers::pi / 2).epsilon(1e-6));
}

TEST_CASE("biquad: impulse response sums to DC gain and decays") {
    const auto c = BiquadCoefficients::design(BiquadType::LowPass, kRate, 500.0, kButterworthQ);
    Biquad f(c);
    double sum = 0;
    float last = 1.f;
    for (int i = 0; i < 20000; ++i) {
        const float y = f.process(i == 0 ? 1.f : 0.f);
        sum += y;
        last = y;
    }
    CHECK(sum == doctest::Approx(1.0).epsilon(1e-4));
    CHECK(std::fabs(last) < 1e-9f);
}

TEST_CASE("biquad: every design is stable across the frequency range") {
    const BiquadType types[] = {BiquadType::LowPass, BiquadType::HighPass, BiquadType::BandPass, BiquadType::Notch,
                                BiquadType::AllPass, BiquadType::Peak,     BiquadType::LowShelf, BiquadType::HighShelf};
    for (double rate : {8000.0, 44100.0, 48000.0, 192000.0}) {
        for (auto t : types) {
            for (double f = 5.0; f < rate / 2; f *= 1.7) {
                for (double q : {0.1, 0.7071, 5.0, 40.0}) {
                    CHECK(BiquadCoefficients::design(t, rate, f, q, 12.0).stable());
                }
            }
        }
    }
}

TEST_CASE("biquad: very low cutoff at high rate stays finite with loud noise") {
    Biquad f(BiquadCoefficients::design(BiquadType::LowPass, 192000.0, 20.0, 10.0));
    WhiteNoise noise(5);
    float maxAbs = 0.f;
    for (int i = 0; i < 192000 * 5; ++i) {
        const float y = f.process(noise.next());
        REQUIRE(std::isfinite(y));
        maxAbs = std::max(maxAbs, std::fabs(y));
    }
    CHECK(maxAbs < 20.f); // Q=10 공진 이득 (+20 dB) 안
}

TEST_CASE("biquad: invalid parameters give a pass-through filter") {
    const auto c = BiquadCoefficients::design(BiquadType::LowPass, 0.0, 1000.0, 0.7);
    CHECK(c.b0 == 1.0);
    CHECK(c.a1 == 0.0);
    const auto d = BiquadCoefficients::design(BiquadType::LowPass, 48000.0, 1000.0, -1.0);
    CHECK(d.b0 == 1.0);
}

TEST_CASE("biquad cascade: two Butterworth sections make a 4th-order slope") {
    BiquadCascade cascade;
    // 4 차 Butterworth: Q = 0.5412, 1.3066
    cascade.addStage(BiquadCoefficients::design(BiquadType::LowPass, kRate, 1000.0, 0.54119610));
    cascade.addStage(BiquadCoefficients::design(BiquadType::LowPass, kRate, 1000.0, 1.30656296));
    CHECK(cascade.magnitudeDb(1000.0, kRate) == doctest::Approx(-3.0103).epsilon(1e-3));
    CHECK(cascade.magnitudeDb(4000.0, kRate) < -46.0);
    for (std::size_t i = 0; i < BiquadCascade::kMaxStages; ++i) {
        cascade.addStage({});
    }
    CHECK(cascade.stages() == BiquadCascade::kMaxStages);
}
