// 엔진 · 믹서 · 버스 · 소스 — Offline 백엔드로 결정적으로 렌더해 표본 값을 확인한다 (장치 불필요).
#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <limits>
#include <numbers>
#include <thread>
#include <vector>

#include <sonoryta/audio.hpp>

using namespace sonoryta;

namespace {

EngineConfig offlineConfig(u32 block = 256) {
    EngineConfig c;
    c.sampleRate = 48000;
    c.bufferSize = block;
    c.channels = 2;
    c.backend = BackendKind::Offline;
    c.masterLimiter = false; // 값 비교를 위해 (리미터 시험은 따로)
    return c;
}

std::vector<f32> render(AudioEngine& e, u32 frames) {
    std::vector<f32> out(static_cast<usize>(frames) * e.channels());
    REQUIRE(e.render(out.data(), frames));
    return out;
}

ClipHandle constantClip(AudioEngine& e, f32 value, u64 frames, u16 channels = 1, u32 rate = 48000) {
    std::vector<f32> s(frames * channels, value);
    auto c = e.createClip(s, rate, channels, "const");
    REQUIRE(c);
    return *c;
}

ClipHandle rampClip(AudioEngine& e, u64 frames, u32 rate = 48000) {
    std::vector<f32> s(frames);
    for (u64 i = 0; i < frames; ++i) {
        s[i] = static_cast<f32>(i) / 65536.f; // 65536 프레임까지 1 미만 (출력 자르기 밖)
    }
    auto c = e.createClip(s, rate, 1, "ramp");
    REQUIRE(c);
    return *c;
}

} // namespace

TEST_CASE("engine: offline engine renders silence and advances the clock") {
    AudioEngine e(offlineConfig());
    REQUIRE(e.start());
    CHECK(e.state() == EngineState::Running);
    CHECK(e.backendKind() == BackendKind::Offline);
    auto out = render(e, 1000);
    for (f32 s : out) {
        REQUIRE(s == 0.f);
    }
    CHECK(e.currentFrame() == 1000);
    CHECK(e.currentTime() == doctest::Approx(1000.0 / 48000.0));
    CHECK(e.stats().callbacks == 1);
}

TEST_CASE("engine: render needs the offline backend") {
    AudioEngine e(offlineConfig());
    std::vector<f32> buf(512);
    CHECK_FALSE(e.render(buf.data(), 256)); // 시작 전
}

TEST_CASE("engine: a mono clip plays centred at unity and two sources sum") {
    AudioEngine e(offlineConfig());
    REQUIRE(e.start());
    auto clip = constantClip(e, 0.25f, 48000);
    Source a = e.createSource(clip);
    Source b = e.createSource(clip);
    REQUIRE(a.valid());
    a.play();
    auto out = render(e, 256);
    CHECK(out[0] == doctest::Approx(0.25f));
    CHECK(out[1] == doctest::Approx(0.25f));
    b.play();
    out = render(e, 256);
    CHECK(out[10] == doctest::Approx(0.5f));
    CHECK(a.state() == PlaybackState::Playing);
    CHECK(a.position() == 512);
    CHECK(e.activeVoiceCount() == 2);
}

TEST_CASE("engine: volume, mute and pan") {
    AudioEngine e(offlineConfig());
    REQUIRE(e.start());
    auto clip = constantClip(e, 0.5f, 48000);
    Source s = e.createSource(clip);
    s.setVolume(0.5f);
    s.setPan(-1.f);
    s.play();
    auto out = render(e, 256);
    CHECK(out[0] == doctest::Approx(0.25f * std::numbers::sqrt2_v<f32>)); // 등파워 왼쪽 끝 (+3 dB)
    CHECK(out[1] == doctest::Approx(0.f).epsilon(1e-6));
    s.setMute(true);
    render(e, 256); // 램프로 내려간다
    out = render(e, 256);
    CHECK(out[100] == 0.f);
    CHECK(s.state() == PlaybackState::Virtual); // 무음 목소리는 믹스하지 않고 진행만
    CHECK(s.position() == 768);
}

TEST_CASE("engine: stereo clip uses balance panning") {
    AudioEngine e(offlineConfig());
    REQUIRE(e.start());
    std::vector<f32> st = {0.2f, 0.4f, 0.2f, 0.4f, 0.2f, 0.4f, 0.2f, 0.4f};
    std::vector<f32> longer;
    for (int i = 0; i < 1000; ++i) {
        longer.insert(longer.end(), st.begin(), st.end());
    }
    auto clip = e.createClip(longer, 48000, 2);
    REQUIRE(clip);
    Source s = e.createSource(*clip);
    s.setPan(0.5f);
    s.play();
    auto out = render(e, 64);
    CHECK(out[0] == doctest::Approx(0.1f));
    CHECK(out[1] == doctest::Approx(0.4f));
}

TEST_CASE("engine: bus volume, mute, nesting and solo") {
    AudioEngine e(offlineConfig());
    REQUIRE(e.start());
    auto music = e.createBus("Music");
    auto sfx = e.createBus("Sfx");
    REQUIRE(music);
    REQUIRE(sfx);
    auto sub = e.createBus("SfxSub", *sfx);
    REQUIRE(sub);
    CHECK(e.findBus("SfxSub") == *sub);
    auto clip = constantClip(e, 0.1f, 48000);
    Source m = e.createSource(clip);
    Source x = e.createSource(clip);
    m.setBus(*music);
    x.setBus(*sub);
    m.play();
    x.play();
    e.setBusVolume(*music, 0.5f);
    e.setBusVolume(*sfx, 2.f);
    render(e, 256); // 버스 이득 램프 한 블록
    auto out = render(e, 256);
    CHECK(out[0] == doctest::Approx(0.05f + 0.2f));
    auto meter = e.busMeter(*sfx);
    REQUIRE(meter);
    CHECK(meter->peak[0] == doctest::Approx(0.2f));
    CHECK(meter->rms[1] == doctest::Approx(0.2f));

    e.setBusSolo(*music, true);
    render(e, 256);
    out = render(e, 256);
    CHECK(out[0] == doctest::Approx(0.05f));
    e.setBusSolo(*music, false);
    e.setBusMute(*music, true);
    render(e, 256);
    out = render(e, 256);
    CHECK(out[0] == doctest::Approx(0.2f));
    e.setMasterVolume(0.5f);
    render(e, 256);
    out = render(e, 256);
    CHECK(out[0] == doctest::Approx(0.1f));
}

TEST_CASE("engine: bus routing rejects cycles and destroy reroutes") {
    AudioEngine e(offlineConfig());
    REQUIRE(e.start());
    auto a = e.createBus("A");
    auto b = e.createBus("B", *a);
    REQUIRE(a);
    REQUIRE(b);
    CHECK(e.setBusParent(*a, *b).error().code == ErrorCode::InvalidArgument);
    CHECK(e.setBusParent(*a, *a).error().code == ErrorCode::InvalidArgument);
    CHECK(e.setBusParent(e.masterBus(), *a).error().code == ErrorCode::InvalidArgument);
    auto clip = constantClip(e, 0.3f, 48000);
    Source s = e.createSource(clip);
    s.setBus(*b);
    s.play();
    e.setBusVolume(*a, 0.f);
    render(e, 256);
    CHECK(render(e, 256)[0] == 0.f);
    e.destroyBus(*a); // B 는 마스터로
    CHECK_FALSE(e.busMeter(*a));
    render(e, 256);
    CHECK(render(e, 256)[0] == doctest::Approx(0.3f));
    e.destroyBus(e.masterBus()); // 마스터는 지울 수 없다
    CHECK(e.busMeter(e.masterBus()));
}

TEST_CASE("engine: bus limit is reported") {
    auto cfg = offlineConfig();
    cfg.maxBuses = 3;
    AudioEngine e(cfg);
    CHECK(e.createBus("1"));
    CHECK(e.createBus("2"));
    auto r = e.createBus("3");
    REQUIRE_FALSE(r);
    CHECK(r.error().code == ErrorCode::OutOfRange);
    CHECK_FALSE(e.createBus("x", BusHandle{99, 1}));
}

TEST_CASE("engine: non-looping source ends, looping source wraps, loop region") {
    AudioEngine e(offlineConfig(64));
    REQUIRE(e.start());
    auto clip = rampClip(e, 100);
    Source once = e.createSource(clip);
    once.play();
    auto out = render(e, 200);
    CHECK(out[2 * 99] == doctest::Approx(99.f / 65536.f));
    CHECK(out[2 * 100] == 0.f);
    CHECK(once.state() == PlaybackState::Stopped);
    once.release();

    Source loop = e.createSource(clip);
    loop.setLoop(true);
    loop.play();
    out = render(e, 250);
    CHECK(out[2 * 100] == 0.f);                          // 처음으로
    CHECK(out[2 * 105] == doctest::Approx(5.f / 65536.f));
    CHECK(out[2 * 249] == doctest::Approx(49.f / 65536.f));
    loop.stop(); // 4 ms 감쇠 (192 프레임) 뒤 멈춤
    render(e, 256);
    CHECK(loop.state() == PlaybackState::Stopped);

    Source region = e.createSource(clip);
    region.setLoop(true);
    region.setLoopRegion(10, 20);
    region.seek(15);
    region.play();
    region.seek(15);
    out = render(e, 30);
    CHECK(out[0] == doctest::Approx(15.f / 65536.f));
    CHECK(out[2 * 5] == doctest::Approx(10.f / 65536.f)); // 20 → 10
    CHECK(out[2 * 15] == doctest::Approx(10.f / 65536.f));
}

TEST_CASE("engine: pitch and sample-rate conversion interpolate exactly on a ramp") {
    AudioEngine e(offlineConfig());
    REQUIRE(e.start());
    auto clip = rampClip(e, 4000);
    Source fast = e.createSource(clip);
    fast.setPitch(2.f);
    fast.play();
    auto out = render(e, 100);
    CHECK(out[2 * 10] == doctest::Approx(20.f / 65536.f));
    fast.release();

    auto half = rampClip(e, 4000, 24000); // 24 kHz 클립을 48 kHz 로
    Source slow = e.createSource(half);
    slow.play();
    out = render(e, 100);
    CHECK(out[2 * 10] == doctest::Approx(5.f / 65536.f));
    CHECK(out[2 * 11] == doctest::Approx(5.5f / 65536.f)); // 선형 보간 중간값
}

TEST_CASE("engine: cubic resampling is exact on a straight line") {
    auto cfg = offlineConfig();
    cfg.resampleQuality = ResampleQuality::Cubic;
    AudioEngine e(cfg);
    REQUIRE(e.start());
    auto clip = rampClip(e, 4000, 24000);
    Source s = e.createSource(clip);
    s.seek(10);
    s.play();
    s.seek(10);
    auto out = render(e, 100);
    CHECK(out[2 * 1] == doctest::Approx(10.5f / 65536.f));
}

TEST_CASE("engine: seek, pause and resume keep position") {
    AudioEngine e(offlineConfig());
    REQUIRE(e.start());
    auto clip = rampClip(e, 48000);
    Source s = e.createSource(clip);
    s.play();
    render(e, 256);
    s.pause();
    render(e, 256);
    CHECK(s.state() == PlaybackState::Paused);
    CHECK(s.position() == 256);
    s.resume();
    auto out = render(e, 256);
    CHECK(out[0] == doctest::Approx(256.f / 65536.f));
    s.seekSeconds(0.5);
    out = render(e, 256);
    CHECK(out[0] == doctest::Approx(24000.f / 65536.f));
    CHECK(s.positionSeconds() == doctest::Approx((24000.0 + 256.0) / 48000.0));
    s.restart();
    out = render(e, 256);
    CHECK(out[0] == 0.f);
    s.play(); // 재생 중 play = 처음부터
    out = render(e, 4);
    CHECK(out[0] == 0.f);
}

TEST_CASE("engine: playAt starts on the exact engine frame") {
    AudioEngine e(offlineConfig(256));
    REQUIRE(e.start());
    auto clip = constantClip(e, 0.5f, 48000);
    Source s = e.createSource(clip);
    s.playAt(1000);
    auto out = render(e, 2048);
    CHECK(out[2 * 999] == 0.f);
    CHECK(out[2 * 1000] == doctest::Approx(0.5f));
    OneShotParams p;
    p.startFrame = 2048 + 77;
    CHECK(e.playOneShot(clip, p));
    out = render(e, 256);
    CHECK(out[2 * 76] == doctest::Approx(0.5f));
    CHECK(out[2 * 77] == doctest::Approx(1.0f));
}

TEST_CASE("engine: fades and declicked stop") {
    AudioEngine e(offlineConfig(256));
    REQUIRE(e.start());
    auto clip = constantClip(e, 0.8f, 48000 * 2);
    Source s = e.createSource(clip);
    s.fadeIn(0.01f); // 480 프레임
    auto out = render(e, 256);
    CHECK(out[0] < 0.05f);
    out = render(e, 512);
    CHECK(out.back() == doctest::Approx(0.8f));
    s.fadeOut(0.01f);
    render(e, 1024);
    CHECK(s.state() == PlaybackState::Stopped);
    s.play();
    render(e, 256);
    s.stop(); // 4 ms 감쇠 뒤 멈춤
    out = render(e, 256);
    CHECK(out[0] > 0.5f);
    CHECK(out[2 * 250] == 0.f);
    CHECK(s.state() == PlaybackState::Stopped);
}

TEST_CASE("engine: one-shots end and their voices are reclaimed") {
    auto cfg = offlineConfig();
    cfg.maxVoices = 2;
    AudioEngine e(cfg);
    REQUIRE(e.start());
    auto clip = constantClip(e, 0.1f, 100);
    CHECK(e.playOneShot(clip));
    CHECK(e.playOneShot(clip));
    CHECK_FALSE(e.playOneShot(clip)); // 자리 없음 (같은 우선순위는 빼앗지 않는다)
    OneShotParams important;
    important.priority = 5;
    CHECK(e.playOneShot(clip, important)); // 우선순위가 낮은 원샷을 빼앗는다
    auto out = render(e, 256);
    CHECK(out[0] == doctest::Approx(0.2f));
    CHECK(out[2 * 150] == 0.f);
    e.update();
    CHECK(e.playOneShot(clip));
    CHECK(e.playOneShot(clip));
    Source none = e.createSource(clip); // 원샷이 자리를 다 썼다
    CHECK_FALSE(none.valid());
}

TEST_CASE("engine: spatial source pans by azimuth and attenuates by distance") {
    AudioEngine e(offlineConfig());
    REQUIRE(e.start());
    auto clip = constantClip(e, 0.5f, 48000);
    Source s = e.createSource(clip);
    SpatialSettings set;
    set.model = DistanceModel::Inverse;
    set.minDistance = 1.f;
    set.maxDistance = 100.f;
    s.setSpatial(set);
    s.setPosition({10.f, 0.f, 0.f}); // 오른쪽 10
    s.play();
    auto out = render(e, 256);
    CHECK(out[0] == doctest::Approx(0.f).epsilon(1e-6));
    CHECK(out[1] == doctest::Approx(0.5f * 0.1f * std::numbers::sqrt2_v<f32>));
    Listener l;
    l.forward = {0.f, 0.f, 1.f}; // 뒤로 돌면 오른쪽이 왼쪽
    e.setListener(l);
    render(e, 256);
    out = render(e, 256);
    CHECK(out[0] > 0.07f);
    CHECK(out[1] == doctest::Approx(0.f).epsilon(1e-5));
    s.setPosition({0.f, 0.f, -1000.f}); // maxDistance 밖 · 매우 작다 → 가상화
    render(e, 256);
    render(e, 256);
    CHECK(s.state() == PlaybackState::Playing); // 1/(1+99) = -40 dB > -70 dB
    SpatialSettings lin = set;
    lin.model = DistanceModel::Linear;
    s.setSpatial(lin);
    render(e, 256);
    CHECK(s.state() == PlaybackState::Virtual); // 선형 모델은 maxDistance 에서 0
    CHECK(e.stats().virtualVoices == 1);
}

TEST_CASE("engine: audible voice limit virtualizes lowest priority and quietest") {
    auto cfg = offlineConfig();
    cfg.maxAudibleVoices = 2;
    AudioEngine e(cfg);
    REQUIRE(e.start());
    auto clip = constantClip(e, 0.1f, 48000);
    Source a = e.createSource(clip);
    Source b = e.createSource(clip);
    Source c = e.createSource(clip);
    Source d = e.createSource(clip);
    a.setPriority(10);
    b.setPriority(5);
    c.setVolume(0.9f);
    d.setVolume(0.5f);
    for (Source* s : {&a, &b, &c, &d}) {
        s->play();
    }
    auto out = render(e, 256);
    CHECK(out[0] == doctest::Approx(0.2f));
    CHECK(a.state() == PlaybackState::Playing);
    CHECK(b.state() == PlaybackState::Playing);
    CHECK(c.state() == PlaybackState::Virtual);
    CHECK(d.state() == PlaybackState::Virtual);
    CHECK(c.position() == 256); // 가상 목소리도 진행한다
    a.stop();
    render(e, 256);
    out = render(e, 256);
    CHECK(c.state() == PlaybackState::Playing); // 자리가 나면 다시 들린다
    CHECK(out[0] == doctest::Approx(0.1f + 0.09f));
}

TEST_CASE("engine: unloading a playing clip stops its sources and frees memory after update") {
    AudioEngine e(offlineConfig());
    REQUIRE(e.start());
    auto clip = constantClip(e, 0.3f, 48000);
    Source s = e.createSource(clip);
    s.play();
    render(e, 256);
    CHECK(e.clipCount() == 1);
    e.unloadClip(clip);
    CHECK(e.clipCount() == 0);
    CHECK_FALSE(e.clipInfo(clip));
    auto out = render(e, 256);
    CHECK(out[0] == 0.f);
    CHECK(s.state() == PlaybackState::Stopped);
    s.play(); // 클립이 없으면 아무 일 없음
    CHECK(render(e, 256)[0] == 0.f);
    e.update();
    Source invalid = e.createSource(clip);
    CHECK_FALSE(invalid.valid());
}

TEST_CASE("engine: master limiter holds the ceiling and clipping is counted") {
    auto cfg = offlineConfig();
    cfg.masterLimiter = true;
    AudioEngine e(cfg);
    REQUIRE(e.start());
    auto clip = constantClip(e, 0.9f, 48000);
    std::vector<Source> sources;
    for (int i = 0; i < 4; ++i) {
        sources.push_back(e.createSource(clip));
        sources.back().play();
    }
    auto out = render(e, 1024);
    for (f32 v : out) {
        REQUIRE(std::fabs(v) <= 0.9661f);
    }
    auto m = e.busMeter(e.masterBus());
    REQUIRE(m);
    CHECK(m->clippedSamples > 0);
    CHECK(m->peakHold[0] == doctest::Approx(3.6f));
    e.resetMeters();
    render(e, 16);
    CHECK(e.busMeter(e.masterBus())->clippedSamples == 32);
}

TEST_CASE("engine: invalid input is sanitized and rejected") {
    AudioEngine e(offlineConfig());
    REQUIRE(e.start());
    std::vector<f32> bad = {std::numeric_limits<f32>::quiet_NaN(), std::numeric_limits<f32>::infinity(), 0.5f};
    auto clip = e.createClip(bad, 48000, 1);
    REQUIRE(clip);
    Source s = e.createSource(*clip);
    s.setVolume(std::numeric_limits<f32>::quiet_NaN());
    s.setPitch(-5.f);
    s.play();
    auto out = render(e, 8);
    for (f32 v : out) {
        CHECK(std::isfinite(v));
    }
    CHECK_FALSE(e.createClip(bad, 48000, 2));     // 채널로 나눠지지 않는다
    CHECK_FALSE(e.createClip(bad, 0, 1));
    CHECK_FALSE(e.createClip(bad, 48000, 0));
    CHECK_FALSE(e.loadClip("missing-file.wav"));
    Source nothing;
    nothing.play();
    nothing.setVolume(1.f);
    CHECK_FALSE(nothing.valid());
    CHECK(nothing.state() == PlaybackState::Stopped);
    CHECK_FALSE(e.createSource(ClipHandle{}).valid());
}

TEST_CASE("engine: a source that outlives its engine is harmless") {
    Source survivor;
    {
        AudioEngine e(offlineConfig());
        REQUIRE(e.start());
        auto clip = constantClip(e, 0.1f, 1000);
        survivor = e.createSource(clip);
        CHECK(survivor.valid());
    }
    CHECK_FALSE(survivor.valid());
    survivor.play();
    CHECK(survivor.position() == 0);
}

TEST_CASE("engine: moved sources keep the voice") {
    AudioEngine e(offlineConfig());
    REQUIRE(e.start());
    auto clip = constantClip(e, 0.2f, 48000);
    Source a = e.createSource(clip);
    Source b = std::move(a);
    CHECK_FALSE(a.valid());
    CHECK(b.valid());
    b.play();
    CHECK(render(e, 16)[0] == doctest::Approx(0.2f));
    Source c;
    c = std::move(b);
    CHECK(render(e, 16)[0] == doctest::Approx(0.2f));
    c = Source{}; // 놓으면 멈춘다
    CHECK(render(e, 16)[0] == 0.f);
}

TEST_CASE("engine: commands issued before start are applied") {
    AudioEngine e(offlineConfig());
    auto clip = constantClip(e, 0.4f, 48000);
    auto bus = e.createBus("Early");
    REQUIRE(bus);
    Source s = e.createSource(clip);
    s.setBus(*bus);
    s.play();
    REQUIRE(e.start());
    CHECK(render(e, 16)[0] == doctest::Approx(0.4f));
}

TEST_CASE("engine: offline rendering is deterministic") {
    auto run = [] {
        AudioEngine e(offlineConfig(128));
        REQUIRE(e.start());
        dsp::Oscillator osc(dsp::Waveform::Sawtooth, 48000.0, 220.0, 0.5f);
        std::vector<f32> pcm(48000);
        osc.fill(pcm);
        auto clip = e.createClip(pcm, 44100, 1);
        REQUIRE(clip);
        Source s = e.createSource(*clip);
        s.setPitch(1.37f);
        s.setLoop(true);
        s.setSpatial({});
        s.setPosition({3.f, 0.f, -4.f});
        s.fadeIn(0.05f);
        std::vector<f32> all;
        for (int i = 0; i < 50; ++i) {
            auto out = render(e, 300);
            all.insert(all.end(), out.begin(), out.end());
        }
        return all;
    };
    CHECK(run() == run());
}

TEST_CASE("engine: command queue overflow is counted, not blocking") {
    AudioEngine e(offlineConfig());
    REQUIRE(e.start());
    auto clip = constantClip(e, 0.1f, 1000);
    Source s = e.createSource(clip);
    for (int i = 0; i < 10000; ++i) {
        s.setVolume(0.5f);
    }
    CHECK(e.stats().droppedCommands > 0);
    render(e, 256);
}

TEST_CASE("engine: null backend runs in real time on its own thread") {
    EngineConfig cfg;
    cfg.backend = BackendKind::Null;
    cfg.bufferSize = 256;
    AudioEngine e(cfg);
    REQUIRE(e.start());
    CHECK(e.backendName() == "Null");
    auto clip = constantClip(e, 0.1f, 48000);
    Source s = e.createSource(clip);
    s.setLoop(true);
    s.play();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    e.update();
    const auto st = e.stats();
    CHECK(st.callbacks > 10);
    CHECK(e.currentFrame() > 4800);
    CHECK(s.state() == PlaybackState::Playing);
    CHECK(st.p99CallbackUs > 0.0);
    CHECK(st.periodUs == doctest::Approx(256.0 * 1e6 / 48000.0));
    e.pause();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const u64 frozen = e.currentFrame();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK(e.currentFrame() == frozen); // 일시정지 중 시계 정지
    e.resume();
    e.stop();
    CHECK(e.state() == EngineState::Stopped);
    REQUIRE(e.start()); // 다시 시작
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(e.currentFrame() > frozen);
}

TEST_CASE("engine: loads WAV clips from memory and files") {
    AudioEngine e(offlineConfig());
    REQUIRE(e.start());
    std::vector<f32> pcm(200, 0.5f);
    auto bytes = encodeWav(InterleavedView<const f32>(pcm.data(), 100, 2), 22050, ChannelLayout::stereo(),
                           SampleFormat::S16);
    REQUIRE(bytes);
    auto clip = e.loadClipFromMemory(*bytes, "mem");
    REQUIRE(clip);
    auto info = e.clipInfo(*clip);
    REQUIRE(info);
    CHECK(info->name == "mem");
    CHECK(info->channels == 2);
    CHECK(info->sampleRate == 22050);
    CHECK(info->frames == 100);
    CHECK_FALSE(e.loadClipFromMemory(std::vector<u8>{1, 2, 3}));
}

TEST_CASE("backend: factory and availability") {
    CHECK(backendAvailable(BackendKind::Null));
    CHECK(backendAvailable(BackendKind::Offline));
    auto n = createBackend(BackendKind::Null);
    REQUIRE(n);
    CHECK((*n)->name() == "Null");
    CHECK_FALSE((*n)->capabilities().realDevice);
    auto devs = listOutputDevices(BackendKind::Null);
    REQUIRE(devs);
    CHECK(devs->size() == 1);
    CHECK(backendKindName(BackendKind::Wasapi) == "WASAPI");
}

TEST_CASE("engine: state reflects play/pause/stop immediately, before the audio thread applies them") {
    auto cfg = offlineConfig();
    cfg.backend = BackendKind::Null; // 실제 오디오 스레드 — 명령 적용이 늦다
    AudioEngine e(cfg);
    REQUIRE(e.start());
    auto clip = constantClip(e, 0.1f, 48000 * 4);
    for (int round = 0; round < 50; ++round) {
        Source s = e.createSource(clip);
        s.setLoop(true);
        CHECK(s.state() == PlaybackState::Stopped);
        s.play();
        REQUIRE(s.playing()); // 경합 없이 바로
        s.pause();
        REQUIRE(s.state() == PlaybackState::Paused);
        s.resume();
        REQUIRE(s.state() == PlaybackState::Playing);
        s.stop();
        REQUIRE(s.state() == PlaybackState::Stopped);
    }
    // 적용된 뒤에는 오디오 스레드가 공개한 상태
    Source s = e.createSource(clip);
    s.play();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(s.state() == PlaybackState::Playing);
    CHECK(s.position() > 0);
    e.stop();
}
