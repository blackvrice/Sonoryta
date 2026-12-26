// 믹서 성능: 목소리 수 × 버퍼 크기마다 콜백 처리 시간 (P50 · P95 · P99 · 최대) 과 실시간 여유를 잰다.
// Offline 백엔드로 엔진의 실제 콜백 경로 (명령 처리 · 가청 고르기 · 목소리 렌더 · 버스 · 리미터 · 측정) 를 돈다.
//   sonoryta_bench_mixer [--quick] [--csv out.csv]
// 장면: 44.1 kHz 모노 클립 (48 kHz 출력 → 리샘플 경로), 반은 3D (거리 · 패닝 · 도플러), 반은 2D 패닝,
//       버스 4 개, 루프. 가상화를 끄고 (maxAudible = 목소리 수, 감쇠 문턱 −200 dB) 모든 목소리를 실제로 믹스한다.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <sonoryta/audio.hpp>

#include "BenchCommon.hpp"

using namespace sonoryta;

namespace {

struct Row {
    u32 voices;
    u32 block;
    u32 mixed;
    double p50, p95, p99, max, mean, periodUs;
};

Row run(u32 voices, u32 block, double seconds, bool virtualize) {
    EngineConfig cfg;
    cfg.backend = BackendKind::Offline;
    cfg.sampleRate = 48000;
    cfg.bufferSize = block;
    cfg.maxVoices = voices;
    cfg.maxAudibleVoices = virtualize ? 256 : voices;
    cfg.virtualizeBelowDb = virtualize ? -70.f : -200.f;
    cfg.maxBuses = 8;
    AudioEngine engine(cfg);
    // 장면은 start() 전에 만든다 — 그때 명령은 큐를 거치지 않고 바로 적용된다.
    // (실행 중에 목소리 수천 개를 한꺼번에 설정하면 명령 큐 8192 칸을 넘어 버려진다 — droppedCommands)
    std::vector<f32> pcm(44100);
    for (usize i = 0; i < pcm.size(); ++i) {
        pcm[i] = 0.01f * std::sin(static_cast<f32>(i) * 0.0627f);
    }
    auto clip = engine.createClip(pcm, 44100, 1, "bench");
    std::vector<BusHandle> buses;
    for (int i = 0; i < 4; ++i) {
        buses.push_back(*engine.createBus("bus" + std::to_string(i)));
    }
    std::vector<Source> sources;
    sources.reserve(voices);
    for (u32 i = 0; i < voices; ++i) {
        Source s = engine.createSource(*clip);
        s.setBus(buses[i % buses.size()]);
        s.setLoop(true);
        s.setPitch(0.9f + 0.0002f * static_cast<f32>(i % 1000));
        s.seek((i * 997u) % 44100u);
        if (i % 2 == 0) {
            SpatialSettings ss;
            ss.dopplerFactor = 1.f;
            s.setSpatial(ss);
            s.setPosition(Vec3{static_cast<f32>(i % 41) - 20.f, 0.f, -2.f - static_cast<f32>(i % 13)});
            s.setVelocity(Vec3{3.f, 0.f, 0.f});
        } else {
            s.setPan(static_cast<f32>(i % 21) / 10.f - 1.f);
        }
        s.play();
        sources.push_back(std::move(s));
    }
    if (!engine.start()) {
        std::fprintf(stderr, "start failed\n");
        std::exit(1);
    }
    std::vector<f32> out(static_cast<usize>(block) * 2);
    // 데움 (명령 적용 · 캐시)
    for (int i = 0; i < 20; ++i) {
        (void)engine.render(out.data(), block);
    }
    const u64 callbacks = std::max<u64>(50, static_cast<u64>(seconds * 48000.0 / block));
    std::vector<double> us;
    us.reserve(callbacks);
    const auto wallLimit = bench::Clock::now() + std::chrono::seconds(10);
    for (u64 i = 0; i < callbacks && bench::Clock::now() < wallLimit; ++i) {
        const auto t0 = bench::Clock::now();
        (void)engine.render(out.data(), block);
        us.push_back(std::chrono::duration<double, std::micro>(bench::Clock::now() - t0).count());
    }
    double sum = 0;
    for (double v : us) {
        sum += v;
    }
    const EngineStats st = engine.stats();
    if (st.droppedCommands != 0) {
        std::fprintf(stderr, "dropped %llu commands — scene incomplete\n", static_cast<unsigned long long>(st.droppedCommands));
        std::exit(1);
    }
    Row r{};
    r.voices = voices;
    r.block = block;
    r.mixed = st.activeVoices - st.virtualVoices;
    r.p50 = bench::percentile(us, 50);
    r.p95 = bench::percentile(us, 95);
    r.p99 = bench::percentile(us, 99);
    r.max = bench::percentile(us, 100);
    r.mean = sum / static_cast<double>(us.size());
    r.periodUs = 1e6 * block / 48000.0;
    return r;
}

void print(const Row& r, std::FILE* csv) {
    const double load = 100.0 * r.p99 / r.periodUs;
    std::printf("| %6u | %5u | %6u | %9.1f | %9.1f | %9.1f | %9.1f | %8.0f | %6.1f%% | %s |\n", r.voices, r.block,
                r.mixed, r.p50, r.p95, r.p99, r.max, r.periodUs, load, r.p99 < r.periodUs ? "yes" : "NO");
    std::fflush(stdout);
    if (csv != nullptr) {
        std::fprintf(csv, "%u,%u,%u,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f\n", r.voices, r.block, r.mixed, r.p50, r.p95,
                     r.p99, r.max, r.mean, r.periodUs);
    }
}

} // namespace

int main(int argc, char** argv) {
    bool quick = false;
    std::FILE* csv = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--quick") == 0) {
            quick = true;
        } else if (std::strcmp(argv[i], "--csv") == 0 && i + 1 < argc) {
            csv = std::fopen(argv[++i], "w");
            if (csv != nullptr) {
                std::fprintf(csv, "voices,block,mixed,p50_us,p95_us,p99_us,max_us,mean_us,period_us\n");
            }
        }
    }
    bench::printEnvironment("Sonoryta mixer benchmark (Offline backend, 48 kHz stereo)");
    std::printf("- SIMD: %.*s\n", static_cast<int>(dsp::simd::levelName(dsp::simd::activeLevel()).size()),
                dsp::simd::levelName(dsp::simd::activeLevel()).data());
    std::printf("- scene: 44.1 kHz mono clip (linear resample), 50%% 3D + doppler, 4 buses, master limiter\n");
    std::printf("- time per callback, single thread; 'RT' = P99 below the buffer period\n\n");
    std::printf("| voices | block | mixed  | P50 (us)  | P95 (us)  | P99 (us)  | max (us)  | period   | P99 load | RT  |\n");
    std::printf("|-------:|------:|-------:|----------:|----------:|----------:|----------:|---------:|--------:|:---:|\n");

    const u32 voiceCounts[] = {16, 64, 256, 1024, 4096, 10000};
    const u32 blocks[] = {64, 128, 256, 512, 1024};
    const double seconds = quick ? 0.5 : 3.0;
    for (u32 v : voiceCounts) {
        for (u32 b : blocks) {
            print(run(v, b, seconds, false), csv);
        }
    }
    std::printf("\nVirtualized (maxAudibleVoices = 256, -70 dB threshold):\n\n");
    std::printf("| voices | block | mixed  | P50 (us)  | P95 (us)  | P99 (us)  | max (us)  | period   | P99 load | RT  |\n");
    std::printf("|-------:|------:|-------:|----------:|----------:|----------:|----------:|---------:|--------:|:---:|\n");
    for (u32 v : {1024u, 4096u, 10000u}) {
        print(run(v, 256, seconds, true), csv);
    }
    if (csv != nullptr) {
        std::fclose(csv);
    }
    return 0;
}
