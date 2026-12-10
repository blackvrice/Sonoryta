#include "sonoryta/dsp/Resampler.hpp"

#include <algorithm>
#include <cmath>

namespace sonoryta::dsp {

StreamResampler::StreamResampler(std::size_t channels, double inRate, double outRate, Interpolation interp) noexcept {
    configure(channels, inRate, outRate, interp);
}

bool StreamResampler::configure(std::size_t channels, double inRate, double outRate, Interpolation interp) noexcept {
    if (channels == 0 || channels > kMaxChannels || !(inRate > 0.0) || !(outRate > 0.0)) {
        return false;
    }
    m_channels = channels;
    m_step = inRate / outRate;
    m_interp = interp;
    reset();
    return true;
}

bool StreamResampler::setRatio(double ratio) noexcept {
    if (!(ratio > 0.0) || !std::isfinite(ratio)) {
        return false;
    }
    m_step = ratio;
    return true;
}

void StreamResampler::reset() noexcept {
    m_pos = 0.0;
    for (auto& h : m_hist) {
        std::fill(std::begin(h), std::end(h), 0.f);
    }
}

float StreamResampler::frameAt(const float* in, std::ptrdiff_t index, std::size_t ch) const noexcept {
    if (index < 0) {
        return m_hist[static_cast<std::size_t>(index + 3)][ch]; // index ≥ -3
    }
    return in[static_cast<std::size_t>(index) * m_channels + ch];
}

ResampleResult StreamResampler::process(const float* in, std::size_t inFrames, float* out,
                                        std::size_t outCapacity) noexcept {
    ResampleResult r;
    if (m_channels == 0) {
        return r;
    }
    const auto n = static_cast<std::ptrdiff_t>(inFrames);
    const std::ptrdiff_t lookahead = m_interp == Interpolation::Cubic ? 2 : 1;
    bool outputFull = false;
    while (true) {
        const auto i0 = static_cast<std::ptrdiff_t>(std::floor(m_pos));
        if (i0 + lookahead >= n) {
            break;
        }
        if (r.produced >= outCapacity) {
            outputFull = true;
            break;
        }
        const float t = static_cast<float>(m_pos - static_cast<double>(i0));
        float* o = out + r.produced * m_channels;
        for (std::size_t c = 0; c < m_channels; ++c) {
            const float x0 = frameAt(in, i0, c);
            const float x1 = frameAt(in, i0 + 1, c);
            if (m_interp == Interpolation::Cubic) {
                o[c] = cubicInterpolate(frameAt(in, i0 - 1, c), x0, x1, frameAt(in, i0 + 2, c), t);
            } else {
                o[c] = x0 + (x1 - x0) * t;
            }
        }
        ++r.produced;
        m_pos += m_step;
    }
    std::ptrdiff_t consumed = n;
    if (outputFull) {
        consumed = std::clamp<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(std::floor(m_pos)) - 1, 0, n);
    }
    // 새 이력 = consumed-3 .. consumed-1 (옛 이력 · 이번 입력에서)
    float hist[3][kMaxChannels];
    for (std::ptrdiff_t k = 0; k < 3; ++k) {
        const std::ptrdiff_t idx = consumed - 3 + k;
        for (std::size_t c = 0; c < m_channels; ++c) {
            hist[k][c] = frameAt(in, idx, c);
        }
    }
    for (std::size_t k = 0; k < 3; ++k) {
        std::copy_n(hist[k], m_channels, m_hist[k]);
    }
    m_pos -= static_cast<double>(consumed);
    r.consumed = static_cast<std::size_t>(consumed);
    return r;
}

std::size_t StreamResampler::estimateOutput(std::size_t inFrames) const noexcept {
    return static_cast<std::size_t>(std::ceil(static_cast<double>(inFrames) / m_step)) + 2;
}

std::vector<float> resample(std::span<const float> interleaved, std::size_t channels, double inRate, double outRate,
                            Interpolation interp) {
    if (channels == 0 || !(inRate > 0.0) || !(outRate > 0.0)) {
        return {};
    }
    const std::size_t inFrames = interleaved.size() / channels;
    const auto target = static_cast<std::size_t>(std::llround(static_cast<double>(inFrames) * outRate / inRate));
    std::vector<float> out(target * channels, 0.f);
    StreamResampler rs(channels, inRate, outRate, interp);
    std::size_t produced = 0;
    std::size_t at = 0;
    while (at < inFrames && produced < target) {
        const auto r = rs.process(interleaved.data() + at * channels, inFrames - at, out.data() + produced * channels,
                                  target - produced);
        at += r.consumed;
        produced += r.produced;
        if (r.consumed == 0 && r.produced == 0) {
            break;
        }
    }
    // 꼬리: 0 을 넣어 남은 출력을 낸다 (보간 지연만큼)
    const std::vector<float> zeros(4 * channels, 0.f);
    for (int guard = 0; produced < target && guard < 1'000'000; ++guard) {
        const auto r = rs.process(zeros.data(), 4, out.data() + produced * channels, target - produced);
        produced += r.produced;
    }
    return out;
}

} // namespace sonoryta::dsp
