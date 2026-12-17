#include "engine/StreamScheduler.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>

#include <axiontela/threading/Thread.hpp>

namespace sonoryta {

std::string_view streamStateName(StreamState state) noexcept {
    switch (state) {
    case StreamState::Closed: return "closed";
    case StreamState::Opening: return "opening";
    case StreamState::Buffering: return "buffering";
    case StreamState::Playing: return "playing";
    case StreamState::Paused: return "paused";
    case StreamState::Stopped: return "stopped";
    case StreamState::EndOfStream: return "end-of-stream";
    case StreamState::Error: return "error";
    }
    return "?";
}

std::string_view underrunPolicyName(UnderrunPolicy policy) noexcept {
    switch (policy) {
    case UnderrunPolicy::Silence: return "silence";
    case UnderrunPolicy::FadeOutIn: return "fade-out-in";
    case UnderrunPolicy::HoldPosition: return "hold-position";
    case UnderrunPolicy::Error: return "error";
    }
    return "?";
}

namespace detail {

namespace {
using Clock = std::chrono::steady_clock;

StreamConfig sanitizeConfig(StreamConfig c) noexcept {
    c.bufferFrames = std::clamp<u32>(c.bufferFrames, 1024, 1'048'576);
    c.readChunkFrames = std::clamp<u32>(c.readChunkFrames, 256, c.bufferFrames / 2);
    c.highWatermarkFrames = std::clamp<u32>(c.highWatermarkFrames, c.readChunkFrames, c.bufferFrames);
    c.lowWatermarkFrames = std::clamp<u32>(c.lowWatermarkFrames, 256, c.highWatermarkFrames);
    return c;
}

usize estimateStreamBytes(u16 channels, const StreamConfig& cfg) noexcept {
    const usize ringBytes = static_cast<usize>(cfg.bufferFrames) * channels * sizeof(f32);
    const usize scratchBytes = static_cast<usize>(cfg.readChunkFrames) * channels * sizeof(f32);
    return ringBytes + scratchBytes + sizeof(StreamRuntime);
}
} // namespace

StreamRuntime::StreamRuntime(std::unique_ptr<AudioDecoder> dec, const StreamConfig& cfg, std::string streamName)
    : name(std::move(streamName)),
      metadata(dec->info().toMetadata()),
      sampleRate(dec->info().sampleRate == 0 ? 48'000 : dec->info().sampleRate),
      channels(std::clamp<u16>(dec->info().channels(), 1, 8)),
      totalFrames(dec->info().frames),
      config(sanitizeConfig(cfg)),
      ring(channels, config.bufferFrames),
      decodeScratch(static_cast<usize>(config.readChunkFrames) * channels, 0.f),
      decoder(std::move(dec)),
      memoryBytes(estimateStreamBytes(channels, config)) {
    loop.store(config.loop, std::memory_order_relaxed);
    loopStart.store(config.loopStartFrame, std::memory_order_relaxed);
    loopEnd.store(config.loopEndFrame, std::memory_order_relaxed);
}

StreamRuntime::ReadResult StreamRuntime::readFrames(f32* interleavedOut, u32 frames) noexcept {
    ReadResult res{};
    if (frames == 0) {
        return res;
    }
    const usize ch = channels;
    const u32 reqEpoch = requestedEpoch.load(std::memory_order_acquire);
    if (clearedEpoch.load(std::memory_order_relaxed) != reqEpoch) {
        ring.clear();
        clearedEpoch.store(reqEpoch, std::memory_order_release);
    }

    if (failed.load(std::memory_order_acquire)) {
        std::memset(interleavedOut, 0, static_cast<usize>(frames) * ch * sizeof(f32));
        res.error = true;
        return res;
    }

    // 워커가 새 epoch 로 seek 를 완료하기 전에는 stale 데이터를 읽지 않고 무음 반환
    if (producedEpoch.load(std::memory_order_acquire) != reqEpoch) {
        std::memset(interleavedOut, 0, static_cast<usize>(frames) * ch * sizeof(f32));
        res.underrun = true;
        wasUnderrun = true;
        underrunGain = 0.f;
        return res;
    }

    const u32 got = ring.read(interleavedOut, frames);
    res.frames = got;

    if (got > 0) {
        const u64 prevPos = positionFrame.load(std::memory_order_relaxed);
        u64 nextPos = prevPos + got;
        if (loop.load(std::memory_order_relaxed)) {
            const u64 ls = loopStart.load(std::memory_order_relaxed);
            const u64 le = loopEnd.load(std::memory_order_relaxed);
            const u64 end = (le > ls && (totalFrames == 0 || le <= totalFrames)) ? le : totalFrames;
            if (end > ls && nextPos >= end) {
                nextPos = ls + ((nextPos - ls) % (end - ls));
            }
        }
        positionFrame.store(nextPos, std::memory_order_release);
    }

    if (got < frames) {
        const usize tailSamples = static_cast<usize>(frames - got) * ch;
        std::memset(interleavedOut + static_cast<usize>(got) * ch, 0, tailSamples * sizeof(f32));
        if (eos.load(std::memory_order_acquire) && ring.availableRead() == 0) {
            res.ended = true;
        } else {
            res.underrun = true;
            underrunCount.fetch_add(1, std::memory_order_relaxed);
            if (config.underrunPolicy == UnderrunPolicy::Error) {
                failed.store(true, std::memory_order_release);
                res.error = true;
            } else if (config.underrunPolicy == UnderrunPolicy::FadeOutIn && got > 0) {
                // 마지막 일부 프레임을 부드럽게 0 으로 감쇠
                const u32 fadeN = std::min<u32>(got, 32);
                for (u32 i = 0; i < fadeN; ++i) {
                    const f32 g = 1.f - static_cast<f32>(i + 1) / static_cast<f32>(fadeN);
                    const u32 f = got - fadeN + i;
                    for (usize c = 0; c < ch; ++c) {
                        interleavedOut[f * ch + c] *= g;
                    }
                }
                underrunGain = 0.f;
            }
            wasUnderrun = true;
        }
    } else if (wasUnderrun) {
        wasUnderrun = false;
        if (config.underrunPolicy == UnderrunPolicy::FadeOutIn) {
            const u32 fadeN = std::min<u32>(frames, 32);
            for (u32 i = 0; i < fadeN; ++i) {
                const f32 g = static_cast<f32>(i + 1) / static_cast<f32>(fadeN);
                for (usize c = 0; c < ch; ++c) {
                    interleavedOut[i * ch + c] *= g;
                }
            }
        }
        underrunGain = 1.f;
    }
    return res;
}

StreamStats StreamRuntime::stats(StreamState currentState) const noexcept {
    StreamStats s;
    s.state = failed.load(std::memory_order_acquire) ? StreamState::Error
              : (eos.load(std::memory_order_acquire) && ring.availableRead() == 0) ? StreamState::EndOfStream
                                                                                    : currentState;
    s.sampleRate = sampleRate;
    s.channels = channels;
    s.bufferedFrames = ring.availableRead();
    s.capacityFrames = ring.capacity();
    s.positionFrame = positionFrame.load(std::memory_order_acquire);
    s.totalFrames = totalFrames;
    s.underrunCount = underrunCount.load(std::memory_order_relaxed);
    s.overrunCount = ring.overflowFrames();
    s.seekCount = seekCount.load(std::memory_order_relaxed);
    s.decodeCalls = decodeCalls.load(std::memory_order_relaxed);
    const u64 totNs = totalDecodeNs.load(std::memory_order_relaxed);
    if (s.decodeCalls > 0) {
        s.averageDecodeUs = static_cast<f64>(totNs) / static_cast<f64>(s.decodeCalls) / 1000.0;
    }
    s.maxDecodeUs = static_cast<f64>(maxDecodeNs.load(std::memory_order_relaxed)) / 1000.0;
    s.memoryBytes = memoryBytes;
    return s;
}

StreamingScheduler::StreamingScheduler(usize memoryBudgetBytes, u32 workerCount)
    : m_budget(memoryBudgetBytes == 0 ? 64 * 1024 * 1024 : memoryBudgetBytes) {
    const u32 n = std::clamp<u32>(workerCount, 1, 4);
    m_workers.reserve(n);
    for (u32 i = 0; i < n; ++i) {
        m_workers.emplace_back([this, i] { workerLoop(i); });
    }
}

StreamingScheduler::~StreamingScheduler() {
    shutdown();
}

Result<std::shared_ptr<StreamRuntime>> StreamingScheduler::createStream(std::unique_ptr<AudioDecoder> decoder,
                                                                        const StreamConfig& config,
                                                                        std::string_view name) {
    if (!decoder) {
        return makeError(ErrorCode::InvalidArgument, "stream: null decoder");
    }
    const StreamConfig cfg = sanitizeConfig(config);
    const u16 ch = std::clamp<u16>(decoder->info().channels(), 1, 8);
    const usize needed = estimateStreamBytes(ch, cfg);

    // Axiontela::BudgetResource 로 예산 검증 (실제 할당 없이 예산 잔량 확인 후 atomic 예약)
    const usize limit = m_budget.budgetBytes();
    usize cur = m_memoryUsed.load(std::memory_order_relaxed);
    while (true) {
        if (cur + needed > limit) {
            return makeError(ErrorCode::OutOfMemory,
                             std::format("streaming memory budget exceeded ({} + {} > {} bytes)", cur, needed, limit),
                             "streaming");
        }
        if (m_memoryUsed.compare_exchange_weak(cur, cur + needed, std::memory_order_acq_rel,
                                               std::memory_order_relaxed)) {
            break;
        }
    }

    auto rt = std::make_shared<StreamRuntime>(std::move(decoder), cfg, std::string(name));
    if (cfg.prefetch) {
        prefetch(*rt);
    }
    return rt;
}

void StreamingScheduler::registerStream(std::shared_ptr<StreamRuntime> stream) {
    {
        std::lock_guard lock(m_mutex);
        m_streams.push_back(std::move(stream));
    }
    m_cv.notify_all();
}

void StreamingScheduler::unregisterStream(const StreamRuntime* stream) {
    if (stream == nullptr) {
        return;
    }
    {
        std::lock_guard lock(m_mutex);
        std::erase_if(m_streams, [stream](const std::shared_ptr<StreamRuntime>& s) { return s.get() == stream; });
    }
    // 워커가 해당 스트림을 처리 중이면 끝날 때까지 잠깐 대기
    while (stream->inWorker.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
}

void StreamingScheduler::releaseMemory(usize bytes) noexcept {
    usize cur = m_memoryUsed.load(std::memory_order_relaxed);
    while (cur >= bytes && !m_memoryUsed.compare_exchange_weak(cur, cur - bytes, std::memory_order_acq_rel,
                                                               std::memory_order_relaxed)) {}
}

void StreamingScheduler::requestSeek(StreamRuntime& stream, u64 frame) noexcept {
    const u64 clamped = stream.totalFrames > 0 ? std::min(frame, stream.totalFrames) : frame;
    stream.pendingSeekFrame.store(clamped, std::memory_order_relaxed);
    stream.positionFrame.store(clamped, std::memory_order_release);
    stream.eos.store(false, std::memory_order_release);
    stream.failed.store(false, std::memory_order_release);
    stream.seekCount.fetch_add(1, std::memory_order_relaxed);
    stream.requestedEpoch.fetch_add(1, std::memory_order_release);
    wake();
}

void StreamingScheduler::setLoop(StreamRuntime& stream, bool loop, u64 startFrame, u64 endFrame) noexcept {
    stream.loopStart.store(startFrame, std::memory_order_relaxed);
    stream.loopEnd.store(endFrame, std::memory_order_relaxed);
    stream.loop.store(loop, std::memory_order_release);
    if (loop) {
        stream.eos.store(false, std::memory_order_release);
    }
    wake();
}

void StreamingScheduler::wake() noexcept {
    m_cv.notify_all();
}

void StreamingScheduler::shutdown() noexcept {
    {
        std::lock_guard lock(m_mutex);
        if (m_stop) {
            return;
        }
        m_stop = true;
        for (auto& s : m_streams) {
            s->cancelled.store(true, std::memory_order_release);
        }
        m_streams.clear();
    }
    m_cv.notify_all();
    for (auto& t : m_workers) {
        if (t.joinable()) {
            t.join();
        }
    }
    m_workers.clear();
}

void StreamingScheduler::prefetch(StreamRuntime& stream) {
    if (stream.cancelled.load(std::memory_order_acquire) || stream.failed.load(std::memory_order_acquire)) {
        return;
    }
    decodeStep(stream, stream.config.highWatermarkFrames);
}

void StreamingScheduler::decodeStep(StreamRuntime& s, u32 targetBuffered) {
    while (!s.cancelled.load(std::memory_order_acquire) && !s.failed.load(std::memory_order_acquire)) {
        if (s.requestedEpoch.load(std::memory_order_acquire) != s.producedEpoch.load(std::memory_order_relaxed)) {
            return; // 새 seek 요청이 들어왔다 — 즉시 중단
        }
        const u32 buffered = s.ring.availableRead();
        if (buffered >= targetBuffered) {
            return;
        }
        const u32 space = s.ring.availableWrite();
        if (space == 0) {
            return;
        }
        u32 want = std::min({space, targetBuffered - buffered, s.config.readChunkFrames});
        const bool isLoop = s.loop.load(std::memory_order_acquire);
        const u64 ls = s.loopStart.load(std::memory_order_relaxed);
        const u64 le = s.loopEnd.load(std::memory_order_relaxed);
        const u64 effectiveEnd = (isLoop && le > ls && (s.totalFrames == 0 || le <= s.totalFrames)) ? le : s.totalFrames;

        if (isLoop && effectiveEnd > ls) {
            const u64 pos = s.decoder->position();
            if (pos >= effectiveEnd) {
                if (!s.decoder->seek(ls)) {
                    s.failed.store(true, std::memory_order_release);
                    return;
                }
            }
            const u64 rem = effectiveEnd - s.decoder->position();
            if (rem < want) {
                want = static_cast<u32>(rem);
            }
        }
        if (want == 0) {
            return;
        }

        const auto t0 = Clock::now();
        auto got = s.decoder->read(s.decodeScratch.data(), want);
        const u64 ns = static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count());

        s.decodeCalls.fetch_add(1, std::memory_order_relaxed);
        s.totalDecodeNs.fetch_add(ns, std::memory_order_relaxed);
        u64 prevMax = s.maxDecodeNs.load(std::memory_order_relaxed);
        while (ns > prevMax && !s.maxDecodeNs.compare_exchange_weak(prevMax, ns, std::memory_order_relaxed)) {}
        m_totalDecodeCalls.fetch_add(1, std::memory_order_relaxed);
        m_totalDecodeNs.fetch_add(ns, std::memory_order_relaxed);

        if (!got) {
            s.failed.store(true, std::memory_order_release);
            return;
        }
        if (*got > 0) {
            (void)s.ring.write(s.decodeScratch.data(), static_cast<u32>(*got));
        }
        if (*got == 0 || (isLoop && effectiveEnd > ls && s.decoder->position() >= effectiveEnd)) {
            if (isLoop && s.decoder->supportsSeek()) {
                if (!s.decoder->seek(ls)) {
                    s.failed.store(true, std::memory_order_release);
                    return;
                }
                if (*got == 0) {
                    // 빈 파일 무한 루프 방지
                    s.eos.store(true, std::memory_order_release);
                    return;
                }
            } else {
                s.eos.store(true, std::memory_order_release);
                return;
            }
        }
    }
}

bool StreamingScheduler::serviceStream(StreamRuntime& s) {
    if (s.cancelled.load(std::memory_order_acquire) || s.failed.load(std::memory_order_acquire)) {
        return false;
    }

    // 1. Pending Seek 처리 (Epoch 프로토콜)
    const u32 reqEpoch = s.requestedEpoch.load(std::memory_order_acquire);
    if (s.producedEpoch.load(std::memory_order_relaxed) != reqEpoch) {
        if (!s.consumerActive.load(std::memory_order_acquire)) {
            // 오디오 스레드가 아직 소비 중이 아니면 워커가 안전하게 비울 수 있다
            s.ring.clear();
            s.clearedEpoch.store(reqEpoch, std::memory_order_release);
        }
        if (s.clearedEpoch.load(std::memory_order_acquire) != reqEpoch) {
            return false; // 오디오 스레드가 다음 블록에서 clear 할 때까지 대기
        }
        const u64 target = s.pendingSeekFrame.load(std::memory_order_relaxed);
        if (s.decoder->supportsSeek()) {
            if (!s.decoder->seek(target)) {
                s.failed.store(true, std::memory_order_release);
                return true;
            }
        }
        s.eos.store(false, std::memory_order_release);
        s.producedEpoch.store(reqEpoch, std::memory_order_release);
        decodeStep(s, s.config.highWatermarkFrames);
        return true;
    }

    // 2. 버퍼 충전 (highWatermark 미만이고 eos 가 아닐 때)
    if (!s.eos.load(std::memory_order_acquire) && s.ring.availableRead() < s.config.highWatermarkFrames) {
        decodeStep(s, s.config.highWatermarkFrames);
        return true;
    }
    return false;
}

void StreamingScheduler::workerLoop(u32 workerIndex) {
    (void)axiontela::threading::setCurrentThreadName(std::format("sonoryta-stream-{}", workerIndex));
    while (true) {
        std::shared_ptr<StreamRuntime> chosen;
        {
            std::unique_lock lock(m_mutex);
            m_cv.wait_for(lock, std::chrono::milliseconds(4), [&] {
                if (m_stop) {
                    return true;
                }
                for (const auto& s : m_streams) {
                    if (s->cancelled.load(std::memory_order_relaxed) || s->failed.load(std::memory_order_relaxed) ||
                        s->inWorker.load(std::memory_order_relaxed)) {
                        continue;
                    }
                    const bool needSeek = s->requestedEpoch.load(std::memory_order_acquire) !=
                                          s->producedEpoch.load(std::memory_order_relaxed);
                    const bool needFill = !s->eos.load(std::memory_order_acquire) &&
                                          s->ring.availableRead() < s->config.highWatermarkFrames;
                    if (needSeek || needFill) {
                        return true;
                    }
                }
                return false;
            });
            if (m_stop) {
                return;
            }
            // 우선순위: pending seek > 버퍼 잔여 비율이 가장 낮은 스트림
            f64 bestScore = 2.0;
            for (const auto& s : m_streams) {
                if (s->cancelled.load(std::memory_order_relaxed) || s->failed.load(std::memory_order_relaxed)) {
                    continue;
                }
                if (s->inWorker.load(std::memory_order_acquire)) {
                    continue;
                }
                const bool needSeek = s->requestedEpoch.load(std::memory_order_acquire) !=
                                      s->producedEpoch.load(std::memory_order_relaxed);
                const bool needFill = !s->eos.load(std::memory_order_acquire) &&
                                      s->ring.availableRead() < s->config.highWatermarkFrames;
                if (!needSeek && !needFill) {
                    continue;
                }
                const f64 ratio = needSeek ? -1.0
                                           : static_cast<f64>(s->ring.availableRead()) /
                                                 static_cast<f64>(std::max<u32>(s->ring.capacity(), 1));
                if (ratio < bestScore) {
                    bestScore = ratio;
                    chosen = s;
                }
            }
            if (chosen) {
                bool expected = false;
                if (!chosen->inWorker.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
                    chosen.reset();
                }
            }
        }
        if (chosen) {
            (void)serviceStream(*chosen);
            chosen->inWorker.store(false, std::memory_order_release);
        }
    }
}

} // namespace detail
} // namespace sonoryta
