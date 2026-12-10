// 패키지 소비자: Core (WAV 왕복) · Audio (Offline 엔진 렌더) 를 설치된 헤더 · 라이브러리만으로 쓴다.
#include <cmath>
#include <cstdio>
#include <vector>

#include <sonoryta/audio.hpp>

using namespace sonoryta;

int main() {
    std::printf("Sonoryta %s (%s)\n", SONORYTA_VERSION_STRING, SONORYTA_GIT_COMMIT);

    // Core: WAV 인코드 → 디코드
    std::vector<f32> tone(480);
    for (usize i = 0; i < tone.size(); ++i) {
        tone[i] = 0.5f * std::sin(static_cast<f32>(i) * 0.1f);
    }
    auto wav = encodeWav(InterleavedView<const f32>(tone.data(), 480, 1), 48000, ChannelLayout::mono(),
                         SampleFormat::F32);
    if (!wav) {
        std::printf("encode failed\n");
        return 1;
    }
    auto decoded = decodeWav(*wav);
    if (!decoded || decoded->frames() != 480 || decoded->samples[10] != tone[10]) {
        std::printf("decode mismatch\n");
        return 1;
    }

    // Audio: Offline 엔진으로 렌더
    EngineConfig cfg;
    cfg.backend = BackendKind::Offline;
    cfg.masterLimiter = false;
    AudioEngine engine(cfg);
    if (!engine.start()) {
        std::printf("engine start failed\n");
        return 1;
    }
    auto clip = engine.loadClipFromMemory(*wav, "tone");
    if (!clip) {
        std::printf("clip load failed\n");
        return 1;
    }
    Source s = engine.createSource(*clip);
    s.play();
    std::vector<f32> out(2 * 256);
    if (!engine.render(out.data(), 256)) {
        return 1;
    }
    if (std::fabs(out[2 * 10] - tone[10]) > 1e-6f || std::fabs(out[2 * 10 + 1] - tone[10]) > 1e-6f) {
        std::printf("render mismatch: %f vs %f\n", out[2 * 10], tone[10]);
        return 1;
    }
    std::printf("consumer OK\n");
    return 0;
}
