#pragma once
// 공간 음향 계산 (Sonoryta::Audio) — 엔진이 블록마다 쓰는 순수 함수. 실시간 안전 (할당 없음, noexcept).
//
// 거리 모델 (OpenAL 의 clamped 모델과 같은 식 — d 는 [min, max] 로 자른다):
//   Linear       g = 1 − rolloff · (d − min) / (max − min)      (0 아래는 0)
//   Inverse      g = min / (min + rolloff · (d − min))
//   Exponential  g = (d / min)^(−rolloff)
// 패닝: 등파워 (sin/cos) 에 √2 를 곱해 가운데가 단위 이득 (Sandbox MixerAudioBackend 와 같은 관례 — 끝은 +3 dB).
// 스테레오 음원은 균형 (balance) 법칙: 가운데 (1, 1), 왼쪽 끝 (1, 0).
// 도플러: OpenAL 1.1 식 f' = f · (c − DF·vL) / (c − DF·vS) — vL · vS 는 음원 → 리스너 방향 성분.

#include <sonoryta/engine/AudioEngine.hpp>

namespace sonoryta::spatial {

[[nodiscard]] f32 distanceGain(DistanceModel model, f32 distance, f32 minDistance, f32 maxDistance,
                               f32 rolloff) noexcept;

// pan ∈ [−1, 1] → (left, right)
void equalPowerPan(f32 pan, f32& left, f32& right) noexcept;
void balancePan(f32 pan, f32& left, f32& right) noexcept;

// 리스너 기준 좌우 성분 (−1 왼쪽 ~ 1 오른쪽). 겹치면 0
[[nodiscard]] f32 azimuthPan(const Vec3& listenerPos, const Vec3& listenerRight, const Vec3& sourcePos) noexcept;

// 피치 배율 (0.25 ~ 4 로 자른다). factor 0 이면 1
[[nodiscard]] f32 dopplerPitch(const Vec3& listenerPos, const Vec3& listenerVel, const Vec3& sourcePos,
                               const Vec3& sourceVel, f32 factor, f32 speedOfSound) noexcept;

// 리스너의 오른쪽 단위 벡터 (forward × up). 퇴화하면 +X
[[nodiscard]] Vec3 listenerRight(const Vec3& forward, const Vec3& up) noexcept;

} // namespace sonoryta::spatial
