#include "sonoryta/buffer/AudioRingBuffer.hpp"

#include <algorithm>
#include <cstring>

namespace sonoryta {

AudioRingBuffer::AudioRingBuffer(u16 channels, u32 capacityFrames)
    : m_channels(channels == 0 ? 1 : channels), m_capacity(capacityFrames == 0 ? 1 : capacityFrames),
      m_data(static_cast<usize>(m_capacity) * m_channels, 0.f) {}

u32 AudioRingBuffer::availableRead() const noexcept {
    const u64 w = m_writePos.load(std::memory_order_acquire);
    const u64 r = m_readPos.load(std::memory_order_acquire);
    return static_cast<u32>(w - r);
}

u32 AudioRingBuffer::availableWrite() const noexcept {
    return m_capacity - availableRead();
}

u32 AudioRingBuffer::write(const f32* interleaved, u32 frames) noexcept {
    const u64 w = m_writePos.load(std::memory_order_relaxed);
    const u64 r = m_readPos.load(std::memory_order_acquire);
    const u32 space = m_capacity - static_cast<u32>(w - r);
    const u32 n = std::min(frames, space);
    if (n < frames) {
        m_overflow.fetch_add(frames - n, std::memory_order_relaxed);
    }
    const u32 start = static_cast<u32>(w % m_capacity);
    const u32 first = std::min(n, m_capacity - start);
    const usize ch = m_channels;
    if (interleaved != nullptr) {
        std::memcpy(m_data.data() + start * ch, interleaved, first * ch * sizeof(f32));
        std::memcpy(m_data.data(), interleaved + first * ch, (n - first) * ch * sizeof(f32));
    } else {
        std::fill_n(m_data.data() + start * ch, first * ch, 0.f);
        std::fill_n(m_data.data(), (n - first) * ch, 0.f);
    }
    m_writePos.store(w + n, std::memory_order_release);
    return n;
}

u32 AudioRingBuffer::writeSilence(u32 frames) noexcept {
    return write(nullptr, frames);
}

void AudioRingBuffer::copyOut(u64 from, f32* out, u32 frames) const noexcept {
    const u32 start = static_cast<u32>(from % m_capacity);
    const u32 first = std::min(frames, m_capacity - start);
    const usize ch = m_channels;
    std::memcpy(out, m_data.data() + start * ch, first * ch * sizeof(f32));
    std::memcpy(out + first * ch, m_data.data(), (frames - first) * ch * sizeof(f32));
}

u32 AudioRingBuffer::read(f32* interleaved, u32 frames) noexcept {
    const u64 r = m_readPos.load(std::memory_order_relaxed);
    const u64 w = m_writePos.load(std::memory_order_acquire);
    const u32 n = std::min(frames, static_cast<u32>(w - r));
    if (n < frames) {
        m_underrun.fetch_add(frames - n, std::memory_order_relaxed);
    }
    copyOut(r, interleaved, n);
    m_readPos.store(r + n, std::memory_order_release);
    return n;
}

u32 AudioRingBuffer::peek(f32* interleaved, u32 frames) const noexcept {
    const u64 r = m_readPos.load(std::memory_order_relaxed);
    const u64 w = m_writePos.load(std::memory_order_acquire);
    const u32 n = std::min(frames, static_cast<u32>(w - r));
    copyOut(r, interleaved, n);
    return n;
}

u32 AudioRingBuffer::skip(u32 frames) noexcept {
    const u64 r = m_readPos.load(std::memory_order_relaxed);
    const u64 w = m_writePos.load(std::memory_order_acquire);
    const u32 n = std::min(frames, static_cast<u32>(w - r));
    m_readPos.store(r + n, std::memory_order_release);
    return n;
}

void AudioRingBuffer::clear() noexcept {
    m_readPos.store(m_writePos.load(std::memory_order_acquire), std::memory_order_release);
}

} // namespace sonoryta
