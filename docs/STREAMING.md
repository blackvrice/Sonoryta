# 오디오 스트리밍 아키텍처 (STREAMING)

v0.2.0에서 추가된 긴 오디오 파일 스트리밍 재생 파이프라인의 설계와 사용 계약을 설명한다.

## 1. 파이프라인 구조

```text
Audio File / Memory (ByteSource)
          ↓
Background Streaming Scheduler (전용 유한 워커 1~4개)
          ↓
AudioDecoder::read / seek (사전 할당 decodeScratch)
          ↓
Preallocated AudioRingBuffer (SPSC 무잠금, 프레임 단위)
          ↓
Real-Time Audio Mixer (무할당 · 무잠금 readFrames)
          ↓
Audio Device Backend
```

## 2. 버퍼 관리 및 워터마크

`StreamConfig`를 통해 스트림별 버퍼 동작을 제어한다.

- `bufferFrames` (기본 32,768): 사전 할당 PCM 링 버퍼 용량.
- `lowWatermarkFrames` (기본 8,192): 잔여 프레임이 이 이하로 내려가면 스케줄러가 우선적으로 충전한다.
- `highWatermarkFrames` (기본 24,576): 이 이상 채워지면 생산자 측에서 Backpressure를 적용해 디코딩을 일시 중단한다.
- `readChunkFrames` (기본 4,096): 백그라운드 워커가 1회 `AudioDecoder::read`로 읽는 프레임 수.
- `prefetch` (기본 `true`): `openStream` 시점에 초기 버퍼를 미리 채워 즉시 재생 지연을 줄인다.

## 3. Underrun 정책 (`UnderrunPolicy`)

오디오 콜백은 데이터를 기다리기 위해 절대 블로킹되지 않는다. 버퍼가 부족하면 초기화되지 않은 메모리를 출력하지 않고 설정된 정책을 적용한다.

| 정책 | 동작 |
|---|---|
| `Silence` | 부족한 구간을 0(무음)으로 채움 |
| `FadeOutIn` (기본) | 언더런 직전/복구 직후 32프레임 짧은 페이드로 클릭음 완화 |
| `HoldPosition` | 재생 위치를 유지한 채 무음 출력 |
| `Error` | 스트림 상태를 `StreamState::Error`로 전환하고 보이스 정지 |

## 4. Epoch 기반 Seek 및 Stale Buffer Rejection

Seek 이전에 디코딩되어 링 버퍼에 남아 있던 PCM이 Seek 이후 잘못 재생되는 것을 방지하기 위해 3단계 Epoch 프로토콜을 사용한다.

1. 제어 스레드가 `Source::seek()` / `seekSeconds()` 호출 → `pendingSeekFrame` 기록 및 `requestedEpoch` 증가.
2. 오디오 스레드가 다음 블록에서 `clearedEpoch != requestedEpoch`를 감지 → 스스로 `ring.clear()` 실행 후 `clearedEpoch = requestedEpoch` 공개. (`producedEpoch != requestedEpoch` 동안 무음 출력으로 Stale PCM 차단).
3. 백그라운드 워커가 `clearedEpoch == requestedEpoch`를 확인 → `decoder->seek(target)` 실행 후 `producedEpoch = requestedEpoch` 공개 및 새 위치부터 디코딩 재개.

## 5. 메모리 예산 (`streamingMemoryBudgetBytes`)

`EngineConfig::streamingMemoryBudgetBytes` (기본 64 MiB)와 `Axiontela::BudgetResource`를 사용해 모든 활성 스트림의 링 버퍼 및 스크래치 버퍼 메모리 합계를 제한한다. 예산을 초과하는 `openStream` 호출은 `ErrorCode::OutOfMemory`를 반환하며, `closeStream` + `update()`로 지연 해제가 완료되면 예산이 회수된다.

## 6. 사용 예제

```cpp
StreamConfig sc;
sc.bufferFrames = 32768;
sc.loop = true;
auto stream = engine.openStream("bgm_long.wav", sc);
if (stream) {
    Source bgm = engine.createStreamSource(*stream);
    bgm.setVolume(0.7f);
    bgm.play();
    // Seek 및 통계 조회
    bgm.seekSeconds(30.0);
    if (auto st = engine.streamStats(*stream)) {
        // st->bufferedFrames, st->underrunCount, st->averageDecodeUs
    }
}
```
