# 스레딩 및 동시성 모델 (THREADING)

Sonoryta는 실시간 오디오 콜백의 결정적 실행과 무잠금 통신을 위해 명확한 스레드 경계를 유지한다.

## 1. 스레드 역할 분리

| 스레드 | 소유자 | 수행 작업 | 금지 사항 |
|---|---|---|---|
| **제어 스레드 (Control Thread)** | 애플리케이션 (단일 스레드 계약) | `AudioEngine`, `Source`, `CommandBatch`, 클립/스트림 열기·닫기, `update()`, 통계 조회 | 여러 스레드에서 외부 직렬화 없이 동시 호출 금지 |
| **오디오 스레드 (Audio Thread)** | OS 오디오 백엔드 (WASAPI/ALSA/Pulse/CoreAudio/Null) | `EngineImpl::callback` → `Mixer::drainCommands` → `Mixer::render` | 힙 할당/해제, 블로킹 락, 파일/네트워크 I/O, 로그, 예외, 공용 JobSystem 동기 대기 |
| **스트리밍 워커 스레드 (1~4개)** | `StreamingScheduler` | 파일/메모리 읽기, `AudioDecoder::read`/`seek`, `AudioRingBuffer::write` | 오디오 스레드 블로킹, 무제한 스레드 생성 금지 |
| **장치 알림 스레드** | OS (WASAPI COM MTA / CoreAudio Property Listener) | 장치 손실(`m_lost`) 및 기본 장치 변경(`m_defaultChanged`) 원자 플래그 설정 | 콜백 내 블로킹 복구 금지 (실제 재초기화는 제어 스레드 `update()`에서 수행) |

## 2. 통신 채널과 메모리 오더링

1. **제어 → 오디오 (`CommandQueue`)**:
   - 런타임 설정 가능 용량(`EngineConfig::commandQueueCapacity`, 2의 거듭제곱, 기본 8,192)의 잠금 없는 SPSC 링 큐.
   - 생산자(제어)는 `m_head`(release)만 쓰고, 소비자(오디오)는 `m_tail`(release)만 쓴다.
   - `Command`는 64바이트 POD 복사 전용 구조체이다.
   - 오디오 스레드가 비활성화(`start()` 전, `stop()` 후)일 때는 제어 스레드가 큐를 거치지 않고 `Mixer::applyCommand`를 직접 호출한다.

2. **오디오 → 제어 (원자 공개 상태)**:
   - `VoicePublic::stateGen`: `(generation << 8) | PublishedState` (`release`/`acquire`).
   - `VoicePublic::position`, `BusPublic::{peak, rms, hold, clipped}`, `CallbackHistogram`: 모두 `is_always_lock_free` 컴파일 타임 검증을 통과한 atomic 변수만 사용.
   - `appliedCommands`: 렌더 블록 끝에서 `release`로 공개하여, 제어 스레드가 직전 명령의 반영 여부를 경합 없이 판별할 수 있다.

3. **스트리밍 워커 → 오디오 (`StreamRuntime`)**:
   - PCM 데이터: `AudioRingBuffer` (SPSC 무잠금, 생산자=워커, 소비자=오디오 스레드).
   - Seek 동기화: 3단계 Epoch 프로토콜(`requestedEpoch` → `clearedEpoch` → `producedEpoch`)로 오직 오디오 스레드만 `ring.clear()`를 호출하도록 하여 SPSC 계약을 유지하고 Stale PCM 재생을 차단한다.

4. **지연 자원 해제 (Deferred Resource Release)**:
   - `unloadClip()` / `closeStream()` 호출 시 제어 스레드는 객체를 `deferred` / `deferredStreams` 목록으로 옮기고 순번과 함께 `ClipRelease` / `StreamRelease` 명령을 전송한다.
   - 오디오 스레드가 해당 자원을 참조하는 보이스를 정지하고 `m_clipAck` / `m_streamAck`를 공개하면, 제어 스레드의 `update()`가 안전하게 메모리를 해제한다.

## 3. 일반 목적 JobSystem과의 경계

Axiontela v0.3.0의 `JobSystem`은 일반 CPU 병렬 작업에 최적화되어 있으나, 파일 I/O 블로킹이 공용 워커를 점유하거나 실시간 오디오 스레드와 우선순위 역전을 일으킬 수 있다. 따라서 Sonoryta v0.2.0은 오디오 콜백에서 `JobSystem`을 호출하지 않으며, 스트리밍 I/O 및 디코딩을 전용 유한 워커 풀(`StreamingScheduler`, 기본 2스레드)로 격리한다.
