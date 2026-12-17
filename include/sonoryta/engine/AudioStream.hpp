#pragma once
// 오디오 스트리밍 공개 타입 (Sonoryta::Audio) — 긴 오디오 파일의 백그라운드 디코딩 및 실시간 재생 설정/통계.
//
// 파이프라인:
//   ByteSource → Background Streaming Scheduler → AudioDecoder → Preallocated AudioRingBuffer
//              → Real-Time Audio Mixer (무할당 · 무잠금) → Audio Device

#include <string_view>

#include <sonoryta/core/Types.hpp>

namespace sonoryta {

using StreamHandle = Handle<struct StreamTag>;

enum class StreamState : u8 {
    Closed = 0,
    Opening,
    Buffering,
    Playing,
    Paused,
    Stopped,
    EndOfStream,
    Error,
};

enum class UnderrunPolicy : u8 {
    Silence = 0,   // 부족한 구간을 0(무음)으로 채움
    FadeOutIn,     // 짧은 감쇠/복귀로 클릭음 완화
    HoldPosition,  // 재생 위치를 유지한 채 무음 출력
    Error,         // 스트림 상태를 Error 로 전환하고 정지
};

[[nodiscard]] std::string_view streamStateName(StreamState state) noexcept;
[[nodiscard]] std::string_view underrunPolicyName(UnderrunPolicy policy) noexcept;

struct StreamConfig {
    u32 bufferFrames = 32'768;       // 사전 할당 PCM 링 버퍼 크기 (프레임)
    u32 lowWatermarkFrames = 8'192;  // 이 이하로 내려가면 우선 충전
    u32 highWatermarkFrames = 24'576; // 이 이상이면 백프레셔 (충전 일시 정지)
    u32 readChunkFrames = 4'096;     // 백그라운드 1 회 디코드 단위
    bool prefetch = true;            // openStream 시 초기 버퍼 미리 채우기
    UnderrunPolicy underrunPolicy = UnderrunPolicy::FadeOutIn;
    bool loop = false;
    u64 loopStartFrame = 0;
    u64 loopEndFrame = 0;            // 0 = 스트림 끝
};

struct StreamStats {
    StreamState state = StreamState::Closed;
    u32 sampleRate = 0;
    u16 channels = 0;
    u32 bufferedFrames = 0;
    u32 capacityFrames = 0;
    u64 positionFrame = 0;
    u64 totalFrames = 0;
    u64 underrunCount = 0;
    u64 overrunCount = 0;
    u64 seekCount = 0;
    u64 decodeCalls = 0;
    f64 averageDecodeUs = 0.0;
    f64 maxDecodeUs = 0.0;
    usize memoryBytes = 0;
};

} // namespace sonoryta
