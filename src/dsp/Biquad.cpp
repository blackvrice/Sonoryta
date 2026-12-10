#include "sonoryta/dsp/Biquad.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace sonoryta::dsp {

BiquadCoefficients BiquadCoefficients::design(BiquadType type, double sampleRate, double frequency, double q,
                                              double gainDb) noexcept {
    BiquadCoefficients c;
    if (!(sampleRate > 0.0) || !(q > 0.0) || !std::isfinite(frequency)) {
        return c; // 통과 (항등)
    }
    const double nyquist = sampleRate * 0.5;
    const double f = std::clamp(frequency, 1e-6 * sampleRate, nyquist * 0.9999);
    const double w0 = 2.0 * std::numbers::pi * f / sampleRate;
    const double cw = std::cos(w0);
    const double sw = std::sin(w0);
    const double alpha = sw / (2.0 * q);
    const double A = std::pow(10.0, gainDb / 40.0);
    double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
    switch (type) {
    case BiquadType::LowPass:
        b0 = (1 - cw) / 2;
        b1 = 1 - cw;
        b2 = (1 - cw) / 2;
        a0 = 1 + alpha;
        a1 = -2 * cw;
        a2 = 1 - alpha;
        break;
    case BiquadType::HighPass:
        b0 = (1 + cw) / 2;
        b1 = -(1 + cw);
        b2 = (1 + cw) / 2;
        a0 = 1 + alpha;
        a1 = -2 * cw;
        a2 = 1 - alpha;
        break;
    case BiquadType::BandPass:
        b0 = alpha;
        b1 = 0;
        b2 = -alpha;
        a0 = 1 + alpha;
        a1 = -2 * cw;
        a2 = 1 - alpha;
        break;
    case BiquadType::Notch:
        b0 = 1;
        b1 = -2 * cw;
        b2 = 1;
        a0 = 1 + alpha;
        a1 = -2 * cw;
        a2 = 1 - alpha;
        break;
    case BiquadType::AllPass:
        b0 = 1 - alpha;
        b1 = -2 * cw;
        b2 = 1 + alpha;
        a0 = 1 + alpha;
        a1 = -2 * cw;
        a2 = 1 - alpha;
        break;
    case BiquadType::Peak:
        b0 = 1 + alpha * A;
        b1 = -2 * cw;
        b2 = 1 - alpha * A;
        a0 = 1 + alpha / A;
        a1 = -2 * cw;
        a2 = 1 - alpha / A;
        break;
    case BiquadType::LowShelf: {
        const double sa = 2 * std::sqrt(A) * alpha;
        b0 = A * ((A + 1) - (A - 1) * cw + sa);
        b1 = 2 * A * ((A - 1) - (A + 1) * cw);
        b2 = A * ((A + 1) - (A - 1) * cw - sa);
        a0 = (A + 1) + (A - 1) * cw + sa;
        a1 = -2 * ((A - 1) + (A + 1) * cw);
        a2 = (A + 1) + (A - 1) * cw - sa;
        break;
    }
    case BiquadType::HighShelf: {
        const double sa = 2 * std::sqrt(A) * alpha;
        b0 = A * ((A + 1) + (A - 1) * cw + sa);
        b1 = -2 * A * ((A - 1) + (A + 1) * cw);
        b2 = A * ((A + 1) + (A - 1) * cw - sa);
        a0 = (A + 1) - (A - 1) * cw + sa;
        a1 = 2 * ((A - 1) - (A + 1) * cw);
        a2 = (A + 1) - (A - 1) * cw - sa;
        break;
    }
    }
    c.b0 = b0 / a0;
    c.b1 = b1 / a0;
    c.b2 = b2 / a0;
    c.a1 = a1 / a0;
    c.a2 = a2 / a0;
    return c;
}

std::complex<double> BiquadCoefficients::response(double frequency, double sampleRate) const noexcept {
    const double w = 2.0 * std::numbers::pi * frequency / sampleRate;
    const std::complex<double> z1 = std::polar(1.0, -w);
    const std::complex<double> z2 = z1 * z1;
    return (b0 + b1 * z1 + b2 * z2) / (1.0 + a1 * z1 + a2 * z2);
}

double BiquadCoefficients::magnitudeDb(double frequency, double sampleRate) const noexcept {
    const double m = std::abs(response(frequency, sampleRate));
    return m > 0.0 ? 20.0 * std::log10(m) : -300.0;
}

double BiquadCoefficients::phase(double frequency, double sampleRate) const noexcept {
    return std::arg(response(frequency, sampleRate));
}

bool BiquadCoefficients::stable() const noexcept {
    return std::fabs(a2) < 1.0 && std::fabs(a1) < 1.0 + a2;
}

void Biquad::process(std::span<float> block) noexcept {
    for (float& s : block) {
        s = process(s);
    }
}

void Biquad::processInterleaved(float* data, std::size_t frames, std::size_t channels, std::size_t channel) noexcept {
    if (channel >= channels) {
        return;
    }
    for (std::size_t f = 0; f < frames; ++f) {
        float& s = data[f * channels + channel];
        s = process(s);
    }
}

bool BiquadCascade::addStage(const BiquadCoefficients& c) noexcept {
    if (m_count >= kMaxStages) {
        return false;
    }
    m_stages[m_count] = Biquad(c);
    ++m_count;
    return true;
}

bool BiquadCascade::setStage(std::size_t index, const BiquadCoefficients& c) noexcept {
    if (index >= m_count) {
        return false;
    }
    m_stages[index].setCoefficients(c);
    return true;
}

void BiquadCascade::reset() noexcept {
    for (std::size_t i = 0; i < m_count; ++i) {
        m_stages[i].reset();
    }
}

float BiquadCascade::process(float x) noexcept {
    for (std::size_t i = 0; i < m_count; ++i) {
        x = m_stages[i].process(x);
    }
    return x;
}

void BiquadCascade::process(std::span<float> block) noexcept {
    for (std::size_t i = 0; i < m_count; ++i) {
        m_stages[i].process(block);
    }
}

double BiquadCascade::magnitudeDb(double frequency, double sampleRate) const noexcept {
    double db = 0.0;
    for (std::size_t i = 0; i < m_count; ++i) {
        db += m_stages[i].coefficients().magnitudeDb(frequency, sampleRate);
    }
    return db;
}

} // namespace sonoryta::dsp
