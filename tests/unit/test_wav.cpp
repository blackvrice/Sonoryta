// WAV 코덱 — Sandbox foundation/audio/WavDecoder 시험의 경우를 옮기고 넓혔다 (같은 입력 → 같은 값).
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

#include <sonoryta/codec/Codec.hpp>
#include <sonoryta/codec/Wav.hpp>
#include <sonoryta/dsp/Oscillator.hpp>

using namespace sonoryta;
namespace fs = std::filesystem;

namespace {

void put16(std::vector<u8>& b, u16 v) {
    b.push_back(static_cast<u8>(v));
    b.push_back(static_cast<u8>(v >> 8));
}
void put32(std::vector<u8>& b, u32 v) {
    for (int i = 0; i < 4; ++i) {
        b.push_back(static_cast<u8>(v >> (8 * i)));
    }
}
void tag(std::vector<u8>& b, const char* t) {
    b.insert(b.end(), t, t + 4);
}

// Sandbox test_audio_output.cpp 의 wav() 와 같은 모양
std::vector<u8> wav(u16 format, u16 channels, u32 rate, u16 bits, const std::vector<u8>& data, bool extensible = false,
                    bool oddChunk = false, u32 dataSizeOverride = 0) {
    std::vector<u8> b;
    tag(b, "RIFF");
    put32(b, 0); // 디코더는 보지 않는다
    tag(b, "WAVE");
    if (oddChunk) {
        tag(b, "LIST");
        put32(b, 3);
        b.insert(b.end(), {1, 2, 3, 0});
    }
    tag(b, "fmt ");
    put32(b, extensible ? 40 : 16);
    put16(b, extensible ? 0xFFFE : format);
    put16(b, channels);
    put32(b, rate);
    put32(b, rate * channels * (bits / 8));
    put16(b, static_cast<u16>(channels * (bits / 8)));
    put16(b, bits);
    if (extensible) {
        put16(b, 22);
        put16(b, bits);
        put32(b, 0);
        put16(b, format);
        b.insert(b.end(), {0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71});
    }
    tag(b, "data");
    put32(b, dataSizeOverride != 0 ? dataSizeOverride : static_cast<u32>(data.size()));
    b.insert(b.end(), data.begin(), data.end());
    return b;
}

std::vector<u8> s16(std::initializer_list<int> v) {
    std::vector<u8> b;
    for (int x : v) {
        put16(b, static_cast<u16>(static_cast<i16>(x)));
    }
    return b;
}

fs::path tempDir() {
    const auto d = fs::temp_directory_path() / "sonoryta-tests";
    fs::create_directories(d);
    return d;
}

} // namespace

TEST_CASE("wav: decodes 16-bit stereo like the Sandbox decoder") {
    const auto bytes = wav(1, 2, 48000, 16, s16({0, 16384, -32768, 32767}));
    auto r = decodeWav(bytes);
    REQUIRE(r);
    CHECK(r->sampleRate == 48000);
    CHECK(r->channels() == 2);
    CHECK(r->frames() == 2);
    CHECK(r->samples[0] == 0.f);
    CHECK(r->samples[1] == 0.5f);
    CHECK(r->samples[2] == -1.f);
    CHECK(r->samples[3] == doctest::Approx(32767.0 / 32768.0));
}

TEST_CASE("wav: decodes 8, 24 and 32-bit PCM and float") {
    auto r8 = decodeWav(wav(1, 1, 8000, 8, {0, 128, 255}));
    REQUIRE(r8);
    CHECK(r8->samples[0] == -1.f);
    CHECK(r8->samples[1] == 0.f);
    CHECK(r8->samples[2] == doctest::Approx(127.0 / 128.0));

    auto r24 = decodeWav(wav(1, 1, 44100, 24, {0x00, 0x00, 0x80, 0xFF, 0xFF, 0xFF}));
    REQUIRE(r24);
    CHECK(r24->samples[0] == -1.f);
    CHECK(r24->samples[1] == doctest::Approx(-1.0 / 8388608.0));

    std::vector<u8> d32;
    put32(d32, 0x40000000u);
    auto r32 = decodeWav(wav(1, 1, 96000, 32, d32));
    REQUIRE(r32);
    CHECK(r32->samples[0] == 0.5f);

    std::vector<u8> df;
    const f32 fv[] = {0.25f, 3.f, -3.f, std::numeric_limits<f32>::quiet_NaN()};
    for (f32 v : fv) {
        u32 u;
        std::memcpy(&u, &v, 4);
        put32(df, u);
    }
    auto rf = decodeWav(wav(3, 1, 48000, 32, df));
    REQUIRE(rf);
    CHECK(rf->samples[0] == 0.25f);
    CHECK(rf->samples[1] == 1.f); // 자른다 (Sandbox 규칙)
    CHECK(rf->samples[2] == -1.f);
    CHECK(rf->samples[3] == 0.f); // NaN → 0
}

TEST_CASE("wav: extensible, odd chunks and truncated data are accepted") {
    auto ext = decodeWav(wav(1, 2, 48000, 16, s16({1000, -1000}), true));
    REQUIRE(ext);
    CHECK(ext->frames() == 1);
    auto extFloat = decodeWav(wav(3, 1, 48000, 32, {0, 0, 0x80, 0x3F}, true));
    REQUIRE(extFloat);
    CHECK(extFloat->samples[0] == 1.f);
    auto odd = decodeWav(wav(1, 1, 48000, 16, s16({100}), false, true));
    REQUIRE(odd);
    CHECK(odd->frames() == 1);
    // data 덩어리가 1000 바이트라 하지만 실제로는 4 바이트 — 있는 만큼
    auto cut = decodeWav(wav(1, 1, 48000, 16, s16({1, 2}), false, false, 1000));
    REQUIRE(cut);
    CHECK(cut->frames() == 2);
    // 반 프레임은 버린다
    auto half = decodeWav(wav(1, 2, 48000, 16, {1, 0, 2, 0, 3, 0}));
    REQUIRE(half);
    CHECK(half->frames() == 1);
}

TEST_CASE("wav: rejects malformed and unsupported files with specific errors") {
    CHECK(decodeWav(std::vector<u8>{1, 2, 3}).error().code == ErrorCode::ParseError);
    std::vector<u8> notWave = wav(1, 1, 48000, 16, s16({0}));
    std::memcpy(notWave.data() + 8, "AVI ", 4);
    CHECK(decodeWav(notWave).error().code == ErrorCode::ParseError);
    CHECK(decodeWav(wav(2, 1, 48000, 16, s16({0}))).error().code == ErrorCode::Unsupported);   // ADPCM
    CHECK(decodeWav(wav(1, 0, 48000, 16, s16({0}))).error().code == ErrorCode::Unsupported);   // 0 채널
    CHECK(decodeWav(wav(1, 33, 48000, 16, s16({0}))).error().code == ErrorCode::Unsupported);  // 33 채널
    CHECK(decodeWav(wav(1, 1, 500, 16, s16({0}))).error().code == ErrorCode::Unsupported);     // 표본율
    CHECK(decodeWav(wav(1, 1, 48000, 12, s16({0}))).error().code == ErrorCode::Unsupported);   // 12 비트
    CHECK(decodeWav(wav(3, 1, 48000, 16, s16({0}))).error().code == ErrorCode::Unsupported);   // float16
    auto badAlign = wav(1, 2, 48000, 16, s16({0, 0}));
    badAlign[32] = 3; // blockAlign
    CHECK(decodeWav(badAlign).error().code == ErrorCode::ParseError);
    std::vector<u8> noFmt;
    tag(noFmt, "RIFF");
    put32(noFmt, 0);
    tag(noFmt, "WAVE");
    tag(noFmt, "data");
    put32(noFmt, 0);
    CHECK(decodeWav(noFmt).error().code == ErrorCode::ParseError);
    auto noData = wav(1, 1, 48000, 16, {});
    noData.resize(noData.size() - 8);
    CHECK(decodeWav(noData).error().code == ErrorCode::ParseError);
    auto shortFmt = wav(1, 1, 48000, 16, s16({0}), true);
    shortFmt[16] = 18; // fmt 크기 18 (< 40 인데 EXTENSIBLE)
    CHECK_FALSE(decodeWav(shortFmt));
    std::vector<u8> rf64 = wav(1, 1, 48000, 16, s16({0}));
    std::memcpy(rf64.data(), "RF64", 4);
    const auto rfErr = defaultCodecs().openMemory(rf64);
    REQUIRE_FALSE(rfErr);
    CHECK(rfErr.error().code == ErrorCode::Unsupported);
}

TEST_CASE("wav: huge declared chunk sizes do not overflow") {
    auto b = wav(1, 1, 48000, 16, s16({5, 6}), false, false, 0xFFFFFFFFu);
    auto r = decodeWav(b);
    REQUIRE(r);
    CHECK(r->frames() == 2);
    // 모르는 덩어리가 파일 끝을 넘는 크기
    std::vector<u8> c;
    tag(c, "RIFF");
    put32(c, 0);
    tag(c, "WAVE");
    tag(c, "junk");
    put32(c, 0xFFFFFFF0u);
    CHECK_FALSE(decodeWav(c));
}

TEST_CASE("wav: encode then decode round-trips every sample format") {
    dsp::Oscillator osc(dsp::Waveform::Sine, 48000.0, 440.0, 0.9f);
    std::vector<f32> src(2 * 1000);
    osc.fillInterleaved(src.data(), 1000, 2);
    struct Case {
        SampleFormat fmt;
        f32 tolerance;
    };
    const Case cases[] = {{SampleFormat::U8, 1.f / 127.f},         {SampleFormat::S16, 1.f / 32767.f},
                          {SampleFormat::S24, 1.f / 8388607.f},    {SampleFormat::S32, 1e-7f},
                          {SampleFormat::F32, 0.f},                {SampleFormat::F64, 0.f}};
    for (const auto& c : cases) {
        auto bytes = encodeWav(InterleavedView<const f32>(src.data(), 1000, 2), 48000, ChannelLayout::stereo(), c.fmt);
        REQUIRE(bytes);
        auto back = decodeWav(*bytes);
        REQUIRE(back);
        CHECK(back->sampleRate == 48000);
        CHECK(back->frames() == 1000);
        f32 maxErr = 0.f;
        for (usize i = 0; i < src.size(); ++i) {
            maxErr = std::max(maxErr, std::fabs(back->samples[i] - src[i]));
        }
        CHECK(maxErr <= c.tolerance);
    }
}

TEST_CASE("wav: multichannel layout survives encode and decode") {
    std::vector<f32> src(6 * 10, 0.f);
    for (usize i = 0; i < src.size(); ++i) {
        src[i] = static_cast<f32>(i % 6) / 10.f;
    }
    auto bytes = encodeWav(InterleavedView<const f32>(src.data(), 10, 6), 48000, ChannelLayout::surround51(),
                           SampleFormat::S24);
    REQUIRE(bytes);
    auto back = decodeWav(*bytes);
    REQUIRE(back);
    CHECK(back->layout == ChannelLayout::surround51());
    CHECK(back->samples[5] == doctest::Approx(0.5f).epsilon(1e-6));
    CHECK_FALSE(encodeWav(InterleavedView<const f32>(src.data(), 10, 6), 48000, ChannelLayout::stereo(),
                          SampleFormat::S16)); // 채널 수 불일치
    CHECK_FALSE(encodeWav(InterleavedView<const f32>(src.data(), 10, 6), 48000, ChannelLayout::surround51(),
                          SampleFormat::Unknown));
}

TEST_CASE("wav: LIST/INFO metadata is read") {
    auto b = wav(1, 1, 48000, 16, s16({0}));
    std::vector<u8> list;
    tag(list, "LIST");
    put32(list, 4 + 8 + 6 + 8 + 4);
    tag(list, "INFO");
    tag(list, "INAM");
    put32(list, 6);
    list.insert(list.end(), {'H', 'e', 'l', 'l', 'o', 0});
    tag(list, "IART");
    put32(list, 3);
    list.insert(list.end(), {'S', 'o', 'n', 0});
    b.insert(b.end(), list.begin(), list.end());
    auto dec = defaultCodecs().openMemory(b);
    REQUIRE(dec);
    const auto& md = (*dec)->info().metadata;
    REQUIRE(md.size() == 2);
    CHECK(md[0].first == "title");
    CHECK(md[0].second == "Hello");
    CHECK(md[1].second == "Son");
}

TEST_CASE("wav decoder: streaming reads, seeks and reports info") {
    std::vector<f32> src(3000);
    for (usize i = 0; i < src.size(); ++i) {
        src[i] = static_cast<f32>(i) / 4096.f;
    }
    auto bytes = encodeWav(InterleavedView<const f32>(src.data(), 3000, 1), 22050, ChannelLayout::mono(),
                           SampleFormat::F32);
    REQUIRE(bytes);
    auto dec = defaultCodecs().openMemory(*bytes);
    REQUIRE(dec);
    auto& d = **dec;
    CHECK(d.info().frames == 3000);
    CHECK(d.info().codec == "ieee-float");
    CHECK(d.info().container == ContainerFormat::Wav);
    CHECK(d.info().bitrate == 22050 * 32);
    CHECK(d.info().seconds() == doctest::Approx(3000.0 / 22050.0));
    std::vector<f32> buf(5000);
    auto n = d.read(buf.data(), 1000);
    REQUIRE(n);
    CHECK(*n == 1000);
    CHECK(buf[999] == src[999]);
    REQUIRE(d.seek(2990));
    n = d.read(buf.data(), 100);
    REQUIRE(n);
    CHECK(*n == 10);
    CHECK(buf[0] == src[2990]);
    n = d.read(buf.data(), 100);
    CHECK(*n == 0);
    CHECK_FALSE(d.seek(3001));
}

TEST_CASE("wav: file writer and file decoder round trip") {
    const auto path = tempDir() / "writer.wav";
    {
        auto w = createWavFileWriter(path, AudioFormat{44100, ChannelLayout::stereo(), SampleFormat::S16});
        REQUIRE(w);
        std::vector<f32> block(2 * 441, 0.25f);
        for (int i = 0; i < 10; ++i) {
            REQUIRE((*w)->write(block.data(), 441));
        }
        CHECK((*w)->framesWritten() == 4410);
        REQUIRE((*w)->finish());
        REQUIRE((*w)->finish()); // 두 번
        CHECK_FALSE((*w)->write(block.data(), 1));
    }
    auto r = decodeFile(path);
    REQUIRE(r);
    CHECK(r->frames() == 4410);
    CHECK(r->samples[100] == doctest::Approx(0.25f).epsilon(1e-4));
    // 소멸자가 finish 한다
    const auto path2 = tempDir() / "writer2.wav";
    {
        auto w = defaultCodecs().createEncoder(".WAV", path2, AudioFormat{8000, ChannelLayout::mono(), SampleFormat::U8});
        REQUIRE(w);
        const f32 one[3] = {0.f, 0.5f, -0.5f};
        REQUIRE((*w)->write(one, 3));
    }
    auto r2 = decodeFile(path2);
    REQUIRE(r2);
    CHECK(r2->frames() == 3);
    CHECK_FALSE(decodeFile(tempDir() / "does-not-exist.wav"));
    CHECK_FALSE(createWavFileWriter(path2, AudioFormat{8000, ChannelLayout::mono(), SampleFormat::Unknown}));
}

TEST_CASE("codec registry: detects other containers and reports them as unsupported") {
    const std::vector<u8> flac = {'f', 'L', 'a', 'C', 0, 0, 0, 34};
    const std::vector<u8> ogg = {'O', 'g', 'g', 'S', 0, 2};
    const std::vector<u8> mp3 = {'I', 'D', '3', 4, 0, 0};
    const std::vector<u8> mp3Sync = {0xFF, 0xFB, 0x90, 0x00};
    const std::vector<u8> aiff = {'F', 'O', 'R', 'M', 0, 0, 0, 0, 'A', 'I', 'F', 'F'};
    CHECK(detectContainer(flac) == ContainerFormat::Flac);
    CHECK(detectContainer(ogg) == ContainerFormat::Ogg);
    CHECK(detectContainer(mp3) == ContainerFormat::Mp3);
    CHECK(detectContainer(mp3Sync) == ContainerFormat::Mp3);
    CHECK(detectContainer(aiff) == ContainerFormat::Aiff);
    auto r = defaultCodecs().openMemory(flac);
    REQUIRE_FALSE(r);
    CHECK(r.error().code == ErrorCode::Unsupported);
    CHECK(r.error().message.find("FLAC") != std::string::npos);
    CHECK(defaultCodecs().openMemory(std::vector<u8>{1, 2, 3, 4}).error().code == ErrorCode::Unsupported);
}

TEST_CASE("codec registry: user decoders are registered and take precedence") {
    CodecRegistry reg = CodecRegistry::withBuiltins();
    int opened = 0;
    REQUIRE(reg.registerDecoder({"fake-wav", [](std::span<const u8> h) { return probeWav(h); },
                                 [&](std::unique_ptr<ByteSource> s) {
                                     ++opened;
                                     return openWavDecoder(std::move(s));
                                 }}));
    CHECK(reg.registerDecoder({"fake-wav", [](auto) { return false; }, [](auto) {
                                   return Result<std::unique_ptr<AudioDecoder>>(
                                       makeError(ErrorCode::Unknown, "x"));
                               }})
              .error()
              .code == ErrorCode::AlreadyExists);
    CHECK_FALSE(reg.registerDecoder({}));
    const auto bytes = wav(1, 1, 48000, 16, s16({1}));
    auto d = reg.openMemory(bytes);
    REQUIRE(d);
    CHECK(opened == 1);
    CHECK(reg.decoderNames().front() == "fake-wav");
    CHECK(CodecRegistry{}.openMemory(bytes).error().code == ErrorCode::Unsupported);
    CHECK_FALSE(reg.createEncoder("flac", "x.flac", {}));
}

TEST_CASE("decode: maxFrames guards whole-file decoding") {
    std::vector<f32> src(1000, 0.f);
    auto bytes = encodeWav(InterleavedView<const f32>(src.data(), 1000, 1), 48000, ChannelLayout::mono());
    REQUIRE(bytes);
    DecodeOptions opt;
    opt.maxFrames = 999;
    auto r = decodeMemory(*bytes, opt);
    REQUIRE_FALSE(r);
    CHECK(r.error().code == ErrorCode::OutOfRange);
    opt.maxFrames = 1000;
    CHECK(decodeMemory(*bytes, opt));
}
