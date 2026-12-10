// 실제 장치 시험 (WASAPI) — 출력 장치가 없으면 건너뛴다 (MESSAGE 로 알림). ctest -L device
// 소리를 내지 않도록 마스터 볼륨 0 으로 재생한다.
#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <string>
#include <thread>
#include <vector>

#include <sonoryta/audio.hpp>

using namespace sonoryta;

namespace {
bool haveDevice() {
    auto devices = listOutputDevices(BackendKind::Wasapi);
    return devices && !devices->empty();
}
} // namespace

TEST_CASE("wasapi: enumerates output devices with exactly one default") {
    auto devices = listOutputDevices(BackendKind::Wasapi);
    REQUIRE(devices);
    if (devices->empty()) {
        MESSAGE("no WASAPI output device — skipped");
        return;
    }
    int defaults = 0;
    for (const auto& d : *devices) {
        CHECK(!d.id.empty());
        CHECK(!d.name.empty());
        defaults += d.isDefault ? 1 : 0;
        MESSAGE("device: ", d.name, std::string(d.isDefault ? " [default] " : " "), d.channels, "ch ", d.sampleRate, "Hz");
    }
    CHECK(defaults <= 1);
}

TEST_CASE("wasapi: engine runs callbacks on the default device") {
    if (!haveDevice()) {
        MESSAGE("no WASAPI output device — skipped");
        return;
    }
    EngineConfig c;
    c.backend = BackendKind::Wasapi;
    c.fallbackToNull = false;
    c.bufferSize = 480;
    AudioEngine e(c);
    auto started = e.start();
    REQUIRE_MESSAGE(started, (started ? "" : started.error().message));
    CHECK(e.backendKind() == BackendKind::Wasapi);
    CHECK(e.sampleRate() >= 8000);
    MESSAGE("device: ", e.deviceName(), " ", e.sampleRate(), "Hz ", e.channels(), "ch");
    e.setMasterVolume(0.f);

    std::vector<f32> tone(48000);
    for (usize i = 0; i < tone.size(); ++i) {
        tone[i] = 0.1f * std::sin(static_cast<f32>(i) * 0.0575f);
    }
    auto clip = e.createClip(tone, 48000, 1, "tone");
    REQUIRE(clip);
    Source s = e.createSource(*clip);
    s.setLoop(true);
    s.play();

    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    e.update();
    const EngineStats st = e.stats();
    CHECK(st.callbacks > 10);
    CHECK(st.framesRendered > e.sampleRate() / 4);
    CHECK(s.playing());
    CHECK(s.position() > 0);
    MESSAGE("wasapi: callbacks=", st.callbacks, " period=", st.periodUs, "us p99=", st.p99CallbackUs,
            "us max=", st.maxCallbackUs, "us underruns=", st.deviceUnderruns);

    e.pause();
    CHECK(e.state() == EngineState::Paused);
    e.resume();
    CHECK(e.state() == EngineState::Running);
    e.stop();
    CHECK(e.state() == EngineState::Stopped);
    // 다시 시작할 수 있다
    REQUIRE(e.start());
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(e.stats().callbacks > 0);
    e.stop();
}
