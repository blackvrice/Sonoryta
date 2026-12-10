// WAV 파일을 기본 장치 (또는 지정 장치) 로 재생한다. 장치가 없으면 Null 백엔드로 (소리 없이) 진행한다.
//   sonoryta_play <file.wav> [--loop] [--volume 0.5] [--pitch 1.0] [--pan 0] [--device <id>] [--seconds N]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include <sonoryta/audio.hpp>

using namespace sonoryta;

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: %s <file.wav> [--loop] [--volume v] [--pitch p] [--pan p] [--device id] [--seconds n]\n",
                    argv[0]);
        return 2;
    }
    const char* path = argv[1];
    bool loop = false;
    float volume = 1.f;
    float pitch = 1.f;
    float pan = 0.f;
    double seconds = 0.0;
    EngineConfig cfg;
    for (int i = 2; i < argc; ++i) {
        const auto arg = [&](const char* name) { return std::strcmp(argv[i], name) == 0 && i + 1 < argc; };
        if (std::strcmp(argv[i], "--loop") == 0) {
            loop = true;
        } else if (arg("--volume")) {
            volume = std::strtof(argv[++i], nullptr);
        } else if (arg("--pitch")) {
            pitch = std::strtof(argv[++i], nullptr);
        } else if (arg("--pan")) {
            pan = std::strtof(argv[++i], nullptr);
        } else if (arg("--device")) {
            cfg.deviceId = argv[++i];
        } else if (arg("--seconds")) {
            seconds = std::strtod(argv[++i], nullptr);
        } else {
            std::printf("unknown option: %s\n", argv[i]);
            return 2;
        }
    }

    AudioEngine engine(cfg);
    if (auto r = engine.start(); !r) {
        std::printf("start failed: %s\n", r.error().describe().c_str());
        return 1;
    }
    if (!engine.lastWarning().empty()) {
        std::printf("warning: %s\n", engine.lastWarning().c_str());
    }
    std::printf("output: %.*s '%s' %u Hz %u ch\n", static_cast<int>(engine.backendName().size()),
                engine.backendName().data(), engine.deviceName().c_str(), engine.sampleRate(),
                static_cast<unsigned>(engine.channels()));

    auto clip = engine.loadClip(path);
    if (!clip) {
        std::printf("load failed: %s\n", clip.error().describe().c_str());
        return 1;
    }
    const auto info = engine.clipInfo(*clip);
    std::printf("clip: %s  %u Hz  %u ch  %.2f s\n", info->name.c_str(), info->sampleRate,
                static_cast<unsigned>(info->channels), info->seconds());

    Source source = engine.createSource(*clip);
    source.setLoop(loop);
    source.setVolume(volume);
    source.setPitch(pitch);
    source.setPan(pan);
    source.play();

    const auto start = std::chrono::steady_clock::now();
    while (true) {
        engine.update(); // 장치 복구 · 끝난 자원 정리 (제어 스레드에서 주기적으로)
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (!source.playing() || (seconds > 0.0 && elapsed >= seconds)) {
            break;
        }
        std::printf("\r  %7.2f / %.2f s  ", source.positionSeconds(), info->seconds());
        std::fflush(stdout);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    source.fadeOut(0.05f);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    const EngineStats st = engine.stats();
    std::printf("\ncallbacks %llu  avg %.1f us  p99 %.1f us  max %.1f us  period %.0f us  overruns %llu  "
                "underruns %llu\n",
                static_cast<unsigned long long>(st.callbacks), st.averageCallbackUs, st.p99CallbackUs,
                st.maxCallbackUs, st.periodUs, static_cast<unsigned long long>(st.overruns),
                static_cast<unsigned long long>(st.deviceUnderruns));
    engine.stop();
    return 0;
}
