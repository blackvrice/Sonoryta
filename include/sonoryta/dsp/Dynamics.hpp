#pragma once
// 다이내믹스 처리 (Sonoryta::DSP): 엔벨로프 추종 · 피크 리미터 · 컴프레서 · 노이즈 게이트 · 값 평활.
// 모두 엇갈린 다채널 버퍼를 채널 연동 (linked — 가장 큰 채널 레벨로 같은 이득) 으로 처리한다.
// 실시간 안전: process* 는 할당 · 잠금 없음. 파라미터 설정 (exp · pow) 은 블록 밖에서.

#include <cstddef>

namespace sonoryta::dsp {

// 1 차 attack/release 엔벨로프 (시상수: 63% 도달 시간)
class EnvelopeFollower {
public:
    void setup(double sampleRate, double attackMs, double releaseMs) noexcept;
    void reset(float value = 0.f) noexcept { m_env = value; }
    [[nodiscard]] float process(float level) noexcept {
        const float c = level > m_env ? m_attack : m_release;
        m_env = level + c * (m_env - level);
        return m_env;
    }
    [[nodiscard]] float value() const noexcept { return m_env; }

private:
    float m_attack = 0.f;
    float m_release = 0.f;
    float m_env = 0.f;
};

[[nodiscard]] float timeConstantCoefficient(double sampleRate, double ms) noexcept;

// 즉시 attack 피크 리미터 (lookahead 없음): 출력 |y| ≤ ceiling 을 보장한다 (NaN 입력은 0 으로).
// release 동안 이득이 천천히 1 로 돌아온다.
class PeakLimiter {
public:
    void setup(double sampleRate, float ceilingDb = -0.3f, double releaseMs = 80.0) noexcept;
    void reset() noexcept { m_gain = 1.f; }
    void processInterleaved(float* data, std::size_t frames, std::size_t channels) noexcept;
    [[nodiscard]] float currentGain() const noexcept { return m_gain; }
    [[nodiscard]] float ceiling() const noexcept { return m_ceiling; }

private:
    float m_ceiling = 1.f;
    float m_release = 0.f;
    float m_gain = 1.f;
};

// 피드포워드 컴프레서 (soft knee, 로그 영역 이득 계산)
struct CompressorParams {
    float thresholdDb = -18.f;
    float ratio = 4.f;      // ≥ 1
    float kneeDb = 6.f;     // ≥ 0
    float attackMs = 10.f;
    float releaseMs = 100.f;
    float makeupDb = 0.f;
};

class Compressor {
public:
    void setup(double sampleRate, const CompressorParams& p) noexcept;
    void reset() noexcept {
        m_env.reset(0.f);
        m_peak = 0.f;
    }
    // 입력 레벨 (dB) → 줄일 이득 (dB, ≤ 0)
    [[nodiscard]] float gainReductionDb(float inputDb) const noexcept;
    void processInterleaved(float* data, std::size_t frames, std::size_t channels) noexcept;
    [[nodiscard]] float lastGainReductionDb() const noexcept { return m_lastGrDb; }

private:
    CompressorParams m_p;
    float m_peak = 0.f;        // 피크 감지 (즉시 attack, release 로 감소) — 주기 신호의 골에서 감소량이 풀리지 않게
    float m_peakRelease = 0.f; // 표본당 감쇠 계수
    EnvelopeFollower m_env; // dB 영역 감소량을 평활
    float m_makeup = 1.f;
    float m_lastGrDb = 0.f;
};

// 노이즈 게이트 (hysteresis · hold 없음 — 단순형): 엔벨로프가 threshold 아래면 이득 → floor
class NoiseGate {
public:
    void setup(double sampleRate, float thresholdDb = -50.f, float floorDb = -80.f, double attackMs = 1.0,
               double releaseMs = 50.0) noexcept;
    void reset() noexcept;
    void processInterleaved(float* data, std::size_t frames, std::size_t channels) noexcept;

private:
    float m_threshold = 0.f;
    float m_floor = 0.f;
    EnvelopeFollower m_detector;
    EnvelopeFollower m_gainSmooth;
};

// 선형 램프 값 평활 (파라미터 지퍼 잡음 방지)
class SmoothedValue {
public:
    void reset(float value) noexcept {
        m_current = m_target = value;
        m_steps = 0;
    }
    void setTarget(float target, std::size_t rampSamples) noexcept {
        m_target = target;
        if (rampSamples == 0) {
            m_current = target;
            m_steps = 0;
            return;
        }
        m_steps = rampSamples;
        m_delta = (m_target - m_current) / static_cast<float>(rampSamples);
    }
    [[nodiscard]] float next() noexcept {
        if (m_steps == 0) {
            return m_current;
        }
        --m_steps;
        m_current = m_steps == 0 ? m_target : m_current + m_delta;
        return m_current;
    }
    // n 표본 뒤의 값 (상태는 그대로)
    [[nodiscard]] float valueAfter(std::size_t n) const noexcept {
        return n >= m_steps ? m_target : m_current + m_delta * static_cast<float>(n);
    }
    // n 표본을 건너뛴다 (블록 단위 처리)
    void skip(std::size_t n) noexcept {
        if (n >= m_steps) {
            m_current = m_target;
            m_steps = 0;
        } else {
            m_current += m_delta * static_cast<float>(n);
            m_steps -= n;
        }
    }
    [[nodiscard]] float current() const noexcept { return m_current; }
    [[nodiscard]] float target() const noexcept { return m_target; }
    [[nodiscard]] bool ramping() const noexcept { return m_steps != 0; }

private:
    float m_current = 0.f;
    float m_target = 0.f;
    float m_delta = 0.f;
    std::size_t m_steps = 0;
};

} // namespace sonoryta::dsp
