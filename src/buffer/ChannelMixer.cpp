#include "sonoryta/buffer/ChannelMixer.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>

namespace sonoryta {
namespace {

constexpr f32 kMinus3Db = 0.70710678f;

// 위치 있는 입력 → 스테레오 이득 (L, R)
void stereoGains(u32 speaker, f32& l, f32& r) noexcept {
    l = r = 0.f;
    switch (speaker) {
    case kFrontLeft:
    case kFrontLeftOfCenter:
        l = 1.f;
        break;
    case kFrontRight:
    case kFrontRightOfCenter:
        r = 1.f;
        break;
    case kFrontCenter:
        l = r = kMinus3Db;
        break;
    case kBackLeft:
    case kSideLeft:
        l = kMinus3Db;
        break;
    case kBackRight:
    case kSideRight:
        r = kMinus3Db;
        break;
    case kBackCenter:
    case kTopCenter:
        l = r = 0.5f;
        break;
    default: // LFE 등
        break;
    }
}

} // namespace

Result<ChannelMatrix> ChannelMatrix::custom(u16 inputs, u16 outputs, std::vector<f32> gains) {
    if (inputs == 0 || outputs == 0 || inputs > kMaxChannels || outputs > kMaxChannels ||
        gains.size() != static_cast<usize>(inputs) * outputs) {
        return makeError(ErrorCode::InvalidArgument, "channel matrix size mismatch");
    }
    ChannelMatrix m;
    m.m_in = inputs;
    m.m_out = outputs;
    m.m_gains = std::move(gains);
    return m;
}

Result<ChannelMatrix> ChannelMatrix::create(ChannelLayout from, ChannelLayout to) {
    if (from.channels == 0 || to.channels == 0 || from.channels > kMaxChannels || to.channels > kMaxChannels) {
        return makeError(ErrorCode::InvalidArgument,
                         std::format("channel counts {} → {} out of range", from.channels, to.channels));
    }
    ChannelMatrix m;
    m.m_in = from.channels;
    m.m_out = to.channels;
    m.m_gains.assign(static_cast<usize>(m.m_in) * m.m_out, 0.f);
    auto set = [&](u16 o, u16 i, f32 g) { m.m_gains[static_cast<usize>(o) * m.m_in + i] = g; };

    if (!from.hasPositions() || !to.hasPositions()) {
        if (from.channels == 1 && to.channels >= 2) { // 모노 → 앞 둘
            set(0, 0, 1.f);
            set(1, 0, 1.f);
        } else {
            for (u16 c = 0; c < std::min(from.channels, to.channels); ++c) {
                set(c, c, 1.f);
            }
        }
        return m;
    }
    if (from == to) {
        for (u16 c = 0; c < from.channels; ++c) {
            set(c, c, 1.f);
        }
        return m;
    }
    const int outL = to.indexOf(kFrontLeft);
    const int outR = to.indexOf(kFrontRight);
    const int outC = to.indexOf(kFrontCenter);
    // 출력이 모노 (앞 둘이 없다): 스테레오 다운믹스의 평균
    if (outL < 0 || outR < 0) {
        const int target = outC >= 0 ? outC : 0;
        for (u16 i = 0; i < from.channels; ++i) {
            const u32 sp = from.speakerAt(i);
            if (from.channels == 1) {
                set(static_cast<u16>(target), i, 1.f);
                continue;
            }
            f32 l = 0.f;
            f32 r = 0.f;
            stereoGains(sp, l, r);
            set(static_cast<u16>(target), i, 0.5f * (l + r));
        }
        return m;
    }
    for (u16 i = 0; i < from.channels; ++i) {
        const u32 sp = from.speakerAt(i);
        const int same = to.indexOf(sp);
        if (same >= 0) {
            set(static_cast<u16>(same), i, 1.f);
            continue;
        }
        if (from.channels == 1) { // 모노 (가운데) 인데 출력에 가운데가 없다
            set(static_cast<u16>(outL), i, 1.f);
            set(static_cast<u16>(outR), i, 1.f);
            continue;
        }
        f32 l = 0.f;
        f32 r = 0.f;
        stereoGains(sp, l, r);
        set(static_cast<u16>(outL), i, l);
        set(static_cast<u16>(outR), i, r);
    }
    return m;
}

bool ChannelMatrix::isIdentity() const noexcept {
    if (m_in != m_out) {
        return false;
    }
    for (u16 o = 0; o < m_out; ++o) {
        for (u16 i = 0; i < m_in; ++i) {
            if (gain(o, i) != (o == i ? 1.f : 0.f)) {
                return false;
            }
        }
    }
    return true;
}

void ChannelMatrix::apply(const f32* in, f32* out, u32 frames) const noexcept {
    for (u32 f = 0; f < frames; ++f) {
        const f32* src = in + static_cast<usize>(f) * m_in;
        f32* dst = out + static_cast<usize>(f) * m_out;
        for (u16 o = 0; o < m_out; ++o) {
            const f32* g = m_gains.data() + static_cast<usize>(o) * m_in;
            f32 acc = 0.f;
            for (u16 i = 0; i < m_in; ++i) {
                acc += src[i] * g[i];
            }
            dst[o] = acc;
        }
    }
}

} // namespace sonoryta
