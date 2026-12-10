#include "sonoryta/dsp/Oscillator.hpp"

#include <cmath>
#include <numbers>

namespace sonoryta::dsp {
namespace {

// PolyBLEP 보정 — t: 위상 [0,1), dt: 증분
double polyBlep(double t, double dt) noexcept {
    if (dt <= 0.0) {
        return 0.0;
    }
    if (t < dt) {
        t /= dt;
        return t + t - t * t - 1.0;
    }
    if (t > 1.0 - dt) {
        t = (t - 1.0) / dt;
        return t * t + t + t + 1.0;
    }
    return 0.0;
}

} // namespace

Oscillator::Oscillator(Waveform wave, double sampleRate, double frequency, float amplitude) noexcept
    : m_wave(wave), m_sampleRate(sampleRate > 0 ? sampleRate : 48000.0), m_freq(frequency), m_amp(amplitude) {
    updateIncrement();
}

void Oscillator::setSampleRate(double sr) noexcept {
    if (sr > 0.0) {
        m_sampleRate = sr;
        updateIncrement();
    }
}

void Oscillator::setFrequency(double hz) noexcept {
    m_freq = std::isfinite(hz) ? hz : 0.0;
    updateIncrement();
}

void Oscillator::setPhase(double phase01) noexcept {
    m_phase = phase01 - std::floor(phase01);
}

void Oscillator::updateIncrement() noexcept {
    m_inc = m_freq / m_sampleRate;
    m_inc -= std::floor(m_inc); // 나이퀴스트 넘는 주파수도 위상은 [0,1) 안
}

float Oscillator::next() noexcept {
    const double t = m_phase;
    double v = 0.0;
    switch (m_wave) {
    case Waveform::Sine:
        v = std::sin(2.0 * std::numbers::pi * t);
        break;
    case Waveform::Square:
        v = t < 0.5 ? 1.0 : -1.0;
        v += polyBlep(t, m_inc);
        v -= polyBlep(std::fmod(t + 0.5, 1.0), m_inc);
        break;
    case Waveform::Triangle:
        v = t < 0.5 ? 4.0 * t - 1.0 : 3.0 - 4.0 * t;
        break;
    case Waveform::Sawtooth:
        v = 2.0 * t - 1.0;
        v -= polyBlep(t, m_inc);
        break;
    }
    m_phase += m_inc;
    if (m_phase >= 1.0) {
        m_phase -= 1.0;
    }
    return static_cast<float>(v) * m_amp;
}

void Oscillator::fill(std::span<float> out) noexcept {
    for (float& s : out) {
        s = next();
    }
}

void Oscillator::fillInterleaved(float* out, std::size_t frames, std::size_t channels) noexcept {
    for (std::size_t f = 0; f < frames; ++f) {
        const float v = next();
        for (std::size_t c = 0; c < channels; ++c) {
            out[f * channels + c] = v;
        }
    }
}

WhiteNoise::WhiteNoise(std::uint32_t seed, float amplitude) noexcept : m_state(seed != 0 ? seed : 1u), m_amp(amplitude) {}

float WhiteNoise::next() noexcept {
    std::uint32_t x = m_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    m_state = x;
    // 위 24 비트 → [0,1) → [-1,1)
    const float u = static_cast<float>(x >> 8) * (1.f / 16777216.f);
    return (u * 2.f - 1.f) * m_amp;
}

void WhiteNoise::fill(std::span<float> out) noexcept {
    for (float& s : out) {
        s = next();
    }
}

PinkNoise::PinkNoise(std::uint32_t seed, float amplitude) noexcept : m_white(seed, 1.f), m_amp(amplitude) {}

float PinkNoise::next() noexcept {
    const float w = m_white.next();
    m_b[0] = 0.99886f * m_b[0] + w * 0.0555179f;
    m_b[1] = 0.99332f * m_b[1] + w * 0.0750759f;
    m_b[2] = 0.96900f * m_b[2] + w * 0.1538520f;
    m_b[3] = 0.86650f * m_b[3] + w * 0.3104856f;
    m_b[4] = 0.55000f * m_b[4] + w * 0.5329522f;
    m_b[5] = -0.7616f * m_b[5] - w * 0.0168980f;
    const float pink = m_b[0] + m_b[1] + m_b[2] + m_b[3] + m_b[4] + m_b[5] + m_b[6] + w * 0.5362f;
    m_b[6] = w * 0.115926f;
    return pink * 0.11f * m_amp; // 약 ±1 범위로 맞춘다
}

void PinkNoise::fill(std::span<float> out) noexcept {
    for (float& s : out) {
        s = next();
    }
}

} // namespace sonoryta::dsp
