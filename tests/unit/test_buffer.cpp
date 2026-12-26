// 표본 변환 · 버퍼 · 버퍼 풀 · 링 버퍼 (스레드 스트레스 포함)
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <thread>
#include <vector>

#include <sonoryta/buffer/AudioBuffer.hpp>
#include <sonoryta/buffer/AudioRingBuffer.hpp>
#include <sonoryta/buffer/SampleConvert.hpp>

using namespace sonoryta;

TEST_CASE("convert: integer formats round-trip exactly through f32") {
    SUBCASE("s16") {
        std::vector<i16> in;
        for (int v = -32768; v <= 32767; v += 7) {
            in.push_back(static_cast<i16>(v));
        }
        in.push_back(32767);
        std::vector<f32> f(in.size());
        convertToF32(in.data(), SampleFormat::S16, nativeEndian(), f.data(), in.size());
        CHECK(f[0] == -1.f);
        std::vector<i16> out(in.size());
        convertFromF32(f.data(), SampleFormat::S16, nativeEndian(), out.data(), in.size());
        CHECK(out == in);
    }
    SUBCASE("s24 with sign extension") {
        const i32 values[] = {-8388608, -1, 0, 1, 8388607, -4242, 123456};
        std::vector<u8> bytes;
        for (i32 v : values) {
            const u32 u = static_cast<u32>(v);
            bytes.push_back(static_cast<u8>(u));
            bytes.push_back(static_cast<u8>(u >> 8));
            bytes.push_back(static_cast<u8>(u >> 16));
        }
        std::vector<f32> f(7);
        convertToF32(bytes.data(), SampleFormat::S24, Endian::Little, f.data(), 7);
        CHECK(f[0] == -1.f);
        CHECK(f[1] == doctest::Approx(-1.0 / 8388608.0));
        std::vector<u8> back(bytes.size());
        convertFromF32(f.data(), SampleFormat::S24, Endian::Little, back.data(), 7);
        CHECK(back == bytes);
    }
    SUBCASE("s32 and u8") {
        const i32 s32[] = {std::numeric_limits<i32>::min(), -65536, 0, 65536, 2147483520};
        std::vector<f32> f(5);
        convertToF32(s32, SampleFormat::S32, nativeEndian(), f.data(), 5);
        CHECK(f[0] == -1.f);
        const u8 u8s[] = {0, 1, 127, 128, 129, 255};
        std::vector<f32> g(6);
        convertToF32(u8s, SampleFormat::U8, Endian::Little, g.data(), 6);
        CHECK(g[0] == -1.f);
        CHECK(g[3] == 0.f);
        u8 back[6];
        convertFromF32(g.data(), SampleFormat::U8, Endian::Little, back, 6);
        CHECK(std::memcmp(back, u8s, 6) == 0);
    }
}

TEST_CASE("convert: clamps out-of-range and maps NaN to zero") {
    const f32 in[] = {2.f, -2.f, std::numeric_limits<f32>::quiet_NaN(), std::numeric_limits<f32>::infinity(), 1.f};
    i16 out[5];
    convertFromF32(in, SampleFormat::S16, Endian::Little, out, 5);
    CHECK(out[0] == 32767);
    CHECK(out[1] == -32768);
    CHECK(out[2] == 0);
    CHECK(out[3] == 32767);
    CHECK(out[4] == 32767);
}

TEST_CASE("convert: big-endian and f64 round trips") {
    const f32 in[] = {0.5f, -0.25f, 0.125f, -1.f};
    u8 be[16];
    convertFromF32(in, SampleFormat::F32, Endian::Big, be, 4);
    CHECK(be[0] == 0x3F); // 0.5f = 0x3F000000
    f32 back[4];
    convertToF32(be, SampleFormat::F32, Endian::Big, back, 4);
    CHECK(std::memcmp(back, in, sizeof(in)) == 0);
    u8 d[32];
    convertFromF32(in, SampleFormat::F64, Endian::Little, d, 4);
    convertToF32(d, SampleFormat::F64, Endian::Little, back, 4);
    CHECK(std::memcmp(back, in, sizeof(in)) == 0);
    i16 s16be[1] = {};
    const f32 half = 0.5f;
    convertFromF32(&half, SampleFormat::S16, Endian::Big, s16be, 1);
    const auto* b = reinterpret_cast<const u8*>(s16be);
    CHECK(b[0] == 0x40);
    CHECK(b[1] == 0x00);
    swapEndianInPlace(s16be, 2, 1);
    CHECK(b[0] == 0x00);
    // 임의 형식 사이 (s16 → s24)
    const i16 src[2] = {16384, -32768};
    u8 s24[6];
    convertSamples(src, SampleFormat::S16, Endian::Little, s24, SampleFormat::S24, Endian::Little, 2);
    CHECK(s24[2] == 0x40);
    CHECK(s24[5] == 0x80);
}

TEST_CASE("buffer: interleave and deinterleave are inverses") {
    const u16 ch = 3;
    const u32 frames = 5;
    AudioBuffer planar(ch, frames, BufferLayout::Planar);
    for (u16 c = 0; c < ch; ++c) {
        for (u32 f = 0; f < frames; ++f) {
            planar.channel(c)[f] = static_cast<f32>(c * 10 + f);
        }
    }
    std::vector<f32> inter(ch * frames);
    interleave(planar.planar().pointers(), ch, frames, inter.data());
    CHECK(inter[0] == 0.f);
    CHECK(inter[1] == 10.f);
    CHECK(inter[3] == 1.f);
    AudioBuffer back(ch, frames, BufferLayout::Planar);
    deinterleave(inter.data(), ch, frames, back.planar().pointers());
    CHECK(std::equal(back.samples().begin(), back.samples().end(), planar.samples().begin()));
}

TEST_CASE("buffer: views address frames and sub-ranges without copying") {
    AudioBuffer b(2, 8);
    auto v = b.interleaved();
    v.at(3, 1) = 7.f;
    CHECK(b.samples()[7] == 7.f);
    auto sub = v.sub(2, 100);
    CHECK(sub.frames() == 6);
    CHECK(sub.at(1, 1) == 7.f);
    CHECK(v.sub(9, 1).frames() == 0);
    CHECK(b.planar().channels() == 0); // 엇갈림 버퍼의 평면 뷰는 비어 있다
    AudioBuffer copy = b;
    CHECK(copy.interleaved().at(3, 1) == 7.f);
    AudioBuffer p(2, 4, BufferLayout::Planar);
    AudioBuffer pc = p;
    pc.channel(1)[2] = 3.f;
    CHECK(pc.planar().channel(1)[2] == 3.f); // 복사본은 자기 메모리를 가리킨다
    CHECK(p.channel(1)[2] == 0.f);
}

TEST_CASE("buffer pool: acquire and release without allocation, rejects foreign buffers") {
    AudioBufferPool pool(3, 2, 64);
    auto* a = pool.acquire();
    auto* b = pool.acquire();
    auto* c = pool.acquire();
    CHECK(pool.acquire() == nullptr);
    a->samples()[0] = 1.f;
    pool.release(a);
    CHECK(pool.available() == 1);
    pool.release(a); // 두 번
    CHECK(pool.available() == 1);
    AudioBuffer foreign(2, 64);
    pool.release(&foreign);
    CHECK(pool.available() == 1);
    auto* again = pool.acquire();
    CHECK(again->samples()[0] == 0.f); // 돌려받을 때 비운다
    pool.release(b);
    pool.release(c);
    pool.release(again);
    CHECK(pool.available() == 3);
}

TEST_CASE("ring buffer: wraps around and counts overflow and underrun") {
    AudioRingBuffer rb(2, 5);
    const f32 a[] = {1, 1, 2, 2, 3, 3, 4, 4};
    CHECK(rb.write(a, 4) == 4);
    f32 out[8] = {};
    CHECK(rb.read(out, 3) == 3);
    CHECK(out[4] == 3.f);
    const f32 b[] = {5, 5, 6, 6, 7, 7, 8, 8, 9, 9};
    CHECK(rb.write(b, 5) == 4); // 자리 4 — 하나 넘침
    CHECK(rb.overflowFrames() == 1);
    CHECK(rb.availableRead() == 5);
    f32 peekBuf[2];
    CHECK(rb.peek(peekBuf, 1) == 1);
    CHECK(peekBuf[0] == 4.f);
    f32 all[12] = {};
    CHECK(rb.read(all, 6) == 5);
    CHECK(rb.underrunFrames() == 1);
    CHECK(all[0] == 4.f);
    CHECK(all[8] == 8.f);
    CHECK(rb.writeSilence(2) == 2);
    CHECK(rb.skip(1) == 1);
    rb.clear();
    CHECK(rb.availableRead() == 0);
}

TEST_CASE("ring buffer: single producer and consumer threads keep every frame in order") {
    AudioRingBuffer rb(2, 1000);
    constexpr u32 kTotal = 2'000'000;
    std::atomic<bool> ok{true};
    std::thread producer([&] {
        std::vector<f32> chunk(2 * 97);
        u32 next = 0;
        while (next < kTotal) {
            const u32 n = std::min<u32>(97, kTotal - next);
            for (u32 i = 0; i < n; ++i) {
                chunk[2 * i] = static_cast<f32>((next + i) % 16'777'216);
                chunk[2 * i + 1] = -chunk[2 * i];
            }
            u32 written = 0;
            while (written < n) {
                written += rb.write(chunk.data() + 2 * written, n - written);
            }
            next += n;
        }
    });
    std::vector<f32> buf(2 * 131);
    u32 expect = 0;
    while (expect < kTotal) {
        const u32 got = rb.read(buf.data(), 131);
        for (u32 i = 0; i < got; ++i) {
            if (buf[2 * i] != static_cast<f32>(expect % 16'777'216) || buf[2 * i + 1] != -buf[2 * i]) {
                ok = false;
            }
            ++expect;
        }
    }
    producer.join();
    CHECK(ok.load());
    CHECK(rb.availableRead() == 0);
}
