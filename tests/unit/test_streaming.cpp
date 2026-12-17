// 스트리밍 · 메타데이터 · 설정 가능한 명령 큐 · 배치 명령 · 지연 진단 · 실시간 무할당 시험.
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>
#include <vector>

#include <sonoryta/audio.hpp>

#include "AllocationCounter.hpp"

using namespace sonoryta;

namespace {

// 테스트용 WAV 바이트 생성 (모노 또는 스테레오, 정현파)
std::vector<u8> makeTestWav(u32 sampleRate, u16 channels, u64 frames, f32 freqHz = 440.f) {
    std::vector<f32> pcm(static_cast<usize>(frames) * channels);
    for (u64 f = 0; f < frames; ++f) {
        const f32 s = 0.5f * std::sin(2.f * 3.14159265f * freqHz * static_cast<f32>(f) / static_cast<f32>(sampleRate));
        for (u16 c = 0; c < channels; ++c) {
            pcm[static_cast<usize>(f) * channels + c] = s;
        }
    }
    auto enc = encodeWav(InterleavedView<const f32>{pcm.data(), static_cast<u32>(frames), channels}, sampleRate,
                         ChannelLayout::defaultFor(channels), SampleFormat::F32);
    REQUIRE(enc);
    return std::move(*enc);
}

// 느린/오류 디코더 시뮬레이션 (언더런 정책 검증용)
class FailingOrSlowDecoder final : public AudioDecoder {
public:
    FailingOrSlowDecoder(u32 rate, u16 ch, u64 total, bool failOnRead, u32 delayMs)
        : m_fail(failOnRead), m_delayMs(delayMs) {
        m_info.codec = "test-pcm";
        m_info.container = ContainerFormat::Wav;
        m_info.sampleRate = rate;
        m_info.layout = ChannelLayout::defaultFor(ch);
        m_info.sourceFormat = SampleFormat::F32;
        m_info.frames = total;
    }

    const StreamInfo& info() const noexcept override { return m_info; }
    u64 position() const noexcept override { return m_pos; }

    Result<void> seek(u64 frame) override {
        m_pos = std::min(frame, m_info.frames);
        return {};
    }

    Result<u64> read(f32* interleaved, u64 frames) override {
        if (m_delayMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(m_delayMs));
        }
        if (m_fail) {
            return makeError(ErrorCode::IoError, "simulated decoder failure");
        }
        if (m_pos >= m_info.frames) {
            return u64{0};
        }
        const u64 n = std::min(frames, m_info.frames - m_pos);
        const u16 ch = m_info.channels();
        for (u64 i = 0; i < n; ++i) {
            const f32 v = 0.25f;
            for (u16 c = 0; c < ch; ++c) {
                interleaved[i * ch + c] = v;
            }
        }
        m_pos += n;
        return n;
    }

private:
    StreamInfo m_info;
    u64 m_pos = 0;
    bool m_fail = false;
    u32 m_delayMs = 0;
};

} // namespace

TEST_CASE("codec: detects Ogg Vorbis vs Ogg Opus and reads metadata without full decode") {
    const std::vector<u8> opusHead = {'O', 'g', 'g', 'S', 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                      0,   0,   0,   0,   0, 0, 0, 0, 0, 0, 1, 19, 'O', 'p', 'u', 's',
                                      'H', 'e', 'a', 'd'};
    const std::vector<u8> vorbisHead = {'O', 'g', 'g', 'S', 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                        0,   0,   0,   0,   0, 0, 0, 0, 0, 0, 1, 30, 0x01, 'v', 'o', 'r',
                                        'b', 'i', 's'};
    CHECK(detectContainer(opusHead) == ContainerFormat::Ogg);
    CHECK(detectCodecKind(opusHead) == CodecKind::Opus);
    CHECK(detectContainer(vorbisHead) == ContainerFormat::Ogg);
    CHECK(detectCodecKind(vorbisHead) == CodecKind::Vorbis);
    CHECK(codecAvailable(CodecKind::Wav));

    auto wav = makeTestWav(48000, 2, 4800);
    auto meta = readMetadataMemory(wav);
    REQUIRE(meta);
    CHECK(meta->sampleRate == 48000);
    CHECK(meta->channels == 2);
    CHECK(meta->frames == 4800);
    CHECK(meta->durationSeconds == doctest::Approx(0.1).epsilon(1e-3));
}

TEST_CASE("streaming: sequential playback, seek, loop, and zero-allocation offline render") {
    EngineConfig cfg;
    cfg.backend = BackendKind::Offline;
    cfg.sampleRate = 48000;
    cfg.channels = 2;
    cfg.bufferSize = 256;
    cfg.masterLimiter = false;
    AudioEngine engine(cfg);
    REQUIRE(engine.start());

    auto wav = makeTestWav(48000, 2, 48000 * 2, 440.f); // 2 초
    StreamConfig sc;
    sc.bufferFrames = 16384;
    sc.lowWatermarkFrames = 4096;
    sc.highWatermarkFrames = 12288;
    sc.readChunkFrames = 2048;
    sc.prefetch = true;
    auto sh = engine.openStreamFromMemory(wav, sc, "tone-stream");
    REQUIRE(sh);
    CHECK(engine.streamCount() == 1);
    CHECK(engine.streamingMemoryUsed() > 0);
    auto meta = engine.streamMetadata(*sh);
    REQUIRE(meta);
    CHECK(meta->frames == 96000);

    Source src = engine.createStreamSource(*sh);
    REQUIRE(src.valid());
    CHECK(src.stream() == *sh);
    src.play();

    // 오프라인 렌더 경로에서 스트리밍 재생 중 힙 할당 0 · 해제 0 확인
    std::vector<f32> out(2 * 256);
    f32 maxAbs = 0.f;
    u64 allocs = 0;
    u64 frees = 0;
    {
        alloccount::Scope scope;
        for (int i = 0; i < 20; ++i) {
            REQUIRE(engine.render(out.data(), 256));
            for (f32 v : out) {
                maxAbs = std::max(maxAbs, std::fabs(v));
            }
        }
        allocs = scope.allocations();
        frees = scope.deallocations();
    }
    CHECK(allocs == 0);
    CHECK(frees == 0);
    CHECK(maxAbs > 0.1f);
    CHECK(src.position() > 0);

    // Seek 테스트 (Epoch 기반 stale buffer rejection)
    src.seek(48000);
    // 오디오 스레드가 epoch clear 를 수행하도록 몇 블록 렌더 + 워커 리필 대기
    for (int i = 0; i < 5; ++i) {
        REQUIRE(engine.render(out.data(), 256));
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(src.position() >= 48000);

    // Loop 테스트
    src.setLoop(true);
    src.setLoopRegion(0, 8192);
    src.seek(7000);
    for (int i = 0; i < 20; ++i) {
        REQUIRE(engine.render(out.data(), 256));
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    CHECK(src.playing());

    // 재생 중 스트림 닫기 → 안전하게 멈추고 update() 에서 메모리 회수
    engine.closeStream(*sh);
    REQUIRE(engine.render(out.data(), 256));
    engine.update();
    CHECK(engine.streamCount() == 0);
    CHECK(engine.streamingMemoryUsed() == 0);
}

TEST_CASE("streaming: enforces memory budget and handles multiple concurrent streams") {
    EngineConfig cfg;
    cfg.backend = BackendKind::Offline;
    cfg.streamingMemoryBudgetBytes = 512 * 1024; // 512 KiB 엄격한 예산
    AudioEngine engine(cfg);
    REQUIRE(engine.start());

    auto wav = makeTestWav(48000, 2, 24000, 330.f);
    StreamConfig sc;
    sc.bufferFrames = 16384; // ~131 KiB + scratch ~32 KiB ≈ 164 KiB
    sc.readChunkFrames = 4096;
    sc.highWatermarkFrames = 12288;

    std::vector<StreamHandle> handles;
    bool hitBudget = false;
    for (int i = 0; i < 8; ++i) {
        auto h = engine.openStreamFromMemory(wav, sc, "s");
        if (h) {
            handles.push_back(*h);
        } else {
            CHECK(h.error().code == ErrorCode::OutOfMemory);
            hitBudget = true;
            break;
        }
    }
    CHECK(hitBudget);
    CHECK(!handles.empty());
    CHECK(engine.streamingMemoryUsed() <= engine.streamingMemoryBudget());

    // 모두 닫고 렌더 + update 후 예산 회복
    for (auto h : handles) {
        engine.closeStream(h);
    }
    std::vector<f32> out(2 * 256);
    REQUIRE(engine.render(out.data(), 256));
    engine.update();
    CHECK(engine.streamingMemoryUsed() == 0);
}

TEST_CASE("streaming: underrun policy Error marks stream failed on buffer underrun") {
    EngineConfig cfg;
    cfg.backend = BackendKind::Offline;
    AudioEngine engine(cfg);
    REQUIRE(engine.start());

    auto dec = std::make_unique<FailingOrSlowDecoder>(48000, 2, 48000, true, 0);
    StreamConfig sc;
    sc.prefetch = false;
    sc.underrunPolicy = UnderrunPolicy::Error;
    auto sh = engine.openStream(std::move(dec), sc, "fail-stream");
    REQUIRE(sh);

    Source src = engine.createStreamSource(*sh);
    src.play();
    std::vector<f32> out(2 * 256);
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    REQUIRE(engine.render(out.data(), 256));
    auto st = engine.streamStats(*sh);
    REQUIRE(st);
    CHECK(st->state == StreamState::Error);
}

TEST_CASE("command queue: configurable capacity, batch submission, coalescing, and latency diagnostics") {
    EngineConfig cfg;
    cfg.backend = BackendKind::Offline;
    cfg.commandQueueCapacity = 512;
    cfg.maxVoices = 32;
    AudioEngine engine(cfg);
    REQUIRE(engine.start());

    const auto s0 = engine.stats();
    CHECK(s0.commandQueueCapacity == 511); // 512 - 1

    std::vector<f32> tone(4800, 0.2f);
    auto clip = engine.createClip(tone, 48000, 1, "c");
    REQUIRE(clip);
    Source src = engine.createSource(*clip);
    REQUIRE(src.valid());

    // Batch coalescing: 동일 보이스에 Volume 3회 → 2회 병합, Play/Stop 은 보존
    CommandBatch batch;
    CHECK(batch.play(src.handle()));
    CHECK(batch.setVolume(src.handle(), 0.2f));
    CHECK(batch.setVolume(src.handle(), 0.5f));
    CHECK(batch.setVolume(src.handle(), 0.8f));
    CHECK(batch.setPitch(src.handle(), 1.2f));
    CHECK(batch.setPitch(src.handle(), 1.5f));
    // 무효 핸들은 부분 실패로 보고
    CHECK(batch.setVolume(VoiceHandle{999, 1}, 0.5f));
    Listener l;
    l.volume = 0.9f;
    CHECK(batch.setListener(l));
    l.volume = 1.0f;
    CHECK(batch.setListener(l));

    const BatchResult br = engine.submitBatch(batch, true);
    CHECK(br.failed == 1);
    CHECK(br.coalesced == 4); // Volume 2 + Pitch 1 + Listener 1
    CHECK(br.submitted == 4); // Play + Volume + Pitch + Listener
    CHECK(br.overflowed == 0);

    std::vector<f32> out(2 * 256);
    for (int i = 0; i < 10; ++i) {
        REQUIRE(engine.render(out.data(), 256));
    }

    const EngineStats st = engine.stats();
    CHECK(st.callbacks == 10);
    CHECK(st.minCallbackUs <= st.maxCallbackUs);
    CHECK(st.p50CallbackUs <= st.p99CallbackUs);
    CHECK(st.p99CallbackUs <= st.p999CallbackUs);
    CHECK(st.audibleVoices >= 1);
    CHECK(st.acknowledgedCommands > 0);
    CHECK(st.coalescedCommands >= 4);
}
