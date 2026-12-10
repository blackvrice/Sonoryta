// 발진기 · 잡음 · 리샘플러 · 다이내믹스 · 레벨 · SIMD · denormal
#include <doctest/doctest.h>

#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include <sonoryta/dsp.hpp>

using namespace sonoryta::dsp;

namespace {

// 정수 사인 주파수 측정 — 양의 영점 교차 사이 평균 (보간)
double estimateFrequency(const std::vector<float>& x, std::size_t channels, double rate) {
    std::vector<double> crossings;
    for (std::size_t i = 1; i < x.size() / channels; ++i) {
        const float a = x[(i - 1) * channels];
        const float b = x[i * channels];
        if (a < 0.f && b >= 0.f) {
            crossings.push_back(static_cast<double>(i - 1) + a / (a - b));
        }
    }
    if (crossings.size() < 2) {
        return 0.0;
    }
    return rate * static_cast<double>(crossings.size() - 1) / (crossings.back() - crossings.front());
}

double bandPowerDb(const std::vector<float>& x, double rate, double lo, double hi) {
    const std::size_t n = 8192;
    Fft fft(n);
    std::vector<float> w(n);
    fillWindow(w, WindowType::Hann);
    double total = 0;
    int frames = 0;
    for (std::size_t at = 0; at + n <= x.size(); at += n / 2) {
        std::vector<float> seg(n);
        applyWindow(std::span(x).subspan(at, n), w, seg);
        auto s = fft.forward(seg);
        for (std::size_t k = 1; k < s.size(); ++k) {
            const double f = static_cast<double>(k) * rate / n;
            if (f >= lo && f < hi) {
                total += std::norm(std::complex<double>(s[k]));
            }
        }
        ++frames;
    }
    return 10.0 * std::log10(total / frames);
}

} // namespace

TEST_CASE("oscillator: sine has requested frequency and amplitude") {
    Oscillator osc(Waveform::Sine, 48000.0, 997.0, 0.8f);
    std::vector<float> x(48000);
    osc.fill(x);
    CHECK(estimateFrequency(x, 1, 48000.0) == doctest::Approx(997.0).epsilon(1e-4));
    CHECK(peak(x) == doctest::Approx(0.8).epsilon(1e-4));
    CHECK(rms(x) == doctest::Approx(0.8 / std::numbers::sqrt2).epsilon(1e-3));
}

TEST_CASE("oscillator: square, triangle and saw are bounded with zero mean") {
    for (auto w : {Waveform::Square, Waveform::Triangle, Waveform::Sawtooth}) {
        Oscillator osc(w, 48000.0, 440.0);
        std::vector<float> x(48000);
        osc.fill(x);
        double mean = 0;
        for (float v : x) {
            mean += v;
        }
        mean /= static_cast<double>(x.size());
        CHECK(std::fabs(mean) < 0.01);
        CHECK(peak(x) <= 1.1f); // PolyBLEP 은 불연속 근처에서 약간 넘을 수 있다
        CHECK(estimateFrequency(x, 1, 48000.0) == doctest::Approx(440.0).epsilon(2e-3));
    }
}

TEST_CASE("noise: white is deterministic, bounded and near zero mean") {
    WhiteNoise a(42);
    WhiteNoise b(42);
    double mean = 0;
    for (int i = 0; i < 100000; ++i) {
        const float va = a.next();
        CHECK(va == b.next());
        REQUIRE(va >= -1.f);
        REQUIRE(va < 1.f);
        mean += va;
    }
    CHECK(std::fabs(mean / 100000.0) < 0.01);
}

TEST_CASE("noise: pink has roughly equal power per octave, white rises 3 dB per octave") {
    const double rate = 48000.0;
    std::vector<float> pinkSig(static_cast<std::size_t>(rate * 8));
    PinkNoise pink(9);
    pink.fill(pinkSig);
    const double p1 = bandPowerDb(pinkSig, rate, 500, 1000);
    const double p2 = bandPowerDb(pinkSig, rate, 4000, 8000);
    MESSAGE("pink: octave 500-1k " << p1 << " dB, 4k-8k " << p2 << " dB");
    CHECK(std::fabs(p1 - p2) < 1.5);
    std::vector<float> whiteSig(static_cast<std::size_t>(rate * 8));
    WhiteNoise white(9);
    white.fill(whiteSig);
    const double w1 = bandPowerDb(whiteSig, rate, 500, 1000);
    const double w2 = bandPowerDb(whiteSig, rate, 4000, 8000);
    CHECK(w2 - w1 == doctest::Approx(9.03).epsilon(0.1)); // 3 옥타브 × 3.01 dB
}

TEST_CASE("resampler: ratio one is an exact copy for both interpolators") {
    for (auto interp : {Interpolation::Linear, Interpolation::Cubic}) {
        StreamResampler rs(2, 48000, 48000, interp);
        std::vector<float> in(2000);
        WhiteNoise w(1);
        w.fill(in);
        std::vector<float> out(2000, 9.f);
        const auto r = rs.process(in.data(), 1000, out.data(), 1000);
        const std::size_t lag = interp == Interpolation::Cubic ? 2 : 1;
        CHECK(r.produced == 1000 - lag);
        for (std::size_t i = 0; i < r.produced * 2; ++i) {
            REQUIRE(out[i] == in[i]);
        }
    }
}

TEST_CASE("resampler: streaming in random chunks equals one-shot processing") {
    const std::size_t ch = 2;
    std::vector<float> in(ch * 30000);
    WhiteNoise w(3);
    w.fill(in);
    for (auto interp : {Interpolation::Linear, Interpolation::Cubic}) {
        StreamResampler whole(ch, 44100, 48000, interp);
        std::vector<float> ref(ch * 40000);
        const auto r = whole.process(in.data(), 30000, ref.data(), 40000);
        REQUIRE(r.consumed == 30000);

        StreamResampler chunked(ch, 44100, 48000, interp);
        std::vector<float> out(ch * 40000);
        std::size_t at = 0;
        std::size_t produced = 0;
        WhiteNoise sizes(77);
        while (at < 30000) {
            const std::size_t want = 1 + static_cast<std::size_t>((sizes.next() + 1.f) * 300.f);
            const std::size_t inN = std::min(want, 30000 - at);
            const std::size_t outCap = 1 + static_cast<std::size_t>((sizes.next() + 1.f) * 200.f);
            const auto rr = chunked.process(in.data() + at * ch, inN, out.data() + produced * ch,
                                            std::min(outCap, 40000 - produced));
            at += rr.consumed;
            produced += rr.produced;
        }
        // 마지막 조각에서 남은 출력 (출력 자리가 모자라 멈춘 것) 을 마저 뺀다
        const auto tail = chunked.process(in.data() + at * ch, 0, out.data() + produced * ch, 40000 - produced);
        produced += tail.produced;
        // 위치 누적의 반올림 순서만 다르다 — 길이는 ±1, 값은 1e-4 안
        CHECK(produced + 1 >= r.produced);
        CHECK(produced <= r.produced + 1);
        float maxDiff = 0.f;
        for (std::size_t i = 0; i < std::min(produced, r.produced) * ch; ++i) {
            maxDiff = std::max(maxDiff, std::fabs(out[i] - ref[i]));
        }
        CHECK(maxDiff < 1e-4f);
    }
}

TEST_CASE("resampler: 44.1k to 48k keeps frequency, amplitude and length") {
    Oscillator osc(Waveform::Sine, 44100.0, 1000.0, 0.5f);
    std::vector<float> in(44100);
    osc.fill(in);
    for (auto interp : {Interpolation::Linear, Interpolation::Cubic}) {
        auto out = resample(in, 1, 44100.0, 48000.0, interp);
        CHECK(out.size() == 48000);
        CHECK(estimateFrequency(out, 1, 48000.0) == doctest::Approx(1000.0).epsilon(1e-4));
        CHECK(peak(std::span(out).subspan(100, 47000)) == doctest::Approx(0.5).epsilon(0.01));
    }
}

TEST_CASE("resampler: aliasing of 48k to 16k is measured (no anti-alias filter in linear/cubic)") {
    // 12 kHz 사인 → 16 kHz 출력의 나이퀴스트 (8 kHz) 위 → 4 kHz 로 접힌다. 저지연 보간기는 걸러 내지 않는다.
    Oscillator osc(Waveform::Sine, 48000.0, 12000.0, 1.f);
    std::vector<float> in(48000 * 2);
    osc.fill(in);
    for (auto interp : {Interpolation::Linear, Interpolation::Cubic}) {
        auto out = resample(in, 1, 48000.0, 16000.0, interp);
        const double aliasDb = 20.0 * std::log10(std::max(1e-9f, rms(out)) / (1.0 / std::numbers::sqrt2));
        MESSAGE("12 kHz -> 16 kHz alias level (" << std::string(interp == Interpolation::Cubic ? "cubic" : "linear")
                                                 << "): " << aliasDb << " dBFS");
        CHECK(aliasDb > -60.0); // 걸러 내지 않음을 문서와 일치시키는 검사 (windowed-sinc 는 v0.3)
    }
}

TEST_CASE("resampler: rejects bad configuration") {
    StreamResampler rs;
    CHECK_FALSE(rs.configure(0, 48000, 48000, Interpolation::Linear));
    CHECK_FALSE(rs.configure(2, 0, 48000, Interpolation::Linear));
    CHECK_FALSE(rs.configure(StreamResampler::kMaxChannels + 1, 1, 1, Interpolation::Linear));
    CHECK_FALSE(rs.setRatio(-1.0));
    CHECK_FALSE(rs.setRatio(std::numeric_limits<double>::quiet_NaN()));
}

TEST_CASE("limiter: output never exceeds the ceiling") {
    PeakLimiter lim;
    lim.setup(48000.0, -1.f, 50.0);
    WhiteNoise noise(2, 4.f);
    std::vector<float> x(2 * 48000);
    noise.fill(x);
    x[100] = std::numeric_limits<float>::quiet_NaN();
    x[101] = std::numeric_limits<float>::infinity();
    lim.processInterleaved(x.data(), 48000, 2);
    CHECK(peak(x) <= lim.ceiling() + 1e-6f);
    CHECK(x[100] == 0.f);
    CHECK(x[101] == 0.f);
}

TEST_CASE("compressor: static curve and steady-state level") {
    Compressor comp;
    CompressorParams p;
    p.thresholdDb = -18.f;
    p.ratio = 4.f;
    p.kneeDb = 0.f;
    p.attackMs = 5.f;
    p.releaseMs = 50.f;
    comp.setup(48000.0, p);
    CHECK(comp.gainReductionDb(-10.f) == doctest::Approx(-6.0f));
    CHECK(comp.gainReductionDb(-30.f) == doctest::Approx(0.0f));
    // −6 dBFS 사인: 12 dB 넘음 → 9 dB 줄임 → −15 dBFS
    Oscillator osc(Waveform::Sine, 48000.0, 200.0, dbToLinear(-6.f));
    std::vector<float> x(48000);
    osc.fill(x);
    comp.processInterleaved(x.data(), x.size(), 1);
    const float outDb = linearToDb(peak(std::span(x).subspan(40000)));
    CHECK(outDb == doctest::Approx(-15.0f).epsilon(0.03));
}

TEST_CASE("noise gate: closes on quiet input and opens on loud input") {
    NoiseGate gate;
    gate.setup(48000.0, -40.f, -80.f, 1.0, 20.0);
    std::vector<float> quiet(4800, dbToLinear(-60.f));
    gate.processInterleaved(quiet.data(), quiet.size(), 1);
    CHECK(linearToDb(peak(std::span(quiet).subspan(4000))) < -130.f);
    Oscillator osc(Waveform::Sine, 48000.0, 300.0, 0.5f);
    std::vector<float> loud(9600);
    osc.fill(loud);
    gate.processInterleaved(loud.data(), loud.size(), 1);
    CHECK(peak(std::span(loud).subspan(4800)) == doctest::Approx(0.5).epsilon(0.02));
}

TEST_CASE("smoothed value: ramps linearly to the target") {
    SmoothedValue v;
    v.reset(0.f);
    v.setTarget(1.f, 4);
    CHECK(v.next() == doctest::Approx(0.25f));
    CHECK(v.next() == doctest::Approx(0.5f));
    v.skip(10);
    CHECK(v.current() == 1.f);
    CHECK_FALSE(v.ramping());
}

TEST_CASE("level: dB conversion and sanitizing") {
    CHECK(linearToDb(1.f) == doctest::Approx(0.f));
    CHECK(linearToDb(0.5f) == doctest::Approx(-6.0206f));
    CHECK(linearToDb(0.f) == kSilenceDb);
    CHECK(dbToLinear(-20.f) == doctest::Approx(0.1f));
    std::vector<float> x = {0.5f, std::numeric_limits<float>::quiet_NaN(), -std::numeric_limits<float>::infinity(), 2.f};
    CHECK(countClipped(x) == 2); // −Inf · 2.0 (NaN 은 비교가 거짓)
    CHECK(sanitize(x) == 2);
    CHECK(x[1] == 0.f);
    CHECK(normalizePeak(x, 1.f) == doctest::Approx(0.5f));
    CHECK(peak(x) == doctest::Approx(1.f));
}

TEST_CASE("simd: every supported level matches the scalar result") {
    const simd::Level levels[] = {simd::Level::Scalar, simd::Level::Sse2, simd::Level::Avx2, simd::Level::Neon};
    std::vector<float> src(1003);
    WhiteNoise w(8);
    w.fill(src);
    std::vector<float> ref(src.size(), 0.25f);
    simd::forceLevel(simd::Level::Scalar);
    simd::mixAdd(ref.data(), src.data(), 0.7f, ref.size());
    simd::applyGain(ref.data(), 1.3f, ref.size());
    const float refPeak = simd::peakAbs(ref.data(), ref.size());
    MESSAGE("detected SIMD level: " << simd::levelName(simd::detectedLevel()));
    for (auto l : levels) {
        simd::forceLevel(l);
        if (simd::activeLevel() != l) {
            continue; // 이 CPU 가 지원하지 않는다
        }
        std::vector<float> d(src.size(), 0.25f);
        simd::mixAdd(d.data(), src.data(), 0.7f, d.size());
        simd::applyGain(d.data(), 1.3f, d.size());
        CHECK(d == ref);
        CHECK(simd::peakAbs(d.data(), d.size()) == refPeak);
    }
    simd::forceLevel(simd::detectedLevel());
    std::vector<float> withNan = {0.1f, std::numeric_limits<float>::quiet_NaN(), 0.3f, -0.2f, 0.f};
    CHECK(simd::peakAbs(withNan.data(), withNan.size()) == doctest::Approx(0.3f));
}

TEST_CASE("denormal: flush-to-zero scope turns subnormal results into zero") {
    volatile float tiny = 1e-30f;
    volatile float scale = 1e-10f;
    const float before = tiny * scale;
    CHECK(before != 0.f); // 비정규 수
    {
        ScopedFlushDenormals ftz;
        if (ScopedFlushDenormals::supported()) {
            const float flushed = tiny * scale;
            CHECK(flushed == 0.f);
        }
    }
    const float after = tiny * scale;
    CHECK(after != 0.f); // 되돌렸다
}
