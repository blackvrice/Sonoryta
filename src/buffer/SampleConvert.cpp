#include "sonoryta/buffer/SampleConvert.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace sonoryta {
namespace {

u32 readU(const u8* p, u32 bytes, Endian e) noexcept {
    u32 v = 0;
    if (e == Endian::Little) {
        for (u32 i = 0; i < bytes; ++i) {
            v |= static_cast<u32>(p[i]) << (8 * i);
        }
    } else {
        for (u32 i = 0; i < bytes; ++i) {
            v = (v << 8) | p[i];
        }
    }
    return v;
}

void writeU(u8* p, u32 v, u32 bytes, Endian e) noexcept {
    if (e == Endian::Little) {
        for (u32 i = 0; i < bytes; ++i) {
            p[i] = static_cast<u8>(v >> (8 * i));
        }
    } else {
        for (u32 i = 0; i < bytes; ++i) {
            p[bytes - 1 - i] = static_cast<u8>(v >> (8 * i));
        }
    }
}

u64 readU64(const u8* p, Endian e) noexcept {
    u64 v = 0;
    for (u32 i = 0; i < 8; ++i) {
        const u32 idx = e == Endian::Little ? i : 7 - i;
        v |= static_cast<u64>(p[idx]) << (8 * i);
    }
    return v;
}

void writeU64(u8* p, u64 v, Endian e) noexcept {
    for (u32 i = 0; i < 8; ++i) {
        const u32 idx = e == Endian::Little ? i : 7 - i;
        p[idx] = static_cast<u8>(v >> (8 * i));
    }
}

// x ∈ f32 → 정수 [−2^(bits−1), 2^(bits−1) − 1]
i64 quantize(f32 x, u32 bits) noexcept {
    const f64 scale = static_cast<f64>(1ull << (bits - 1));
    if (x != x) {
        return 0;
    }
    const f64 c = std::clamp(static_cast<f64>(x), -1.0, 1.0);
    const i64 maxV = static_cast<i64>(scale) - 1;
    const i64 v = std::llround(c * scale);
    return std::clamp<i64>(v, -static_cast<i64>(scale), maxV);
}

} // namespace

void convertToF32(const void* src, SampleFormat fmt, Endian endian, f32* dst, usize samples) noexcept {
    const auto* p = static_cast<const u8*>(src);
    switch (fmt) {
    case SampleFormat::U8:
        for (usize i = 0; i < samples; ++i) {
            dst[i] = (static_cast<f32>(p[i]) - 128.f) / 128.f;
        }
        return;
    case SampleFormat::S16:
        for (usize i = 0; i < samples; ++i) {
            dst[i] = static_cast<f32>(static_cast<i16>(readU(p + i * 2, 2, endian))) / 32768.f;
        }
        return;
    case SampleFormat::S24:
        for (usize i = 0; i < samples; ++i) {
            u32 u = readU(p + i * 3, 3, endian);
            i32 v = static_cast<i32>(u);
            if ((u & 0x80'0000u) != 0) {
                v -= 0x100'0000; // 부호 확장
            }
            dst[i] = static_cast<f32>(v) / 8388608.f;
        }
        return;
    case SampleFormat::S32:
        for (usize i = 0; i < samples; ++i) {
            dst[i] = static_cast<f32>(static_cast<f64>(static_cast<i32>(readU(p + i * 4, 4, endian))) / 2147483648.0);
        }
        return;
    case SampleFormat::F32:
        if (endian == nativeEndian() && endian == Endian::Little) {
            std::memcpy(dst, p, samples * 4);
            return;
        }
        for (usize i = 0; i < samples; ++i) {
            dst[i] = std::bit_cast<f32>(readU(p + i * 4, 4, endian));
        }
        return;
    case SampleFormat::F64:
        for (usize i = 0; i < samples; ++i) {
            dst[i] = static_cast<f32>(std::bit_cast<f64>(readU64(p + i * 8, endian)));
        }
        return;
    case SampleFormat::Unknown:
        break;
    }
    std::fill(dst, dst + samples, 0.f);
}

void convertFromF32(const f32* src, SampleFormat fmt, Endian endian, void* dst, usize samples) noexcept {
    auto* p = static_cast<u8*>(dst);
    switch (fmt) {
    case SampleFormat::U8:
        for (usize i = 0; i < samples; ++i) {
            p[i] = static_cast<u8>(quantize(src[i], 8) + 128);
        }
        return;
    case SampleFormat::S16:
        for (usize i = 0; i < samples; ++i) {
            writeU(p + i * 2, static_cast<u32>(quantize(src[i], 16)), 2, endian);
        }
        return;
    case SampleFormat::S24:
        for (usize i = 0; i < samples; ++i) {
            writeU(p + i * 3, static_cast<u32>(quantize(src[i], 24)), 3, endian);
        }
        return;
    case SampleFormat::S32:
        for (usize i = 0; i < samples; ++i) {
            writeU(p + i * 4, static_cast<u32>(quantize(src[i], 32)), 4, endian);
        }
        return;
    case SampleFormat::F32:
        if (endian == nativeEndian() && endian == Endian::Little) {
            std::memcpy(p, src, samples * 4);
            return;
        }
        for (usize i = 0; i < samples; ++i) {
            writeU(p + i * 4, std::bit_cast<u32>(src[i]), 4, endian);
        }
        return;
    case SampleFormat::F64:
        for (usize i = 0; i < samples; ++i) {
            writeU64(p + i * 8, std::bit_cast<u64>(static_cast<f64>(src[i])), endian);
        }
        return;
    case SampleFormat::Unknown:
        break;
    }
}

void convertSamples(const void* src, SampleFormat srcFmt, Endian srcEndian, void* dst, SampleFormat dstFmt,
                    Endian dstEndian, usize samples) noexcept {
    constexpr usize kChunk = 256;
    f32 tmp[kChunk];
    const auto* s = static_cast<const u8*>(src);
    auto* d = static_cast<u8*>(dst);
    const usize sb = bytesPerSample(srcFmt);
    const usize db = bytesPerSample(dstFmt);
    for (usize at = 0; at < samples; at += kChunk) {
        const usize n = std::min(kChunk, samples - at);
        convertToF32(s + at * sb, srcFmt, srcEndian, tmp, n);
        convertFromF32(tmp, dstFmt, dstEndian, d + at * db, n);
    }
}

void interleave(const f32* const* planar, u16 channels, u32 frames, f32* out) noexcept {
    for (u32 f = 0; f < frames; ++f) {
        for (u16 c = 0; c < channels; ++c) {
            out[static_cast<usize>(f) * channels + c] = planar[c][f];
        }
    }
}

void deinterleave(const f32* interleaved, u16 channels, u32 frames, f32* const* out) noexcept {
    for (u32 f = 0; f < frames; ++f) {
        for (u16 c = 0; c < channels; ++c) {
            out[c][f] = interleaved[static_cast<usize>(f) * channels + c];
        }
    }
}

void swapEndianInPlace(void* data, u32 bytesPerSample, usize samples) noexcept {
    if (bytesPerSample <= 1) {
        return;
    }
    auto* p = static_cast<u8*>(data);
    for (usize i = 0; i < samples; ++i) {
        std::reverse(p + i * bytesPerSample, p + (i + 1) * bytesPerSample);
    }
}

} // namespace sonoryta
