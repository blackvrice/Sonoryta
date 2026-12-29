// Sonoryta v0.3.0 단위 테스트: 실시간 안전 Crossfade 및 FadeCurve 검증
#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <sonoryta/dsp/Crossfade.hpp>

TEST_CASE("Sonoryta v0.3.0: EqualPower gain preserves constant power") {
    for (int i = 0; i <= 10; ++i) {
        const float t = static_cast<float>(i) / 10.0f;
        const float gIn = sonoryta::dsp::fadeInGain(sonoryta::dsp::FadeCurve::EqualPower, t);
        const float gOut = sonoryta::dsp::fadeOutGain(sonoryta::dsp::FadeCurve::EqualPower, t);
        CHECK(gIn * gIn + gOut * gOut == doctest::Approx(1.0f).epsilon(1e-5f));
    }
}

TEST_CASE("Sonoryta v0.3.0: crossfade and in-place fades") {
    std::array<float, 5> a{1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    std::array<float, 5> b{0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    std::array<float, 5> out{};

    const auto written = sonoryta::dsp::crossfade(a, b, out, sonoryta::dsp::FadeCurve::Linear);
    REQUIRE(written == 5);
    CHECK(out[0] == doctest::Approx(1.0f));
    CHECK(out[2] == doctest::Approx(0.5f));
    CHECK(out[4] == doctest::Approx(0.0f));

    std::array<float, 5> fade{1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    sonoryta::dsp::applyFadeIn(fade, sonoryta::dsp::FadeCurve::SCurve);
    CHECK(fade[0] == doctest::Approx(0.0f));
    CHECK(fade[2] == doctest::Approx(0.5f));
    CHECK(fade[4] == doctest::Approx(1.0f));

    sonoryta::dsp::applyFadeOut(fade, sonoryta::dsp::FadeCurve::Linear);
    CHECK(fade[4] == doctest::Approx(0.0f));
}
