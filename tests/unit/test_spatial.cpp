// 공간 음향 순수 함수 — 거리 모델 · 패닝 법칙 · 방위 · 도플러 · 리스너 축.
#include <doctest/doctest.h>

#include <cmath>
#include <numbers>

#include <sonoryta/spatial/Spatial.hpp>

using namespace sonoryta;
using doctest::Approx;

TEST_CASE("spatial: distance models follow the clamped OpenAL formulas") {
    using spatial::distanceGain;
    // Inverse: min / (min + rolloff (d - min))
    CHECK(distanceGain(DistanceModel::Inverse, 1.f, 1.f, 100.f, 1.f) == Approx(1.f));
    CHECK(distanceGain(DistanceModel::Inverse, 2.f, 1.f, 100.f, 1.f) == Approx(0.5f));
    CHECK(distanceGain(DistanceModel::Inverse, 4.f, 1.f, 100.f, 2.f) == Approx(1.f / 7.f));
    // min 안쪽은 1 (자르기)
    CHECK(distanceGain(DistanceModel::Inverse, 0.1f, 1.f, 100.f, 1.f) == Approx(1.f));
    // max 바깥은 max 에서의 값
    CHECK(distanceGain(DistanceModel::Inverse, 1000.f, 1.f, 100.f, 1.f) == Approx(1.f / 100.f));

    // Linear: 1 - rolloff (d - min) / (max - min)
    CHECK(distanceGain(DistanceModel::Linear, 50.5f, 1.f, 100.f, 1.f) == Approx(0.5f));
    CHECK(distanceGain(DistanceModel::Linear, 100.f, 1.f, 100.f, 1.f) == Approx(0.f));
    CHECK(distanceGain(DistanceModel::Linear, 100.f, 1.f, 100.f, 2.f) == Approx(0.f)); // 0 아래로 가지 않는다

    // Exponential: (d / min)^-rolloff
    CHECK(distanceGain(DistanceModel::Exponential, 2.f, 1.f, 100.f, 1.f) == Approx(0.5f));
    CHECK(distanceGain(DistanceModel::Exponential, 4.f, 2.f, 100.f, 2.f) == Approx(0.25f));

    // 단조 감소
    f32 prev = 2.f;
    for (f32 d = 1.f; d <= 100.f; d += 0.5f) {
        const f32 g = distanceGain(DistanceModel::Inverse, d, 1.f, 100.f, 1.f);
        REQUIRE(g <= prev);
        REQUIRE(std::isfinite(g));
        prev = g;
    }
}

TEST_CASE("spatial: equal-power pan is unity at centre and constant power") {
    f32 l = 0.f;
    f32 r = 0.f;
    spatial::equalPowerPan(0.f, l, r);
    CHECK(l == Approx(1.f));
    CHECK(r == Approx(1.f));
    spatial::equalPowerPan(-1.f, l, r);
    CHECK(l == Approx(std::numbers::sqrt2_v<f32>));
    CHECK(r == Approx(0.f).epsilon(1e-6));
    spatial::equalPowerPan(1.f, l, r);
    CHECK(l == Approx(0.f).epsilon(1e-6));
    CHECK(r == Approx(std::numbers::sqrt2_v<f32>));
    for (f32 p = -1.f; p <= 1.f; p += 0.125f) {
        spatial::equalPowerPan(p, l, r);
        REQUIRE(l * l + r * r == Approx(2.f));
    }
    // 범위 밖은 자른다
    spatial::equalPowerPan(5.f, l, r);
    CHECK(r == Approx(std::numbers::sqrt2_v<f32>));
}

TEST_CASE("spatial: balance pan keeps the centre at unity and attenuates one side") {
    f32 l = 0.f;
    f32 r = 0.f;
    spatial::balancePan(0.f, l, r);
    CHECK(l == Approx(1.f));
    CHECK(r == Approx(1.f));
    spatial::balancePan(-1.f, l, r);
    CHECK(l == Approx(1.f));
    CHECK(r == Approx(0.f).epsilon(1e-6));
    spatial::balancePan(1.f, l, r);
    CHECK(l == Approx(0.f).epsilon(1e-6));
    CHECK(r == Approx(1.f));
    spatial::balancePan(0.5f, l, r);
    CHECK(l < 1.f);
    CHECK(r == Approx(1.f));
}

TEST_CASE("spatial: azimuth pan uses the listener's right axis") {
    const Vec3 origin{0.f, 0.f, 0.f};
    const Vec3 right{1.f, 0.f, 0.f};
    CHECK(spatial::azimuthPan(origin, right, Vec3{5.f, 0.f, 0.f}) == Approx(1.f));
    CHECK(spatial::azimuthPan(origin, right, Vec3{-5.f, 0.f, 0.f}) == Approx(-1.f));
    CHECK(spatial::azimuthPan(origin, right, Vec3{0.f, 0.f, -5.f}) == Approx(0.f));
    CHECK(spatial::azimuthPan(origin, right, Vec3{1.f, 0.f, -1.f}) == Approx(std::sqrt(0.5f)));
    CHECK(spatial::azimuthPan(origin, right, origin) == 0.f); // 겹침
}

TEST_CASE("spatial: listener right axis is forward x up") {
    const Vec3 r = spatial::listenerRight(Vec3{0.f, 0.f, -1.f}, Vec3{0.f, 1.f, 0.f});
    CHECK(r.x == Approx(1.f));
    CHECK(r.y == Approx(0.f));
    CHECK(r.z == Approx(0.f));
    // 뒤로 돌면 오른쪽은 −X
    const Vec3 back = spatial::listenerRight(Vec3{0.f, 0.f, 1.f}, Vec3{0.f, 1.f, 0.f});
    CHECK(back.x == Approx(-1.f));
    // 퇴화 (forward ∥ up) → +X
    const Vec3 deg = spatial::listenerRight(Vec3{0.f, 1.f, 0.f}, Vec3{0.f, 1.f, 0.f});
    CHECK(deg.x == Approx(1.f));
}

TEST_CASE("spatial: doppler raises pitch when approaching and lowers it when receding") {
    const Vec3 listener{0.f, 0.f, 0.f};
    const Vec3 still{0.f, 0.f, 0.f};
    const Vec3 source{10.f, 0.f, 0.f};
    const f32 c = 343.3f;
    const f32 approach = spatial::dopplerPitch(listener, still, source, Vec3{-34.33f, 0.f, 0.f}, 1.f, c);
    const f32 recede = spatial::dopplerPitch(listener, still, source, Vec3{34.33f, 0.f, 0.f}, 1.f, c);
    CHECK(approach > 1.f);
    CHECK(recede < 1.f);
    // OpenAL 1.1: c / (c - vs) — vs 는 음원 → 리스너 방향 속도 10 % c
    CHECK(approach == Approx(1.f / 0.9f).epsilon(1e-4));
    CHECK(recede == Approx(1.f / 1.1f).epsilon(1e-4));
    // 옆으로 지나가는 움직임 (방향에 수직) 은 변화 없음
    CHECK(spatial::dopplerPitch(listener, still, source, Vec3{0.f, 0.f, 50.f}, 1.f, c) == Approx(1.f));
    // factor 0 = 끔
    CHECK(spatial::dopplerPitch(listener, still, source, Vec3{-100.f, 0.f, 0.f}, 0.f, c) == 1.f);
    // 소리보다 빠른 접근은 잘린다
    const f32 sonic = spatial::dopplerPitch(listener, still, source, Vec3{-1000.f, 0.f, 0.f}, 1.f, c);
    CHECK(std::isfinite(sonic));
    CHECK(sonic <= 4.f);
    CHECK(sonic >= 0.25f);
}
