// WAV 디코더 퍼징 — 올바른 WAV 몇 개를 씨앗으로 결정적 무작위 변형 (비트 뒤집기 · 바이트 덮어쓰기 ·
// 자르기 · 덧붙이기 · 청크 크기 조작) 을 만들어 decodeWav · 스트리밍 디코더 · seek 에 넣는다.
// 기준: 충돌 · 예외 · 무한 루프 없음, 성공하면 표본이 유한하고 [-1, 1] 안. libFuzzer 없이도 돈다.
//   사용: sonoryta_wav_fuzz [반복 수 = 20000] [씨앗 = 0x5eed]
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <exception>
#include <vector>

#include <sonoryta/codec/Codec.hpp>
#include <sonoryta/codec/Wav.hpp>

using namespace sonoryta;

namespace {

struct Rng {
    u64 s;
    u64 next() noexcept {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    u32 below(u32 n) noexcept { return n == 0 ? 0 : static_cast<u32>(next() % n); }
};

std::vector<std::vector<u8>> seeds() {
    std::vector<std::vector<u8>> out;
    std::vector<f32> pcm(2 * 300);
    for (usize i = 0; i < pcm.size(); ++i) {
        pcm[i] = std::sin(static_cast<f32>(i) * 0.1f) * 0.8f;
    }
    const SampleFormat formats[] = {SampleFormat::U8, SampleFormat::S16, SampleFormat::S24,
                                    SampleFormat::S32, SampleFormat::F32, SampleFormat::F64};
    for (u16 ch : {u16{1}, u16{2}}) {
        for (SampleFormat f : formats) {
            const InterleavedView<const f32> view(pcm.data(), static_cast<u32>(pcm.size() / ch), ch);
            auto bytes = encodeWav(view, 44100, ch == 1 ? ChannelLayout::mono() : ChannelLayout::stereo(), f);
            if (!bytes) {
                std::fprintf(stderr, "seed encode failed\n");
                std::exit(2);
            }
            out.push_back(std::move(*bytes));
        }
    }
    return out;
}

void putU32(std::vector<u8>& b, usize at, u32 v) {
    if (at + 4 <= b.size()) {
        std::memcpy(b.data() + at, &v, 4);
    }
}

void mutate(std::vector<u8>& b, Rng& r) {
    const u32 count = 1 + r.below(8);
    for (u32 k = 0; k < count && !b.empty(); ++k) {
        switch (r.below(8)) {
        case 0: b[r.below(static_cast<u32>(b.size()))] ^= static_cast<u8>(1u << r.below(8)); break;
        case 1: b[r.below(static_cast<u32>(b.size()))] = static_cast<u8>(r.next()); break;
        case 2: b.resize(r.below(static_cast<u32>(b.size()) + 1)); break;
        case 3: {
            const u32 n = r.below(64);
            for (u32 i = 0; i < n; ++i) {
                b.push_back(static_cast<u8>(r.next()));
            }
            break;
        }
        case 4: { // 머리 (첫 64 바이트) 안의 32 비트 값을 극단값으로 — 크기 · 표본율 · 블록 정렬
            const u32 extremes[] = {0u, 1u, 0x7fffffffu, 0xffffffffu, 0x80000000u, 3u, 0xfffffff0u};
            putU32(b, r.below(std::min<u32>(64, static_cast<u32>(b.size()))), extremes[r.below(7)]);
            break;
        }
        case 5: { // 16 비트 필드 (채널 · 비트 깊이 · 형식 태그)
            const usize at = r.below(std::min<u32>(48, static_cast<u32>(b.size())));
            const u16 vals[] = {0, 1, 3, 7, 8, 12, 24, 33, 64, 0xfffe, 0xffff, 0x0003, 0x0001};
            if (at + 2 <= b.size()) {
                std::memcpy(b.data() + at, &vals[r.below(13)], 2);
            }
            break;
        }
        case 6: { // 청크 삽입 (잘못된 크기 포함)
            const usize at = 12 + r.below(static_cast<u32>(b.size() > 12 ? b.size() - 12 : 1));
            u8 chunk[8] = {'L', 'I', 'S', 'T', 0, 0, 0, 0};
            const u32 sz = r.below(2) ? r.below(32) : static_cast<u32>(r.next());
            std::memcpy(chunk + 4, &sz, 4);
            b.insert(b.begin() + static_cast<std::ptrdiff_t>(std::min(at, b.size())), chunk, chunk + 8);
            break;
        }
        default: { // 구간 복제
            if (b.size() > 8) {
                const u32 from = r.below(static_cast<u32>(b.size()));
                const u32 len = r.below(std::min<u32>(32, static_cast<u32>(b.size()) - from));
                const std::vector<u8> piece(b.begin() + from, b.begin() + from + len);
                const usize at = r.below(static_cast<u32>(b.size()));
                b.insert(b.begin() + static_cast<std::ptrdiff_t>(at), piece.begin(), piece.end());
            }
            break;
        }
        }
    }
}

bool checkSamples(const f32* s, usize n) {
    for (usize i = 0; i < n; ++i) {
        if (!std::isfinite(s[i]) || s[i] < -1.0001f || s[i] > 1.0001f) {
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    const long iterations = argc > 1 ? std::strtol(argv[1], nullptr, 10) : 20000;
    Rng rng{argc > 2 ? std::strtoull(argv[2], nullptr, 0) : 0x5eedull};
    const auto corpus = seeds();
    long accepted = 0;
    long rejected = 0;
    try {
        for (long it = 0; it < iterations; ++it) {
            std::vector<u8> b = corpus[rng.below(static_cast<u32>(corpus.size()))];
            mutate(b, rng);
            (void)probeWav(b);

            DecodeOptions opt;
            opt.maxFrames = 1u << 20; // 거짓 크기로 거대한 할당을 하지 않는지
            auto all = decodeWav(b, opt);
            if (all) {
                ++accepted;
                if (!checkSamples(all->samples.data(), all->samples.size())) {
                    std::fprintf(stderr, "iteration %ld: sample out of range\n", it);
                    return 1;
                }
            } else {
                ++rejected;
            }

            auto dec = openWavDecoder(memorySource(std::span<const u8>(b)));
            if (dec) {
                std::vector<f32> buf(static_cast<usize>(64) * std::max<u16>(1, (*dec)->info().layout.channels));
                for (int k = 0; k < 64; ++k) {
                    auto n = (*dec)->read(buf.data(), 64);
                    if (!n || *n == 0) {
                        break;
                    }
                    if (*n > 64 || !checkSamples(buf.data(), static_cast<usize>(*n) * (*dec)->info().layout.channels)) {
                        std::fprintf(stderr, "iteration %ld: streaming read invalid\n", it);
                        return 1;
                    }
                }
                (void)(*dec)->seek(rng.next() % 1000);
                (void)(*dec)->read(buf.data(), 64);
            }
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "exception escaped: %s\n", e.what());
        return 1;
    }
    std::printf("wav fuzz: %ld iterations, %ld decoded, %ld rejected, no crash\n", iterations, accepted, rejected);
    return 0;
}
