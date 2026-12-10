// 장치 없이 (Offline 백엔드) 장면을 렌더해 WAV 로 쓴다 — 헤드리스 서버 · CI · 오디오 회귀 시험용.
// 장면: 합성 음 (사인 · 톱니 · 핑크 노이즈) 을 버스 두 개로 나누고, 3D 음원 하나가 리스너 앞을 지나간다 (도플러).
//   sonoryta_render <out.wav> [seconds = 6]
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include <sonoryta/audio.hpp>

using namespace sonoryta;

namespace {
std::vector<f32> synth(dsp::Waveform wave, f64 freq, f32 amp, u32 frames) {
    std::vector<f32> s(frames);
    dsp::Oscillator osc(wave, 48000.0, freq, amp);
    osc.fill(s);
    return s;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: %s <out.wav> [seconds]\n", argv[0]);
        return 2;
    }
    const double seconds = argc > 2 ? std::strtod(argv[2], nullptr) : 6.0;

    EngineConfig cfg;
    cfg.backend = BackendKind::Offline;
    cfg.sampleRate = 48000;
    cfg.bufferSize = 512;
    AudioEngine engine(cfg);
    if (auto r = engine.start(); !r) {
        std::printf("start failed: %s\n", r.error().describe().c_str());
        return 1;
    }

    auto music = engine.createBus("music");
    auto sfx = engine.createBus("sfx");
    if (!music || !sfx) {
        return 1;
    }
    engine.setBusVolume(*music, 0.6f);

    std::vector<f32> noise(48000);
    dsp::PinkNoise pink(1);
    pink.fill(noise);
    for (f32& v : noise) {
        v *= 0.15f;
    }
    auto padA = engine.createClip(synth(dsp::Waveform::Sine, 220.0, 0.3f, 48000), 48000, 1, "sine-220");
    auto padB = engine.createClip(synth(dsp::Waveform::Sawtooth, 330.0, 0.1f, 48000), 48000, 1, "saw-330");
    auto hiss = engine.createClip(noise, 48000, 1, "pink");
    auto engineHum = engine.createClip(synth(dsp::Waveform::Square, 110.0, 0.25f, 48000), 48000, 1, "square-110");
    if (!padA || !padB || !hiss || !engineHum) {
        return 1;
    }

    Source a = engine.createSource(*padA);
    a.setBus(*music);
    a.setLoop(true);
    a.setPan(-0.5f);
    a.fadeIn(1.0f);
    Source b = engine.createSource(*padB);
    b.setBus(*music);
    b.setLoop(true);
    b.setPan(0.5f);
    b.playAt(48000); // 1 초 뒤 (표본 정확)
    Source h = engine.createSource(*hiss);
    h.setBus(*sfx);
    h.setLoop(true);
    h.setVolume(0.5f);
    h.play();

    // 3D: x = −40 → +40 m 를 20 m/s 로 지나간다 (리스너 앞 5 m)
    Source car = engine.createSource(*engineHum);
    car.setBus(*sfx);
    car.setLoop(true);
    SpatialSettings ss;
    ss.model = DistanceModel::Inverse;
    ss.minDistance = 2.f;
    ss.dopplerFactor = 1.f;
    car.setSpatial(ss);
    car.setVelocity(Vec3{20.f, 0.f, 0.f});
    car.setPosition(Vec3{-40.f, 0.f, -5.f});
    car.play();

    AudioFormat fmt;
    fmt.sampleRate = engine.sampleRate();
    fmt.layout = ChannelLayout::stereo();
    fmt.sampleFormat = SampleFormat::S24;
    auto writer = createWavFileWriter(argv[1], fmt);
    if (!writer) {
        std::printf("open failed: %s\n", writer.error().describe().c_str());
        return 1;
    }

    const u32 block = 480; // 10 ms
    std::vector<f32> buf(static_cast<usize>(block) * 2);
    const u64 total = static_cast<u64>(seconds * engine.sampleRate());
    for (u64 done = 0; done < total; done += block) {
        const f32 t = static_cast<f32>(done) / static_cast<f32>(engine.sampleRate());
        car.setPosition(Vec3{-40.f + 20.f * t, 0.f, -5.f});
        if (done == total / 2) {
            a.fadeOut(2.0f);
        }
        if (!engine.render(buf.data(), block) || !(*writer)->write(buf.data(), block)) {
            std::printf("render/write failed\n");
            return 1;
        }
    }
    if (!(*writer)->finish()) {
        return 1;
    }
    const auto master = engine.busMeter(engine.masterBus());
    std::printf("wrote %s: %.2f s, master peak %.1f dBFS, clipped %llu\n", argv[1], seconds,
                dsp::linearToDb(std::max(master->peakHold[0], master->peakHold[1])),
                static_cast<unsigned long long>(master->clippedSamples));
    return 0;
}
