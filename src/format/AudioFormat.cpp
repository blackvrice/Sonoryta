#include "sonoryta/format/AudioFormat.hpp"

#include <bit>
#include <cmath>
#include <format>

namespace sonoryta {

u32 bytesPerSample(SampleFormat f) noexcept {
    switch (f) {
    case SampleFormat::U8:
        return 1;
    case SampleFormat::S16:
        return 2;
    case SampleFormat::S24:
        return 3;
    case SampleFormat::S32:
    case SampleFormat::F32:
        return 4;
    case SampleFormat::F64:
        return 8;
    case SampleFormat::Unknown:
        break;
    }
    return 0;
}

std::string_view sampleFormatName(SampleFormat f) noexcept {
    switch (f) {
    case SampleFormat::U8:
        return "u8";
    case SampleFormat::S16:
        return "s16";
    case SampleFormat::S24:
        return "s24";
    case SampleFormat::S32:
        return "s32";
    case SampleFormat::F32:
        return "f32";
    case SampleFormat::F64:
        return "f64";
    case SampleFormat::Unknown:
        break;
    }
    return "unknown";
}

bool isFloat(SampleFormat f) noexcept {
    return f == SampleFormat::F32 || f == SampleFormat::F64;
}

ChannelLayout ChannelLayout::defaultFor(u16 count) noexcept {
    switch (count) {
    case 1:
        return mono();
    case 2:
        return stereo();
    case 3:
        return surround21();
    case 4:
        return quad();
    case 6:
        return surround51();
    case 8:
        return surround71();
    default:
        return custom(count);
    }
}

ChannelLayout ChannelLayout::fromMask(u16 count, u32 mask) noexcept {
    if (mask != 0 && std::popcount(mask) == count) {
        return {count, mask};
    }
    return custom(count);
}

bool ChannelLayout::hasPositions() const noexcept {
    return mask != 0 && std::popcount(mask) == channels;
}

u32 ChannelLayout::speakerAt(u16 channel) const noexcept {
    if (!hasPositions() || channel >= channels) {
        return 0;
    }
    u32 m = mask;
    for (u16 i = 0; i < channel; ++i) {
        m &= m - 1; // 가장 낮은 비트를 지운다
    }
    return m & (~m + 1);
}

int ChannelLayout::indexOf(u32 speaker) const noexcept {
    if (!hasPositions() || (mask & speaker) == 0 || std::popcount(speaker) != 1) {
        return -1;
    }
    return std::popcount(mask & (speaker - 1));
}

std::string ChannelLayout::name() const {
    if (*this == mono()) {
        return "mono";
    }
    if (*this == stereo()) {
        return "stereo";
    }
    if (*this == surround21()) {
        return "2.1";
    }
    if (*this == quad()) {
        return "quad";
    }
    if (*this == surround51()) {
        return "5.1";
    }
    if (*this == surround71()) {
        return "7.1";
    }
    return hasPositions() ? std::format("{}ch (mask 0x{:X})", channels, mask) : std::format("{}ch (custom)", channels);
}

Result<void> AudioFormat::validate() const {
    if (sampleRate < kMinSampleRate || sampleRate > kMaxSampleRate) {
        return makeError(ErrorCode::InvalidArgument,
                         std::format("sample rate {} out of range {}..{}", sampleRate, kMinSampleRate, kMaxSampleRate));
    }
    if (layout.channels == 0 || layout.channels > kMaxChannels) {
        return makeError(ErrorCode::InvalidArgument,
                         std::format("channel count {} out of range 1..{}", layout.channels, kMaxChannels));
    }
    if (sampleFormat == SampleFormat::Unknown) {
        return makeError(ErrorCode::InvalidArgument, "unknown sample format");
    }
    return {};
}

u64 secondsToFrames(f64 seconds, u32 sampleRate) noexcept {
    if (!(seconds > 0.0) || !std::isfinite(seconds)) {
        return 0;
    }
    return static_cast<u64>(std::llround(seconds * static_cast<f64>(sampleRate)));
}

} // namespace sonoryta
