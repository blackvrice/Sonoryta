#include "sonoryta/dsp/Fft.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "sonoryta/dsp/Level.hpp"

namespace sonoryta::dsp {

bool Fft::isValidSize(std::size_t size) noexcept {
    return size >= 2 && size <= (std::size_t{1} << 24) && (size & (size - 1)) == 0;
}

Fft::Fft(std::size_t size) {
    if (!isValidSize(size)) {
        return;
    }
    m_size = size;
    m_twiddles.resize(size / 2);
    for (std::size_t k = 0; k < size / 2; ++k) {
        const double a = -2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(size);
        m_twiddles[k] = {std::cos(a), std::sin(a)};
    }
    std::size_t bits = 0;
    while ((std::size_t{1} << bits) < size) {
        ++bits;
    }
    m_bitReverse.resize(size);
    for (std::size_t i = 0; i < size; ++i) {
        std::size_t r = 0;
        for (std::size_t b = 0; b < bits; ++b) {
            r |= ((i >> b) & 1u) << (bits - 1 - b);
        }
        m_bitReverse[i] = r;
    }
    m_scratch.resize(size);
}

void Fft::transform(std::complex<float>* data, bool inverse) const noexcept {
    const std::size_t n = m_size;
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t r = m_bitReverse[i];
        if (r > i) {
            std::swap(data[i], data[r]);
        }
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const std::size_t half = len / 2;
        const std::size_t stride = n / len;
        for (std::size_t start = 0; start < n; start += len) {
            for (std::size_t k = 0; k < half; ++k) {
                std::complex<double> w = m_twiddles[k * stride];
                if (inverse) {
                    w = std::conj(w);
                }
                const std::complex<double> a(data[start + k]);
                const std::complex<double> b = std::complex<double>(data[start + k + half]) * w;
                data[start + k] = std::complex<float>(a + b);
                data[start + k + half] = std::complex<float>(a - b);
            }
        }
    }
    if (inverse) {
        const float s = 1.f / static_cast<float>(n);
        for (std::size_t i = 0; i < n; ++i) {
            data[i] *= s;
        }
    }
}

bool Fft::forward(std::span<std::complex<float>> data) const noexcept {
    if (!valid() || data.size() != m_size) {
        return false;
    }
    transform(data.data(), false);
    return true;
}

bool Fft::inverse(std::span<std::complex<float>> data) const noexcept {
    if (!valid() || data.size() != m_size) {
        return false;
    }
    transform(data.data(), true);
    return true;
}

bool Fft::forwardReal(std::span<const float> input, std::span<std::complex<float>> spectrum) noexcept {
    if (!valid() || input.size() != m_size || spectrum.size() != m_size / 2 + 1) {
        return false;
    }
    for (std::size_t i = 0; i < m_size; ++i) {
        m_scratch[i] = {input[i], 0.f};
    }
    transform(m_scratch.data(), false);
    std::copy_n(m_scratch.begin(), m_size / 2 + 1, spectrum.begin());
    return true;
}

bool Fft::inverseReal(std::span<const std::complex<float>> spectrum, std::span<float> output) noexcept {
    if (!valid() || output.size() != m_size || spectrum.size() != m_size / 2 + 1) {
        return false;
    }
    for (std::size_t k = 0; k <= m_size / 2; ++k) {
        m_scratch[k] = spectrum[k];
    }
    for (std::size_t k = m_size / 2 + 1; k < m_size; ++k) {
        m_scratch[k] = std::conj(spectrum[m_size - k]);
    }
    transform(m_scratch.data(), true);
    for (std::size_t i = 0; i < m_size; ++i) {
        output[i] = m_scratch[i].real();
    }
    return true;
}

std::vector<std::complex<float>> Fft::forward(std::span<const float> input) {
    if (!valid()) {
        return {};
    }
    std::vector<float> padded(m_size, 0.f);
    std::copy_n(input.begin(), std::min(input.size(), m_size), padded.begin());
    std::vector<std::complex<float>> out(m_size / 2 + 1);
    forwardReal(padded, out);
    return out;
}

void magnitudeDb(std::span<const std::complex<float>> spectrum, std::span<float> outDb, float scale) noexcept {
    const std::size_t n = std::min(spectrum.size(), outDb.size());
    const float inv = scale > 0.f ? 1.f / scale : 1.f;
    for (std::size_t i = 0; i < n; ++i) {
        outDb[i] = linearToDb(std::abs(spectrum[i]) * inv);
    }
}

void dft(std::span<const std::complex<float>> in, std::span<std::complex<float>> out, bool inverse) {
    const std::size_t n = std::min(in.size(), out.size());
    const double sign = inverse ? 1.0 : -1.0;
    for (std::size_t k = 0; k < n; ++k) {
        std::complex<double> sum{};
        for (std::size_t t = 0; t < n; ++t) {
            const double a = sign * 2.0 * std::numbers::pi * static_cast<double>((k * t) % n) / static_cast<double>(n);
            sum += std::complex<double>(in[t]) * std::complex<double>(std::cos(a), std::sin(a));
        }
        if (inverse) {
            sum /= static_cast<double>(n);
        }
        out[k] = std::complex<float>(sum);
    }
}

} // namespace sonoryta::dsp
