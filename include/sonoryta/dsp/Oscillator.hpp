#pragma once
// 신호 발생기 (Sonoryta::DSP): 사인 · 사각 · 삼각 · 톱니 · 백색 잡음 · 분홍 잡음.
// 사각 · 톱니는 PolyBLEP 로 앨리어싱을 줄인다 (완전한 대역 제한은 아님). 삼각은 단순형 (고조파가 1/n² 로 줄어든다).
// 결정적: 같은 seed 면 같은 잡음. 실시간 안전: 할당 · 잠금 없음.

#include <cstdint>
#include <span>

namespace sonoryta::dsp {

enum class Waveform : unsigned char { Sine, Square, Triangle, Sawtooth };

class Oscillator {
public:
    Oscillator() = default;
    Oscillator(Waveform wave, double sampleRate, double frequency, float amplitude = 1.f) noexcept;

    void setWaveform(Waveform w) noexcept { m_wave = w; }
    void setSampleRate(double sr) noexcept;
    void setFrequency(double hz) noexcept;
    void setAmplitude(float a) noexcept { m_amp = a; }
    void setPhase(double phase01) noexcept; // [0, 1)
    void reset() noexcept { m_phase = 0.0; }

    [[nodiscard]] float next() noexcept;
    void fill(std::span<float> out) noexcept;
    // 엇갈린 버퍼의 모든 채널에 같은 값
    void fillInterleaved(float* out, std::size_t frames, std::size_t channels) noexcept;

private:
    void updateIncrement() noexcept;

    Waveform m_wave = Waveform::Sine;
    double m_sampleRate = 48000.0;
    double m_freq = 440.0;
    double m_phase = 0.0; // [0, 1)
    double m_inc = 440.0 / 48000.0;
    float m_amp = 1.f;
};

// xorshift32 백색 잡음 [-amp, amp)
class WhiteNoise {
public:
    explicit WhiteNoise(std::uint32_t seed = 0x9E3779B9u, float amplitude = 1.f) noexcept;
    [[nodiscard]] float next() noexcept;
    void fill(std::span<float> out) noexcept;

private:
    std::uint32_t m_state;
    float m_amp;
};

// 분홍 잡음 (−3 dB/oct) — Paul Kellet 의 정밀 필터 (백색 잡음에 1 차 저역 7 개)
class PinkNoise {
public:
    explicit PinkNoise(std::uint32_t seed = 0x2545F491u, float amplitude = 1.f) noexcept;
    [[nodiscard]] float next() noexcept;
    void fill(std::span<float> out) noexcept;

private:
    WhiteNoise m_white;
    float m_amp;
    float m_b[7] = {};
};

} // namespace sonoryta::dsp
