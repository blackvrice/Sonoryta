#pragma once
// 내부: 스트리밍 런타임 및 백그라운드 스케줄러 (Sonoryta::Audio).
//
// 스레드 안전 및 실시간 안전 계약:
// - StreamRuntime::readFrames() 는 오디오 스레드에서만 호출되며 100% 무할당 · 무잠금 · noexcept 이다.
// - AudioRingBuffer 의 생산자는 StreamingScheduler 워커(스트림별 직렬화), 소비자는 오디오 스레드이다.
// - Seek 시 Epoch 프로토콜 (requestedEpoch → clearedEpoch → producedEpoch) 로 stale PCM 을 완전히 차단한다.
// - 스트리밍 메모리 예산은 Axiontela::BudgetResource 로 추적한다.

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <axiontela/memory/TrackingResource.hpp>

#include "sonoryta/buffer/AudioRingBuffer.hpp"
#include "sonoryta/codec/Codec.hpp"
#include "sonoryta/engine/AudioStream.hpp"

namespace sonoryta::detail {

struct StreamRuntime {
    std::string name;
    AudioMetadata metadata;
    u32 sampleRate = 48'000;
    u16 channels = 2;
    u64 totalFrames = 0;

    StreamConfig config;
    AudioRingBuffer ring;
    std::vector<f32> decodeScratch; // 워커 전용 사전 할당 버퍼
    std::unique_ptr<AudioDecoder> decoder;
    usize memoryBytes = 0;

    // Epoch 기반 Seek 동기화 (SPSC 무잠금)
    std::atomic<u32> requestedEpoch{1};
    std::atomic<u32> clearedEpoch{1};
    std::atomic<u32> producedEpoch{1};
    std::atomic<u64> pendingSeekFrame{0};
    std::atomic<u64> positionFrame{0};

    // 상태 및 제어 플래그
    std::atomic<bool> consumerActive{false}; // 오디오 스레드가 이 스트림을 소비 중인가
    std::atomic<bool> cancelled{false};
    std::atomic<bool> eos{false};
    std::atomic<bool> failed{false};
    std::atomic<bool> loop{false};
    std::atomic<u64> loopStart{0};
    std::atomic<u64> loopEnd{0};
    std::atomic<bool> inWorker{false}; // 한 스트림을 두 워커가 동시에 디코드하지 않도록 보장

    // 통계 (오디오 스레드 / 워커 → 제어 스레드)
    std::atomic<u64> underrunCount{0};
    std::atomic<u64> seekCount{0};
    std::atomic<u64> decodeCalls{0};
    std::atomic<u64> totalDecodeNs{0};
    std::atomic<u64> maxDecodeNs{0};

    // 페이드 언더런 정책용 (오디오 스레드 전용)
    f32 underrunGain = 1.f;
    bool wasUnderrun = false;

    StreamRuntime(std::unique_ptr<AudioDecoder> dec, const StreamConfig& cfg, std::string streamName);

    // 오디오 스레드 전용 (무할당 · 무잠금 · noexcept).
    // 실제로 채운 유효 프레임 수와 underrun 여부를 반환한다.
    struct ReadResult {
        u32 frames = 0;
        bool underrun = false;
        bool ended = false;
        bool error = false;
    };
    ReadResult readFrames(f32* interleavedOut, u32 frames) noexcept;

    [[nodiscard]] StreamStats stats(StreamState currentState) const noexcept;
};

class StreamingScheduler {
public:
    StreamingScheduler(usize memoryBudgetBytes, u32 workerCount);
    ~StreamingScheduler();

    StreamingScheduler(const StreamingScheduler&) = delete;
    StreamingScheduler& operator=(const StreamingScheduler&) = delete;

    // 메모리 예산을 확인하고 StreamRuntime 을 생성한다. 예산 초과 시 OutOfMemory 반환.
    [[nodiscard]] Result<std::shared_ptr<StreamRuntime>> createStream(std::unique_ptr<AudioDecoder> decoder,
                                                                      const StreamConfig& config,
                                                                      std::string_view name);

    void registerStream(std::shared_ptr<StreamRuntime> stream);
    void unregisterStream(const StreamRuntime* stream);
    void releaseMemory(usize bytes) noexcept;

    void requestSeek(StreamRuntime& stream, u64 frame) noexcept;
    void setLoop(StreamRuntime& stream, bool loop, u64 startFrame, u64 endFrame) noexcept;
    void wake() noexcept;
    void shutdown() noexcept;

    // 동기 프리페치 (openStream 시 초기 버퍼 채우기)
    void prefetch(StreamRuntime& stream);

    [[nodiscard]] usize memoryUsed() const noexcept { return m_memoryUsed.load(std::memory_order_relaxed); }
    [[nodiscard]] usize memoryBudget() const noexcept { return m_budget.budgetBytes(); }
    [[nodiscard]] u64 totalDecodeCalls() const noexcept { return m_totalDecodeCalls.load(std::memory_order_relaxed); }
    [[nodiscard]] u64 totalDecodeNs() const noexcept { return m_totalDecodeNs.load(std::memory_order_relaxed); }

private:
    void workerLoop(u32 workerIndex);
    bool serviceStream(StreamRuntime& s);
    void decodeStep(StreamRuntime& s, u32 targetFrames);

    axiontela::BudgetResource m_budget;
    std::atomic<usize> m_memoryUsed{0};
    std::atomic<u64> m_totalDecodeCalls{0};
    std::atomic<u64> m_totalDecodeNs{0};

    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_stop = false;
    std::vector<std::shared_ptr<StreamRuntime>> m_streams;
    std::vector<std::thread> m_workers;
};

} // namespace sonoryta::detail
