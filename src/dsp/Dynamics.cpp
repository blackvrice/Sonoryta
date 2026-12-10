#include "sonoryta/dsp/Dynamics.hpp"

#include <algorithm>
#include <cmath>

#include "sonoryta/dsp/Level.hpp"

namespace sonoryta::dsp {

float timeConstantCoefficient(double sampleRate, double ms) noexcept {
    if (!(sampleRate > 0.0) || !(ms > 0.0)) {
        return 0.f; // 즉시
    }
    return static_cast<float>(std::exp(-1.0 / (sampleRate * ms * 0.001)));
}

void EnvelopeFollower::setup(double sampleRate, double attackMs, double releaseMs) noexcept {
    m_attack = timeConstantCoefficient(sampleRate, attackMs);
    m_release = timeConstantCoefficient(sampleRate, releaseMs);
}

void PeakLimiter::setup(double sampleRate, float ceilingDb, double releaseMs) noexcept {
    m_ceiling = std::min(dbToLinear(ceilingDb), 1.f);
    m_release = timeConstantCoefficient(sampleRate, releaseMs);
    m_gain = 1.f;
}

void PeakLimiter::processInterleaved(float* data, std::size_t frames, std::size_t channels) noexcept {
    for (std::size_t f = 0; f < frames; ++f) {
        float* frame = data + f * channels;
        float level = 0.f;
        for (std::size_t c = 0; c < channels; ++c) {
            if (!std::isfinite(frame[c])) {
                frame[c] = 0.f;
            }
            level = std::max(level, std::fabs(frame[c]));
        }
        // release: 1 쪽으로 돌아간다
        m_gain = 1.f + m_release * (m_gain - 1.f);
        if (level * m_gain > m_ceiling) {
            m_gain = m_ceiling / level; // 즉시 attack
        }
        for (std::size_t c = 0; c < channels; ++c) {
            frame[c] = std::clamp(frame[c] * m_gain, -m_ceiling, m_ceiling);
        }
    }
}

void Compressor::setup(double sampleRate, const CompressorParams& p) noexcept {
    m_p = p;
    m_p.ratio = std::max(1.f, p.ratio);
    m_p.kneeDb = std::max(0.f, p.kneeDb);
    // 감소량 (음수 dB) 이 커지는 쪽이 attack
    m_env.setup(sampleRate, p.attackMs, p.releaseMs);
    m_peakRelease = timeConstantCoefficient(sampleRate, p.releaseMs);
    m_makeup = dbToLinear(p.makeupDb);
}

float Compressor::gainReductionDb(float x) const noexcept {
    const float t = m_p.thresholdDb;
    const float k = m_p.kneeDb;
    const float slope = 1.f / m_p.ratio - 1.f; // ≤ 0
    if (k > 0.f && 2.f * (x - t) > -k && 2.f * (x - t) < k) {
        const float d = x - t + k * 0.5f;
        return slope * d * d / (2.f * k);
    }
    return x > t ? slope * (x - t) : 0.f;
}

void Compressor::processInterleaved(float* data, std::size_t frames, std::size_t channels) noexcept {
    for (std::size_t f = 0; f < frames; ++f) {
        float* frame = data + f * channels;
        float level = 0.f;
        for (std::size_t c = 0; c < channels; ++c) {
            level = std::max(level, std::fabs(frame[c]));
        }
        m_peak = std::max(level, m_peak * m_peakRelease);
        level = m_peak;
        const float target = gainReductionDb(linearToDb(level)); // ≤ 0
        // EnvelopeFollower 는 "커지면 attack" — 감소량의 크기 (양수) 로 추종
        const float gr = -m_env.process(-target);
        m_lastGrDb = gr;
        const float g = dbToLinear(gr) * m_makeup;
        for (std::size_t c = 0; c < channels; ++c) {
            frame[c] *= g;
        }
    }
}

void NoiseGate::setup(double sampleRate, float thresholdDb, float floorDb, double attackMs, double releaseMs) noexcept {
    m_threshold = dbToLinear(thresholdDb);
    m_floor = dbToLinear(floorDb);
    m_detector.setup(sampleRate, 0.1, releaseMs);
    m_gainSmooth.setup(sampleRate, attackMs, releaseMs);
    reset();
}

void NoiseGate::reset() noexcept {
    m_detector.reset(0.f);
    m_gainSmooth.reset(m_floor);
}

void NoiseGate::processInterleaved(float* data, std::size_t frames, std::size_t channels) noexcept {
    for (std::size_t f = 0; f < frames; ++f) {
        float* frame = data + f * channels;
        float level = 0.f;
        for (std::size_t c = 0; c < channels; ++c) {
            level = std::max(level, std::fabs(frame[c]));
        }
        const float env = m_detector.process(level);
        const float g = m_gainSmooth.process(env >= m_threshold ? 1.f : m_floor);
        for (std::size_t c = 0; c < channels; ++c) {
            frame[c] *= g;
        }
    }
}

} // namespace sonoryta::dsp
