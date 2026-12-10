#pragma once
// 오디오 데이터 형식 (Sonoryta::Core): 표본 형식 · 채널 배치 · 표본율.
// 내부 DSP · 믹서는 f32 를 쓰고, 장치 · 파일 형식과의 변환은 경계 (codec · backend) 에서 한다.

#include <string>
#include <string_view>

#include <sonoryta/core/Types.hpp>

namespace sonoryta {

enum class SampleFormat : u8 {
    Unknown = 0,
    U8,  // 부호 없는 8 비트 (WAV 8 비트 — 128 이 0)
    S16, // 부호 있는 16 비트
    S24, // 부호 있는 24 비트 (3 바이트로 채움)
    S32, // 부호 있는 32 비트
    F32, // IEEE float 32
    F64, // IEEE float 64
};

[[nodiscard]] u32 bytesPerSample(SampleFormat f) noexcept;
[[nodiscard]] std::string_view sampleFormatName(SampleFormat f) noexcept;
[[nodiscard]] bool isFloat(SampleFormat f) noexcept;

// 스피커 위치 비트 — WAVE_FORMAT_EXTENSIBLE (dwChannelMask) 와 같은 값 · 순서
enum Speaker : u32 {
    kFrontLeft = 0x1,
    kFrontRight = 0x2,
    kFrontCenter = 0x4,
    kLowFrequency = 0x8,
    kBackLeft = 0x10,
    kBackRight = 0x20,
    kFrontLeftOfCenter = 0x40,
    kFrontRightOfCenter = 0x80,
    kBackCenter = 0x100,
    kSideLeft = 0x200,
    kSideRight = 0x400,
    kTopCenter = 0x800,
};

inline constexpr u16 kMaxChannels = 32;
inline constexpr u32 kMinSampleRate = 1'000;
inline constexpr u32 kMaxSampleRate = 768'000;

// 채널 배치. mask 의 비트 수가 channels 와 같으면 각 채널이 그 스피커 (낮은 비트부터) 이고,
// mask == 0 이면 위치 없는 사용자 정의 배치 (채널 번호로만 다룬다).
struct ChannelLayout {
    u16 channels = 0;
    u32 mask = 0;

    [[nodiscard]] static constexpr ChannelLayout mono() noexcept { return {1, kFrontCenter}; }
    [[nodiscard]] static constexpr ChannelLayout stereo() noexcept { return {2, kFrontLeft | kFrontRight}; }
    [[nodiscard]] static constexpr ChannelLayout surround21() noexcept {
        return {3, kFrontLeft | kFrontRight | kLowFrequency};
    }
    [[nodiscard]] static constexpr ChannelLayout quad() noexcept {
        return {4, kFrontLeft | kFrontRight | kBackLeft | kBackRight};
    }
    [[nodiscard]] static constexpr ChannelLayout surround51() noexcept {
        return {6, kFrontLeft | kFrontRight | kFrontCenter | kLowFrequency | kSideLeft | kSideRight};
    }
    [[nodiscard]] static constexpr ChannelLayout surround71() noexcept {
        return {8, kFrontLeft | kFrontRight | kFrontCenter | kLowFrequency | kBackLeft | kBackRight | kSideLeft |
                       kSideRight};
    }
    [[nodiscard]] static constexpr ChannelLayout custom(u16 count) noexcept { return {count, 0}; }
    // 채널 수의 기본 배치 (1 · 2 · 3 · 4 · 6 · 8 — 그 밖은 사용자 정의)
    [[nodiscard]] static ChannelLayout defaultFor(u16 count) noexcept;
    // 마스크와 채널 수 — 비트 수가 다르면 사용자 정의
    [[nodiscard]] static ChannelLayout fromMask(u16 count, u32 mask) noexcept;

    [[nodiscard]] bool hasPositions() const noexcept;
    // channel 번째의 스피커 비트 (위치 없으면 0)
    [[nodiscard]] u32 speakerAt(u16 channel) const noexcept;
    // 그 스피커의 채널 번호 (없으면 -1)
    [[nodiscard]] int indexOf(u32 speaker) const noexcept;
    [[nodiscard]] std::string name() const;

    friend constexpr bool operator==(const ChannelLayout&, const ChannelLayout&) noexcept = default;
};

struct AudioFormat {
    u32 sampleRate = 48'000;
    ChannelLayout layout = ChannelLayout::stereo();
    SampleFormat sampleFormat = SampleFormat::F32;

    [[nodiscard]] u16 channels() const noexcept { return layout.channels; }
    [[nodiscard]] u32 bytesPerFrame() const noexcept { return bytesPerSample(sampleFormat) * layout.channels; }
    // 표본율 · 채널 수 · 표본 형식이 범위 안인가
    [[nodiscard]] Result<void> validate() const;

    friend bool operator==(const AudioFormat&, const AudioFormat&) noexcept = default;
};

// 표본 ↔ 시간
[[nodiscard]] constexpr f64 framesToSeconds(u64 frames, u32 sampleRate) noexcept {
    return sampleRate == 0 ? 0.0 : static_cast<f64>(frames) / static_cast<f64>(sampleRate);
}
[[nodiscard]] u64 secondsToFrames(f64 seconds, u32 sampleRate) noexcept;

} // namespace sonoryta
