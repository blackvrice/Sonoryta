#pragma once
// 표본율 변환 (Sonoryta::DSP) — 엇갈린 다채널 스트리밍. 보간: 선형 · 3 차 (Catmull-Rom 4 점).
// 저지연 실시간용이다. 고품질 오프라인용 windowed-sinc · polyphase 는 [계획] (ROADMAP v0.3).
//
//   StreamResampler rs(2, 44100, 48000, Interpolation::Cubic);
//   auto r = rs.process(in, inFrames, out, outCapacity); // r.consumed 프레임을 쓰고 r.produced 프레임을 냈다
//
// 실시간 안전: process 는 할당 · 잠금 없음 (이력 3 프레임은 객체 안). 채널 상한 kMaxChannels.

#include <cstddef>
#include <span>
#include <vector>

namespace sonoryta::dsp {

enum class Interpolation : unsigned char { Linear, Cubic };

// 4 점 3 차 (Catmull-Rom) 보간 — xm1, x0, x1, x2 사이 t ∈ [0,1) 는 x0 → x1
[[nodiscard]] inline float cubicInterpolate(float xm1, float x0, float x1, float x2, float t) noexcept {
    const float a = -0.5f * xm1 + 1.5f * x0 - 1.5f * x1 + 0.5f * x2;
    const float b = xm1 - 2.5f * x0 + 2.f * x1 - 0.5f * x2;
    const float c = -0.5f * xm1 + 0.5f * x1;
    return ((a * t + b) * t + c) * t + x0;
}

struct ResampleResult {
    std::size_t consumed = 0; // 다 쓴 입력 프레임 (다음 호출에 넘기지 않는다)
    std::size_t produced = 0; // 낸 출력 프레임
};

class StreamResampler {
public:
    static constexpr std::size_t kMaxChannels = 32;

    StreamResampler() = default;
    StreamResampler(std::size_t channels, double inRate, double outRate,
                    Interpolation interp = Interpolation::Linear) noexcept;

    // 채널 · 율이 맞지 않으면 false (상태는 그대로)
    bool configure(std::size_t channels, double inRate, double outRate, Interpolation interp) noexcept;
    // 비율만 바꾼다 (피치 변화 등 — 이력은 유지). ratio = inRate / outRate (> 0)
    bool setRatio(double ratio) noexcept;
    [[nodiscard]] double ratio() const noexcept { return m_step; }
    void reset() noexcept;

    // in: inFrames × channels, out: outCapacity × channels 자리.
    // 출력이 모자라면 입력을 다 쓰지 않는다 — 남은 입력 (consumed 부터) 을 다음에 다시 준다.
    ResampleResult process(const float* in, std::size_t inFrames, float* out, std::size_t outCapacity) noexcept;

    // 출력 프레임 수 추정 (입력 n 프레임에 대해 대략)
    [[nodiscard]] std::size_t estimateOutput(std::size_t inFrames) const noexcept;

private:
    [[nodiscard]] float frameAt(const float* in, std::ptrdiff_t index, std::size_t ch) const noexcept;

    std::size_t m_channels = 0;
    double m_step = 1.0;  // 입력 프레임 / 출력 프레임
    double m_pos = 0.0;   // 이번 입력 0 번 프레임 기준 위치
    Interpolation m_interp = Interpolation::Linear;
    float m_hist[3][kMaxChannels] = {}; // 입력 -3, -2, -1 프레임
};

// 한 번에 (오프라인 · 할당) — 출력 길이 = round(frames × outRate / inRate)
[[nodiscard]] std::vector<float> resample(std::span<const float> interleaved, std::size_t channels, double inRate,
                                          double outRate, Interpolation interp = Interpolation::Cubic);

} // namespace sonoryta::dsp
