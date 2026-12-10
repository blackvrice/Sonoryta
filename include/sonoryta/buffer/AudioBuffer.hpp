#pragma once
// PCM 버퍼 (Sonoryta::Core).
//
//   InterleavedView<T>  엇갈린 표본 (L R L R …) 을 가리키는 복사 없는 뷰 (Zero-Copy Buffer View)
//   PlanarView<T>       채널마다 따로인 배열을 가리키는 뷰
//   AudioBuffer         소유하는 f32 버퍼 — 엇갈림 또는 평면 (생성 때 정한다)
//   AudioBufferPool     같은 크기의 AudioBuffer 를 미리 만들어 두고 빌려준다 (할당 없는 acquire/release)
//
// 뷰는 소유하지 않는다 — 가리키는 메모리보다 오래 살면 안 된다. 실시간 안전: 뷰 · 버퍼의 접근은 할당 없음.
// AudioBuffer 의 생성 · resize 는 할당한다 (실시간 밖에서).

#include <memory>
#include <span>
#include <vector>

#include <sonoryta/core/Types.hpp>

namespace sonoryta {

template <class T>
class InterleavedView {
public:
    constexpr InterleavedView() noexcept = default;
    constexpr InterleavedView(T* data, u32 frames, u16 channels) noexcept
        : m_data(data), m_frames(frames), m_channels(channels) {}

    [[nodiscard]] constexpr T* data() const noexcept { return m_data; }
    [[nodiscard]] constexpr u32 frames() const noexcept { return m_frames; }
    [[nodiscard]] constexpr u16 channels() const noexcept { return m_channels; }
    [[nodiscard]] constexpr usize samples() const noexcept { return static_cast<usize>(m_frames) * m_channels; }
    [[nodiscard]] constexpr bool empty() const noexcept { return m_frames == 0 || m_channels == 0; }
    [[nodiscard]] constexpr T& at(u32 frame, u16 channel) const noexcept {
        return m_data[static_cast<usize>(frame) * m_channels + channel];
    }
    [[nodiscard]] constexpr std::span<T> frame(u32 index) const noexcept {
        return {m_data + static_cast<usize>(index) * m_channels, m_channels};
    }
    [[nodiscard]] constexpr std::span<T> span() const noexcept { return {m_data, samples()}; }
    // [offset, offset + count) 프레임 (범위를 넘으면 잘린다)
    [[nodiscard]] constexpr InterleavedView sub(u32 offset, u32 count) const noexcept {
        if (offset >= m_frames) {
            return {m_data, 0, m_channels};
        }
        const u32 n = count < m_frames - offset ? count : m_frames - offset;
        return {m_data + static_cast<usize>(offset) * m_channels, n, m_channels};
    }
    constexpr operator InterleavedView<const T>() const noexcept { return {m_data, m_frames, m_channels}; }

private:
    T* m_data = nullptr;
    u32 m_frames = 0;
    u16 m_channels = 0;
};

template <class T>
class PlanarView {
public:
    constexpr PlanarView() noexcept = default;
    constexpr PlanarView(T* const* channelData, u32 frames, u16 channels) noexcept
        : m_ptrs(channelData), m_frames(frames), m_channels(channels) {}

    [[nodiscard]] constexpr u32 frames() const noexcept { return m_frames; }
    [[nodiscard]] constexpr u16 channels() const noexcept { return m_channels; }
    [[nodiscard]] constexpr std::span<T> channel(u16 c) const noexcept { return {m_ptrs[c], m_frames}; }
    [[nodiscard]] constexpr T* const* pointers() const noexcept { return m_ptrs; }

private:
    T* const* m_ptrs = nullptr;
    u32 m_frames = 0;
    u16 m_channels = 0;
};

enum class BufferLayout : u8 { Interleaved, Planar };

class AudioBuffer {
public:
    AudioBuffer() = default;
    AudioBuffer(u16 channels, u32 frames, BufferLayout layout = BufferLayout::Interleaved);

    AudioBuffer(const AudioBuffer& other);
    AudioBuffer& operator=(const AudioBuffer& other);
    AudioBuffer(AudioBuffer&&) noexcept = default;
    AudioBuffer& operator=(AudioBuffer&&) noexcept = default;

    [[nodiscard]] u16 channels() const noexcept { return m_channels; }
    [[nodiscard]] u32 frames() const noexcept { return m_frames; }
    [[nodiscard]] BufferLayout layout() const noexcept { return m_layout; }
    [[nodiscard]] bool empty() const noexcept { return m_frames == 0 || m_channels == 0; }

    // 엇갈림 배치에서만 유효 (평면이면 빈 뷰)
    [[nodiscard]] InterleavedView<f32> interleaved() noexcept;
    [[nodiscard]] InterleavedView<const f32> interleaved() const noexcept;
    // 평면 배치에서만 유효 (엇갈림이면 빈 뷰)
    [[nodiscard]] PlanarView<f32> planar() noexcept;
    // 평면: 그 채널의 연속 표본. 엇갈림: 빈 span
    [[nodiscard]] std::span<f32> channel(u16 c) noexcept;
    // 모든 표본 (배치 그대로)
    [[nodiscard]] std::span<f32> samples() noexcept { return m_data; }
    [[nodiscard]] std::span<const f32> samples() const noexcept { return m_data; }

    void clear() noexcept;
    // 내용은 버린다 (0)
    void resize(u16 channels, u32 frames);

private:
    void rebuildPointers();

    std::vector<f32> m_data;
    std::vector<f32*> m_ptrs; // 평면 채널 시작
    u16 m_channels = 0;
    u32 m_frames = 0;
    BufferLayout m_layout = BufferLayout::Interleaved;
};

// 같은 크기 버퍼의 고정 풀. acquire/release 는 할당 · 잠금 없음 — 단, 한 스레드에서만 (스레드 안전하지 않다).
class AudioBufferPool {
public:
    AudioBufferPool(usize count, u16 channels, u32 frames, BufferLayout layout = BufferLayout::Interleaved);

    // 남은 것이 없으면 nullptr
    [[nodiscard]] AudioBuffer* acquire() noexcept;
    void release(AudioBuffer* buffer) noexcept;
    [[nodiscard]] usize available() const noexcept { return m_free.size(); }
    [[nodiscard]] usize capacity() const noexcept { return m_buffers.size(); }

private:
    std::vector<std::unique_ptr<AudioBuffer>> m_buffers;
    std::vector<AudioBuffer*> m_free; // 용량은 미리 잡는다
};

} // namespace sonoryta
