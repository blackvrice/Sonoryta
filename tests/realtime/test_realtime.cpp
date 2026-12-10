// 실시간 안전 시험 — 렌더 경로 (오디오 콜백) 에서 힙 할당 · 해제가 0 회인지 실제로 센다.
// 전역 operator new/delete 를 바꾼 AllocationCounter 로 확인한다 (docs/REALTIME-SAFETY.md).
#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <thread>
#include <vector>

#include <sonoryta/audio.hpp>

#include "AllocationCounter.hpp"

using namespace sonoryta;

namespace {

struct Scene {
    AudioEngine engine;
    std::vector<Source> sources;
    std::vector<BusHandle> buses;
    ClipHandle mono{};
    ClipHandle stereo{};

    explicit Scene(EngineConfig config) : engine(std::move(config)) {}

    void build(u32 voices) {
        std::vector<f32> m(48000);
        for (usize i = 0; i < m.size(); ++i) {
            m[i] = 0.25f * std::sin(static_cast<f32>(i) * 0.05f);
        }
        std::vector<f32> s(2 * 24000);
        for (usize i = 0; i < s.size(); ++i) {
            s[i] = 0.2f * std::sin(static_cast<f32>(i) * 0.031f);
        }
        auto a = engine.createClip(m, 48000, 1, "mono");
        auto b = engine.createClip(s, 44100, 2, "stereo"); // 표본율이 달라 리샘플 경로를 탄다
        REQUIRE(a);
        REQUIRE(b);
        mono = *a;
        stereo = *b;

        auto music = engine.createBus("music");
        auto sfx = engine.createBus("sfx");
        REQUIRE(music);
        REQUIRE(sfx);
        auto ui = engine.createBus("ui", *sfx);
        REQUIRE(ui);
        buses = {*music, *sfx, *ui};

        for (u32 i = 0; i < voices; ++i) {
            Source src = engine.createSource(i % 3 == 0 ? stereo : mono);
            REQUIRE(src.valid());
            src.setBus(buses[i % buses.size()]);
            src.setLoop(true);
            src.setPitch(0.5f + 0.01f * static_cast<f32>(i % 100));
            if (i % 2 == 0) {
                SpatialSettings ss;
                ss.dopplerFactor = 1.f;
                ss.spatialBlend = 0.75f;
                src.setSpatial(ss);
                src.setPosition(Vec3{static_cast<f32>(i % 17) - 8.f, 0.f, -static_cast<f32>(i % 23)});
                src.setVelocity(Vec3{1.f, 0.f, 0.f});
            } else {
                src.setPan(static_cast<f32>(i % 21) / 10.f - 1.f);
            }
            if (i % 5 == 0) {
                src.fadeIn(0.05f);
            } else {
                src.play();
            }
            if (i % 7 == 0) {
                src.setLoopRegion(1000, 20000);
            }
            sources.push_back(std::move(src));
        }
    }

    // 제어 스레드가 흔히 보내는 명령들 (큐에 복사만 — 할당 없음이어야 한다)
    void churn(u32 tick) {
        for (usize i = 0; i < sources.size(); ++i) {
            Source& s = sources[i];
            switch ((tick + i) % 9) {
            case 0: s.setVolume(0.2f + 0.1f * static_cast<f32>(tick % 8), 0.01f); break;
            case 1: s.setPosition(Vec3{static_cast<f32>(tick % 11) - 5.f, 0.f, -3.f}); break;
            case 2: s.setPan(static_cast<f32>(tick % 5) / 2.f - 1.f); break;
            case 3: s.setPitch(0.75f + 0.05f * static_cast<f32>(tick % 10)); break;
            case 4: s.seek((tick * 97u) % 20000u); break;
            case 5: if (tick % 4 == 0) { s.pause(); } else { s.resume(); } break;
            case 6: s.setMute(tick % 3 == 0); break;
            case 7: if (tick % 6 == 0) { s.fadeOut(0.02f, false); } else { s.fadeIn(0.02f); } break;
            default: s.setPriority(static_cast<i32>(tick % 4)); break;
            }
        }
        engine.setBusVolume(buses[tick % buses.size()], 0.5f + 0.05f * static_cast<f32>(tick % 10), 0.01f);
        engine.setBusSolo(buses[2], tick % 50 == 0);
        engine.setBusMute(buses[0], tick % 33 == 0);
        Listener l;
        l.position = Vec3{static_cast<f32>(tick % 7) * 0.1f, 0.f, 0.f};
        l.velocity = Vec3{0.5f, 0.f, 0.f};
        engine.setListener(l);
    }
};

EngineConfig rtConfig(BackendKind kind, u32 block) {
    EngineConfig c;
    c.sampleRate = 48000;
    c.bufferSize = block;
    c.channels = 2;
    c.maxVoices = 160;
    c.maxAudibleVoices = 96; // 가상화 경로도 함께
    c.backend = kind;
    c.masterLimiter = true;
    c.fallbackToNull = false;
    return c;
}

} // namespace

TEST_CASE("realtime: offline render path performs zero heap allocations") {
    Scene scene(rtConfig(BackendKind::Offline, 256));
    REQUIRE(scene.engine.start());
    scene.build(128);
    std::vector<f32> out(2 * 1024);
    // 데움: 시작 명령 · 첫 블록 처리
    for (int i = 0; i < 4; ++i) {
        REQUIRE(scene.engine.render(out.data(), 1024));
    }

    u64 renderAllocs = 0;
    u64 renderFrees = 0;
    u64 commandAllocs = 0;
    for (u32 tick = 0; tick < 300; ++tick) {
        {
            alloccount::Scope cmd;
            scene.churn(tick);
            commandAllocs += cmd.allocations();
        }
        alloccount::Scope scope;
        const auto r = scene.engine.render(out.data(), 1024); // 256 블록 4 개 (블록 나누기 경로)
        renderAllocs += scope.allocations();
        renderFrees += scope.deallocations();
        REQUIRE(r);
    }
    CHECK(renderAllocs == 0);
    CHECK(renderFrees == 0);
    CHECK(commandAllocs == 0); // Source · 버스 · 리스너 명령도 큐 복사뿐
    for (f32 s : out) {
        REQUIRE(std::isfinite(s));
        REQUIRE(std::abs(s) <= 1.f);
    }
    CHECK(scene.engine.stats().droppedCommands == 0);
    CHECK(scene.engine.stats().activeVoices > 0);
}

TEST_CASE("realtime: odd block sizes and mono output also allocate nothing") {
    for (u32 block : {64u, 97u, 512u, 1024u}) {
        EngineConfig c = rtConfig(BackendKind::Offline, block);
        c.channels = static_cast<u16>(block == 97u ? 1 : 2);
        Scene scene(c);
        REQUIRE(scene.engine.start());
        scene.build(40);
        std::vector<f32> out(static_cast<usize>(c.channels) * 777);
        REQUIRE(scene.engine.render(out.data(), 777));
        bool ok = true;
        u64 allocs = 0;
        u64 frees = 0;
        {
            alloccount::Scope scope; // doctest 단언은 밖에서 (단언 자체가 할당할 수 있다)
            for (int i = 0; i < 50; ++i) {
                ok = scene.engine.render(out.data(), 777).has_value() && ok;
            }
            allocs = scope.allocations();
            frees = scope.deallocations();
        }
        REQUIRE(ok);
        CHECK_MESSAGE(allocs == 0, "block ", block);
        CHECK_MESSAGE(frees == 0, "block ", block);
    }
}

TEST_CASE("realtime: null backend audio thread allocates nothing in steady state") {
    Scene scene(rtConfig(BackendKind::Null, 256));
    REQUIRE(scene.engine.start());
    REQUIRE(scene.engine.backendKind() == BackendKind::Null);
    scene.build(128);
    // 데움 — 오디오 스레드의 첫 콜백 (스레드 로컬 초기화 등) 을 지나게
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    const u64 before = scene.engine.stats().callbacks;
    REQUIRE(before > 0);

    alloccount::watchOtherThreads(std::this_thread::get_id());
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(800);
    u32 tick = 0;
    while (std::chrono::steady_clock::now() < end) {
        scene.churn(tick++);
        scene.engine.update();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const u64 other = alloccount::otherThreadAllocations();
    alloccount::stopWatchingOtherThreads();

    const EngineStats st = scene.engine.stats();
    CHECK(other == 0);
    CHECK(st.callbacks > before + 50); // 800 ms ≈ 150 콜백 (5.33 ms 주기)
    CHECK(st.droppedCommands == 0);
    MESSAGE("null backend: callbacks=", st.callbacks, " p99=", st.p99CallbackUs, "us max=", st.maxCallbackUs,
            "us overruns=", st.overruns, " ticks=", tick);
    scene.engine.stop();
}

TEST_CASE("realtime: sustained command churn against a running backend drops nothing") {
    Scene scene(rtConfig(BackendKind::Null, 256));
    REQUIRE(scene.engine.start());
    scene.build(64);
    // 큐 (8192) 를 넘지 않도록 1 주기에 ~1000 개씩 — 3 초 동안 약 60 만 개
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    u64 sent = 0;
    u32 tick = 0;
    while (std::chrono::steady_clock::now() < end) {
        for (int k = 0; k < 14; ++k) {
            scene.churn(tick++);
            sent += scene.sources.size() + 4;
        }
        scene.engine.update();
        std::this_thread::sleep_for(std::chrono::milliseconds(6));
    }
    const EngineStats st = scene.engine.stats();
    MESSAGE("churn: commands=", sent, " callbacks=", st.callbacks, " dropped=", st.droppedCommands);
    CHECK(st.droppedCommands == 0);
    CHECK(scene.engine.state() == EngineState::Running);
    scene.engine.stop();
}
