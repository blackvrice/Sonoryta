#pragma once
// 잠금 없는 단일 생산자 · 단일 소비자 PCM 링 버퍼 (Sonoryta::Core) — 스트리밍 디코더 → 오디오 스레드,
// 캡처 장치 → 녹음 스레드 같은 경로. 프레임 단위 (엇갈린 f32), 용량은 생성 때 정한다 (그 뒤 할당 없음).
//
// 스레드 안전: write* 는 한 스레드만, read* 는 다른 한 스레드만. available* 는 어느 쪽에서나 (근삿값).
// 실시간 안전: write · read · peek · skip 은 할당 · 잠금 없음.
//
// Axiontela::threading::SpscQueue 는 컴파일 시간 크기 · 원소 단위라 PCM 블록 복사에 맞지 않아 따로 둔다.

#include <atomic>
#include <vector>

#include <sonoryta/core/Types.hpp>

namespace sonoryta {

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // 캐시 라인 정렬로 생기는 채움은 의도한 것 (false sharing 방지)
#endif

class AudioRingBuffer {
public:
    AudioRingBuffer(u16 channels, u32 capacityFrames);

    AudioRingBuffer(const AudioRingBuffer&) = delete;
    AudioRingBuffer& operator=(const AudioRingBuffer&) = delete;

    [[nodiscard]] u16 channels() const noexcept { return m_channels; }
    [[nodiscard]] u32 capacity() const noexcept { return m_capacity; }
    [[nodiscard]] u32 availableRead() const noexcept;
    [[nodiscard]] u32 availableWrite() const noexcept;

    // 쓴 프레임 수 (자리가 모자라면 일부만)
    u32 write(const f32* interleaved, u32 frames) noexcept;
    // 0 을 쓴다
    u32 writeSilence(u32 frames) noexcept;
    // 읽은 프레임 수 (모자라면 일부만 — 나머지를 0 으로 채우지는 않는다)
    u32 read(f32* interleaved, u32 frames) noexcept;
    // 읽되 소비하지 않는다
    u32 peek(f32* interleaved, u32 frames) const noexcept;
    u32 skip(u32 frames) noexcept;

    // 소비자 쪽에서 비운다 (생산자가 동시에 쓰면 그 일부는 남을 수 있다)
    void clear() noexcept;

    // 누적: 넘쳐서 못 쓴 프레임 · 모자라서 못 읽은 프레임 (write/read 가 요청보다 적었던 양)
    [[nodiscard]] u64 overflowFrames() const noexcept { return m_overflow.load(std::memory_order_relaxed); }
    [[nodiscard]] u64 underrunFrames() const noexcept { return m_underrun.load(std::memory_order_relaxed); }

private:
    void copyOut(u64 from, f32* out, u32 frames) const noexcept;

    u16 m_channels;
    u32 m_capacity;
    std::vector<f32> m_data;
    alignas(64) std::atomic<u64> m_writePos{0}; // 생산자
    alignas(64) std::atomic<u64> m_readPos{0};  // 소비자
    alignas(64) std::atomic<u64> m_overflow{0};
    std::atomic<u64> m_underrun{0};
    static_assert(std::atomic<u64>::is_always_lock_free, "AudioRingBuffer requires lock-free 64-bit atomics");
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

} // namespace sonoryta
