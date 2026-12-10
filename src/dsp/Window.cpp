#include "sonoryta/dsp/Window.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace sonoryta::dsp {

std::string_view windowName(WindowType type) noexcept {
    switch (type) {
    case WindowType::Rectangular:
        return "Rectangular";
    case WindowType::Hann:
        return "Hann";
    case WindowType::Hamming:
        return "Hamming";
    case WindowType::Blackman:
        return "Blackman";
    case WindowType::BlackmanHarris:
        return "Blackman-Harris";
    }
    return "?";
}

void fillWindow(std::span<float> out, WindowType type, bool periodic) noexcept {
    const std::size_t n = out.size();
    if (n == 0) {
        return;
    }
    if (n == 1) {
        out[0] = 1.f;
        return;
    }
    const double denom = periodic ? static_cast<double>(n) : static_cast<double>(n - 1);
    for (std::size_t i = 0; i < n; ++i) {
        const double x = 2.0 * std::numbers::pi * static_cast<double>(i) / denom;
        double w = 1.0;
        switch (type) {
        case WindowType::Rectangular:
            w = 1.0;
            break;
        case WindowType::Hann:
            w = 0.5 - 0.5 * std::cos(x);
            break;
        case WindowType::Hamming:
            w = 0.54 - 0.46 * std::cos(x);
            break;
        case WindowType::Blackman:
            w = 0.42 - 0.5 * std::cos(x) + 0.08 * std::cos(2.0 * x);
            break;
        case WindowType::BlackmanHarris:
            w = 0.35875 - 0.48829 * std::cos(x) + 0.14128 * std::cos(2.0 * x) - 0.01168 * std::cos(3.0 * x);
            break;
        }
        out[i] = static_cast<float>(w);
    }
}

float coherentGain(std::span<const float> window) noexcept {
    if (window.empty()) {
        return 0.f;
    }
    double s = 0.0;
    for (const float w : window) {
        s += w;
    }
    return static_cast<float>(s / static_cast<double>(window.size()));
}

void applyWindow(std::span<const float> in, std::span<const float> window, std::span<float> out) noexcept {
    const std::size_t n = std::min({in.size(), window.size(), out.size()});
    for (std::size_t i = 0; i < n; ++i) {
        out[i] = in[i] * window[i];
    }
}

} // namespace sonoryta::dsp
