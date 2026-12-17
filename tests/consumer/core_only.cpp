// Core-only 소비자 — AudioEngine 없이 형식 · 버퍼 · WAV 코덱 · 메타데이터만 사용.
#include <cmath>
#include <cstdio>
#include <vector>

#include <sonoryta/codec/Wav.hpp>

using namespace sonoryta;

int main() {
    std::vector<f32> tone(240, 0.25f);
    auto wav = encodeWav(InterleavedView<const f32>(tone.data(), 240, 1), 48000, ChannelLayout::mono(),
                         SampleFormat::S16);
    if (!wav) {
        std::printf("core encode failed\n");
        return 1;
    }
    auto meta = readMetadataMemory(*wav);
    if (!meta || meta->sampleRate != 48000 || meta->frames != 240) {
        std::printf("core metadata mismatch\n");
        return 1;
    }
    std::printf("consumer_core OK\n");
    return 0;
}
