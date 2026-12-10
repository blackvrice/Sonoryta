#include "sonoryta/buffer/AudioBuffer.hpp"

#include <algorithm>

namespace sonoryta {

AudioBuffer::AudioBuffer(u16 channels, u32 frames, BufferLayout layout) : m_layout(layout) {
    resize(channels, frames);
}

AudioBuffer::AudioBuffer(const AudioBuffer& other)
    : m_data(other.m_data), m_channels(other.m_channels), m_frames(other.m_frames), m_layout(other.m_layout) {
    rebuildPointers();
}

AudioBuffer& AudioBuffer::operator=(const AudioBuffer& other) {
    if (this != &other) {
        m_data = other.m_data;
        m_channels = other.m_channels;
        m_frames = other.m_frames;
        m_layout = other.m_layout;
        rebuildPointers();
    }
    return *this;
}

void AudioBuffer::resize(u16 channels, u32 frames) {
    m_channels = channels;
    m_frames = frames;
    m_data.assign(static_cast<usize>(channels) * frames, 0.f);
    rebuildPointers();
}

void AudioBuffer::rebuildPointers() {
    m_ptrs.clear();
    if (m_layout == BufferLayout::Planar) {
        m_ptrs.resize(m_channels);
        for (u16 c = 0; c < m_channels; ++c) {
            m_ptrs[c] = m_data.data() + static_cast<usize>(c) * m_frames;
        }
    }
}

InterleavedView<f32> AudioBuffer::interleaved() noexcept {
    if (m_layout != BufferLayout::Interleaved) {
        return {};
    }
    return {m_data.data(), m_frames, m_channels};
}

InterleavedView<const f32> AudioBuffer::interleaved() const noexcept {
    if (m_layout != BufferLayout::Interleaved) {
        return {};
    }
    return {m_data.data(), m_frames, m_channels};
}

PlanarView<f32> AudioBuffer::planar() noexcept {
    if (m_layout != BufferLayout::Planar) {
        return {};
    }
    return {m_ptrs.data(), m_frames, m_channels};
}

std::span<f32> AudioBuffer::channel(u16 c) noexcept {
    if (m_layout != BufferLayout::Planar || c >= m_channels) {
        return {};
    }
    return {m_ptrs[c], m_frames};
}

void AudioBuffer::clear() noexcept {
    std::fill(m_data.begin(), m_data.end(), 0.f);
}

AudioBufferPool::AudioBufferPool(usize count, u16 channels, u32 frames, BufferLayout layout) {
    m_buffers.reserve(count);
    m_free.reserve(count);
    for (usize i = 0; i < count; ++i) {
        m_buffers.push_back(std::make_unique<AudioBuffer>(channels, frames, layout));
        m_free.push_back(m_buffers.back().get());
    }
}

AudioBuffer* AudioBufferPool::acquire() noexcept {
    if (m_free.empty()) {
        return nullptr;
    }
    AudioBuffer* b = m_free.back();
    m_free.pop_back();
    return b;
}

void AudioBufferPool::release(AudioBuffer* buffer) noexcept {
    if (buffer == nullptr || m_free.size() >= m_buffers.size()) {
        return;
    }
    const bool owned = std::ranges::any_of(m_buffers, [&](const auto& p) { return p.get() == buffer; });
    if (!owned || std::ranges::find(m_free, buffer) != m_free.end()) {
        return; // 이 풀의 것이 아니거나 두 번 돌려줌
    }
    buffer->clear();
    m_free.push_back(buffer); // 용량을 미리 잡아 두어 할당하지 않는다
}

} // namespace sonoryta
