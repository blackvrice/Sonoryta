#include "sonoryta/spatial/Spatial.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace sonoryta::spatial {

f32 distanceGain(DistanceModel model, f32 distance, f32 minDistance, f32 maxDistance, f32 rolloff) noexcept {
    if (model == DistanceModel::None || !std::isfinite(distance)) {
        return 1.f;
    }
    const f32 mn = std::max(minDistance, 1e-4f);
    const f32 mx = std::max(maxDistance, mn);
    const f32 d = std::clamp(distance, mn, mx);
    const f32 r = std::max(rolloff, 0.f);
    switch (model) {
    case DistanceModel::Linear:
        if (mx <= mn) {
            return 1.f;
        }
        return std::clamp(1.f - r * (d - mn) / (mx - mn), 0.f, 1.f);
    case DistanceModel::Inverse:
        return mn / (mn + r * (d - mn));
    case DistanceModel::Exponential:
        return std::pow(d / mn, -r);
    case DistanceModel::None:
        break;
    }
    return 1.f;
}

void equalPowerPan(f32 pan, f32& left, f32& right) noexcept {
    const f32 p = std::isfinite(pan) ? std::clamp(pan, -1.f, 1.f) : 0.f;
    const f32 angle = (p + 1.f) * 0.25f * std::numbers::pi_v<f32>;
    left = std::cos(angle) * std::numbers::sqrt2_v<f32>;
    right = std::sin(angle) * std::numbers::sqrt2_v<f32>;
}

void balancePan(f32 pan, f32& left, f32& right) noexcept {
    const f32 p = std::isfinite(pan) ? std::clamp(pan, -1.f, 1.f) : 0.f;
    left = p <= 0.f ? 1.f : 1.f - p;
    right = p >= 0.f ? 1.f : 1.f + p;
}

f32 azimuthPan(const Vec3& listenerPos, const Vec3& right, const Vec3& sourcePos) noexcept {
    const Vec3 rel = sourcePos - listenerPos;
    const f32 d = axiontela::length(rel);
    if (!(d > 1e-6f)) {
        return 0.f;
    }
    return std::clamp(axiontela::dot(rel, right) / d, -1.f, 1.f);
}

f32 dopplerPitch(const Vec3& listenerPos, const Vec3& listenerVel, const Vec3& sourcePos, const Vec3& sourceVel,
                 f32 factor, f32 speedOfSound) noexcept {
    if (!(factor > 0.f) || !(speedOfSound > 0.f)) {
        return 1.f;
    }
    const Vec3 sl = listenerPos - sourcePos; // 음원 → 리스너 (OpenAL 1.1 의 SL)
    const f32 d = axiontela::length(sl);
    if (!(d > 1e-6f)) {
        return 1.f;
    }
    const Vec3 dir = sl * (1.f / d);
    const f32 limit = speedOfSound / factor;
    // 음원 → 리스너 방향 성분 (OpenAL: vls = dot(SL, VL)/|SL|, vss = dot(SL, VS)/|SL|) — 다가오면 vss > 0
    const f32 vls = std::min(axiontela::dot(dir, listenerVel), limit);
    const f32 vss = std::min(axiontela::dot(dir, sourceVel), limit);
    const f32 num = speedOfSound - factor * vls;
    const f32 den = speedOfSound - factor * vss;
    if (!(den > 1e-3f)) {
        return 4.f;
    }
    const f32 p = num / den;
    return std::isfinite(p) ? std::clamp(p, 0.25f, 4.f) : 1.f;
}

Vec3 listenerRight(const Vec3& forward, const Vec3& up) noexcept {
    const Vec3 r = axiontela::cross(forward, up);
    const f32 len = axiontela::length(r);
    if (!(len > 1e-6f)) {
        return {1.f, 0.f, 0.f};
    }
    return r * (1.f / len);
}

} // namespace sonoryta::spatial
