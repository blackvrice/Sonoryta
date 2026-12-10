#pragma once
// 고속 푸리에 변환 (Sonoryta::DSP). 반복형 radix-2, 크기는 2 의 거듭제곱 (2 ~ 2^24).
//
//   sonoryta::dsp::Fft fft(2048);
//   std::vector<std::complex<float>> spectrum = fft.forward(samples); // 실수 입력 → N/2 + 1 개
//
// 정의: X[k] = Σ x[n] e^{-2πikn/N} (정규화 없음). inverse 는 1/N 을 곱한다 — forward → inverse 가 항등.
// 실시간 안전: 생성 (트위들 · 비트 역순 표 할당) 은 실시간 밖에서. forward/inverse 의 span 판은 할당 없음.
// 벡터를 돌려주는 판은 할당한다 (편의용). 스레드 안전: const 메서드는 동시에 불러도 된다 — 단 실수 변환 (forwardReal ·
// inverseReal) 은 내부 작업 버퍼를 쓰므로 한 객체를 한 스레드에서만.

#include <complex>
#include <cstddef>
#include <span>
#include <vector>

namespace sonoryta::dsp {

class Fft {
public:
    // size 가 2 의 거듭제곱 (2 ~ 2^24) 이 아니면 valid() == false — 변환은 아무것도 하지 않는다
    explicit Fft(std::size_t size);

    [[nodiscard]] static bool isValidSize(std::size_t size) noexcept;
    [[nodiscard]] bool valid() const noexcept { return m_size != 0; }
    [[nodiscard]] std::size_t size() const noexcept { return m_size; }

    // 제자리 복소 변환. data.size() 는 size() 와 같아야 한다 (다르면 아무것도 하지 않고 false)
    bool forward(std::span<std::complex<float>> data) const noexcept;
    bool inverse(std::span<std::complex<float>> data) const noexcept;

    // 실수 입력 size() 개 → 스펙트럼 size()/2 + 1 개 (나머지는 켤레 대칭)
    bool forwardReal(std::span<const float> input, std::span<std::complex<float>> spectrum) noexcept;
    // 스펙트럼 size()/2 + 1 개 → 실수 size() 개 (1/N 정규화)
    bool inverseReal(std::span<const std::complex<float>> spectrum, std::span<float> output) noexcept;

    // 편의 (할당): 실수 입력의 스펙트럼 (input 이 짧으면 0 을 채우고, 길면 앞 size() 개만)
    [[nodiscard]] std::vector<std::complex<float>> forward(std::span<const float> input);

private:
    void transform(std::complex<float>* data, bool inverse) const noexcept;

    std::size_t m_size = 0;
    std::vector<std::complex<double>> m_twiddles; // e^{-2πik/N}, k < N/2 (정밀도를 위해 double)
    std::vector<std::size_t> m_bitReverse;
    std::vector<std::complex<float>> m_scratch;
};

// 진폭 스펙트럼 → dB (|X| / scale). scale 은 보통 N/2 · 창 coherent gain
void magnitudeDb(std::span<const std::complex<float>> spectrum, std::span<float> outDb, float scale = 1.f) noexcept;

// 직접 DFT (O(N²), 검증 · 작은 N 용 — 임의 크기)
void dft(std::span<const std::complex<float>> in, std::span<std::complex<float>> out, bool inverse = false);

} // namespace sonoryta::dsp
