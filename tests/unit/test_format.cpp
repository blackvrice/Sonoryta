// 형식 · 채널 배치 · 채널 행렬
#include <doctest/doctest.h>

#include <vector>

#include <sonoryta/buffer/ChannelMixer.hpp>
#include <sonoryta/format/AudioFormat.hpp>

using namespace sonoryta;

TEST_CASE("format: sample sizes and names") {
    CHECK(bytesPerSample(SampleFormat::U8) == 1);
    CHECK(bytesPerSample(SampleFormat::S16) == 2);
    CHECK(bytesPerSample(SampleFormat::S24) == 3);
    CHECK(bytesPerSample(SampleFormat::S32) == 4);
    CHECK(bytesPerSample(SampleFormat::F32) == 4);
    CHECK(bytesPerSample(SampleFormat::F64) == 8);
    CHECK(bytesPerSample(SampleFormat::Unknown) == 0);
    CHECK(sampleFormatName(SampleFormat::S24) == "s24");
    AudioFormat f{48000, ChannelLayout::stereo(), SampleFormat::S24};
    CHECK(f.bytesPerFrame() == 6);
}

TEST_CASE("format: validate rejects out-of-range values") {
    CHECK(AudioFormat{48000, ChannelLayout::stereo(), SampleFormat::F32}.validate());
    for (u32 rate : {8000u, 16000u, 22050u, 32000u, 44100u, 48000u, 88200u, 96000u, 192000u}) {
        CHECK(AudioFormat{rate, ChannelLayout::stereo(), SampleFormat::S16}.validate());
    }
    CHECK_FALSE(AudioFormat{0, ChannelLayout::stereo(), SampleFormat::F32}.validate());
    CHECK_FALSE(AudioFormat{48000, ChannelLayout::custom(0), SampleFormat::F32}.validate());
    CHECK_FALSE(AudioFormat{48000, ChannelLayout::custom(33), SampleFormat::F32}.validate());
    const auto r = AudioFormat{48000, ChannelLayout::stereo(), SampleFormat::Unknown}.validate();
    REQUIRE_FALSE(r);
    CHECK(r.error().code == ErrorCode::InvalidArgument);
}

TEST_CASE("layout: standard layouts have positions and names") {
    CHECK(ChannelLayout::surround51().channels == 6);
    CHECK(ChannelLayout::surround51().hasPositions());
    CHECK(ChannelLayout::surround71().name() == "7.1");
    CHECK(ChannelLayout::defaultFor(2) == ChannelLayout::stereo());
    CHECK(ChannelLayout::defaultFor(5).name() == "5ch (custom)");
    const auto l = ChannelLayout::surround51();
    CHECK(l.speakerAt(0) == kFrontLeft);
    CHECK(l.speakerAt(2) == kFrontCenter);
    CHECK(l.speakerAt(3) == kLowFrequency);
    CHECK(l.speakerAt(5) == kSideRight);
    CHECK(l.indexOf(kSideLeft) == 4);
    CHECK(l.indexOf(kBackLeft) == -1);
    CHECK(ChannelLayout::fromMask(2, kFrontLeft | kFrontRight | kFrontCenter).hasPositions() == false);
}

TEST_CASE("channel matrix: mono to stereo copies at unity, stereo to mono averages") {
    auto up = ChannelMatrix::create(ChannelLayout::mono(), ChannelLayout::stereo());
    REQUIRE(up);
    CHECK(up->gain(0, 0) == 1.f);
    CHECK(up->gain(1, 0) == 1.f);
    auto down = ChannelMatrix::create(ChannelLayout::stereo(), ChannelLayout::mono());
    REQUIRE(down);
    const std::vector<f32> in = {1.f, 0.f, 0.f, 1.f};
    std::vector<f32> out(2);
    down->apply(in.data(), out.data(), 2);
    CHECK(out[0] == doctest::Approx(0.5f));
    CHECK(out[1] == doctest::Approx(0.5f));
}

TEST_CASE("channel matrix: 5.1 to stereo follows ITU downmix and drops LFE") {
    auto m = ChannelMatrix::create(ChannelLayout::surround51(), ChannelLayout::stereo());
    REQUIRE(m);
    CHECK(m->gain(0, 0) == 1.f);                              // FL → L
    CHECK(m->gain(1, 1) == 1.f);                              // FR → R
    CHECK(m->gain(0, 2) == doctest::Approx(0.70710678f));     // C → L
    CHECK(m->gain(1, 2) == doctest::Approx(0.70710678f));     // C → R
    CHECK(m->gain(0, 3) == 0.f);                              // LFE
    CHECK(m->gain(0, 4) == doctest::Approx(0.70710678f));     // SL → L
    CHECK(m->gain(1, 4) == 0.f);
    CHECK(m->gain(1, 5) == doctest::Approx(0.70710678f));     // SR → R
}

TEST_CASE("channel matrix: identity, custom index mapping and validation") {
    auto id = ChannelMatrix::create(ChannelLayout::surround71(), ChannelLayout::surround71());
    REQUIRE(id);
    CHECK(id->isIdentity());
    auto custom = ChannelMatrix::create(ChannelLayout::custom(3), ChannelLayout::custom(2));
    REQUIRE(custom);
    CHECK(custom->gain(0, 0) == 1.f);
    CHECK(custom->gain(1, 1) == 1.f);
    CHECK(custom->gain(1, 2) == 0.f);
    CHECK_FALSE(ChannelMatrix::create(ChannelLayout::custom(0), ChannelLayout::stereo()));
    CHECK_FALSE(ChannelMatrix::custom(2, 2, {1.f}));
    auto quadToStereo = ChannelMatrix::create(ChannelLayout::quad(), ChannelLayout::stereo());
    REQUIRE(quadToStereo);
    CHECK(quadToStereo->gain(0, 2) == doctest::Approx(0.70710678f)); // BL → L
}
