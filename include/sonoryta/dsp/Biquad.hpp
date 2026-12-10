#pragma once
// 2 차 IIR (biquad) 필터 (Sonoryta::DSP). 계수 설계는 RBJ Audio EQ Cookbook (Robert Bristow-Johnson) 식,
// 처리는 Transposed Direct Form II · 상태는 double (낮은 주파수 · 높은 Q 에서의 수치 안정성).
//
//   auto c = BiquadCoefficients::design(BiquadType::LowPass, 48000.0, 1000.0, 0.7071);
//   Biquad lp(c);
//   for (float& s : block) s = lp.process(s);
//
// 실시간 안전: process* 는 할당 · 잠금 없음. 계수 설계 (cos · sin · pow) 도 할당은 없지만 블록마다 하지 않는다.
// 한 Biquad 는 한 채널의 상태 — 채널마다 하나씩 둔다.

#include <complex>
#include <cstddef>
#include <span>

namespace sonoryta::dsp {

enum class BiquadType : unsigned char { LowPass, HighPass, BandPass, Notch, AllPass, Peak, LowShelf, HighShelf };

struct BiquadCoefficients {
    // H(z) = (b0 + b1 z^-1 + b2 z^-2) / (1 + a1 z^-1 + a2 z^-2) — a0 로 정규화됨
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;

    // frequency: 차단 · 중심 주파수 (Hz, 0 < f < sampleRate/2 로 자른다). q > 0. gainDb: Peak · Shelf 만.
    // BandPass 는 정점 이득 0 dB 판 (constant 0 dB peak gain). Shelf 의 q 는 기울기 S 가 아니라 Q.
    [[nodiscard]] static BiquadCoefficients design(BiquadType type, double sampleRate, double frequency, double q,
                                                   double gainDb = 0.0) noexcept;

    [[nodiscard]] std::complex<double> response(double frequency, double sampleRate) const noexcept;
    [[nodiscard]] double magnitudeDb(double frequency, double sampleRate) const noexcept;
    [[nodiscard]] double phase(double frequency, double sampleRate) const noexcept; // 라디안
    // 극점이 단위원 안에 있는가 (|a2| < 1 && |a1| < 1 + a2)
    [[nodiscard]] bool stable() const noexcept;
};

class Biquad {
public:
    Biquad() = default;
    explicit Biquad(const BiquadCoefficients& c) noexcept : m_c(c) {}

    void setCoefficients(const BiquadCoefficients& c) noexcept { m_c = c; }
    [[nodiscard]] const BiquadCoefficients& coefficients() const noexcept { return m_c; }
    void reset() noexcept { m_z1 = m_z2 = 0.0; }

    [[nodiscard]] float process(float x) noexcept {
        const double in = x;
        const double y = m_c.b0 * in + m_z1;
        m_z1 = m_c.b1 * in - m_c.a1 * y + m_z2;
        m_z2 = m_c.b2 * in - m_c.a2 * y;
        return static_cast<float>(y);
    }

    void process(std::span<float> block) noexcept;
    // 엇갈린 버퍼의 한 채널만 (channel < channels)
    void processInterleaved(float* data, std::size_t frames, std::size_t channels, std::size_t channel) noexcept;

private:
    BiquadCoefficients m_c;
    double m_z1 = 0.0;
    double m_z2 = 0.0;
};

// 직렬 biquad 묶음 — 고차 필터 · 파라메트릭 EQ 의 기본형. 최대 kMaxStages 단
class BiquadCascade {
public:
    static constexpr std::size_t kMaxStages = 16;

    bool addStage(const BiquadCoefficients& c) noexcept;
    bool setStage(std::size_t index, const BiquadCoefficients& c) noexcept;
    void clear() noexcept { m_count = 0; }
    void reset() noexcept;
    [[nodiscard]] std::size_t stages() const noexcept { return m_count; }
    [[nodiscard]] float process(float x) noexcept;
    void process(std::span<float> block) noexcept;
    [[nodiscard]] double magnitudeDb(double frequency, double sampleRate) const noexcept;

private:
    Biquad m_stages[kMaxStages];
    std::size_t m_count = 0;
};

} // namespace sonoryta::dsp
