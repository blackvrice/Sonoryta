// 스트리밍 · 디코드 성능 벤치마크 (1 / 4 / 16 / 64 동시 스트림, 반복 Seek, Loop).
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

#include <sonoryta/audio.hpp>

#include "BenchCommon.hpp"

using namespace sonoryta;

namespace {

std::vector<u8> makeBenchWav(u32 sampleRate, u16 channels, u64 frames) {
    std::vector<f32> pcm(static_cast<usize>(frames) * channels);
    for (u64 f = 0; f < frames; ++f) {
        const f32 s = 0.25f * std::sin(2.f * 3.14159265f * 440.f * static_cast<f32>(f) / static_cast<f32>(sampleRate));
        for (u16 c = 0; c < channels; ++c) {
            pcm[static_cast<usize>(f) * channels + c] = s;
        }
    }
    auto enc = encodeWav(InterleavedView<const f32>{pcm.data(), static_cast<u32>(frames), channels}, sampleRate,
                         ChannelLayout::defaultFor(channels), SampleFormat::F32);
    return enc ? std::move(*enc) : std::vector<u8>{};
}

} // namespace

int main() {
    const auto wav = makeBenchWav(48000, 2, 48000 * 10); // 10 초 스테레오 WAV (~3.8 MB)

    std::printf("# Sonoryta Streaming & Decode Benchmark (48 kHz stereo, block 256)\n\n");
    std::printf("| Streams | P50 (us) | P95 (us) | P99 (us) | P99.9 (us) | Max (us) | Avg Decode (us) | Mem (KiB) | Underruns |\n");
    std::printf("|---:|---:|---:|---:|---:|---:|---:|---:|---:|\n");

    for (u32 count : {1u, 4u, 16u, 64u}) {
        EngineConfig cfg;
        cfg.backend = BackendKind::Offline;
        cfg.sampleRate = 48000;
        cfg.channels = 2;
        cfg.bufferSize = 256;
        cfg.maxVoices = std::max<u32>(count + 16, 64);
        cfg.streamingMemoryBudgetBytes = 128 * 1024 * 1024;
        cfg.streamingWorkerThreads = 2;
        AudioEngine engine(cfg);
        if (!engine.start()) {
            std::fprintf(stderr, "engine start failed\n");
            return 1;
        }

        StreamConfig sc;
        sc.bufferFrames = 16384;
        sc.lowWatermarkFrames = 4096;
        sc.highWatermarkFrames = 12288;
        sc.readChunkFrames = 2048;
        sc.prefetch = true;
        sc.loop = true;

        std::vector<StreamHandle> handles;
        std::vector<Source> sources;
        handles.reserve(count);
        sources.reserve(count);
        for (u32 i = 0; i < count; ++i) {
            auto h = engine.openStreamFromMemory(wav, sc, "bench");
            if (!h) {
                std::fprintf(stderr, "openStream failed at %u: %s\n", i, h.error().describe().c_str());
                return 1;
            }
            handles.push_back(*h);
            Source s = engine.createStreamSource(*h);
            s.play();
            sources.push_back(std::move(s));
        }

        std::vector<f32> out(2 * 256);
        // 워밍업
        for (int i = 0; i < 8; ++i) {
            (void)engine.render(out.data(), 256);
        }
        engine.resetStats();

        // 200 블록 (약 1.07 초 분량) — 실제 오디오 속도보다 빠른 0.5 ms 간격으로 렌더해 백그라운드 워커 리필 포함 측정
        for (int i = 0; i < 200; ++i) {
            if (i == 100 && !sources.empty()) {
                sources[0].seek(48000 * 3);
            }
            (void)engine.render(out.data(), 256);
            if (i % 4 == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }

        const EngineStats st = engine.stats();
        std::printf("| %u | %.1f | %.1f | %.1f | %.1f | %.1f | %.1f | %zu | %llu |\n", count, st.p50CallbackUs,
                    st.p95CallbackUs, st.p99CallbackUs, st.p999CallbackUs, st.maxCallbackUs, st.averageStreamDecodeUs,
                    st.streamMemoryBytes / 1024, static_cast<unsigned long long>(st.streamUnderruns));

        for (auto h : handles) {
            engine.closeStream(h);
        }
        (void)engine.render(out.data(), 256);
        engine.update();
    }
    return 0;
}
