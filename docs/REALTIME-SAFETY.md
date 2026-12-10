# 실시간 안전 (Real-time safety)

오디오 콜백 (`EngineImpl::callback` → `Mixer::drainCommands` → `Mixer::render`) 은 다음을 하지 않는다:

| 금지 | 어떻게 지키나 | 확인 |
|---|---|---|
| 힙 할당 · 해제 | 목소리 · 버스 · 버스 버퍼 · 후보 목록 · 히스토그램을 `start()` 전에 모두 할당. 클립 해제는 늦춰서 제어 스레드가 한다 | `tests/realtime/test_realtime.cpp`: 전역 `operator new/delete` 를 바꿔 센다 — Offline render 300 회 (128 목소리, 리샘플 · 3D · 페이드 · 루프 구간 · 버스 솔로/뮤트 · 리스너 이동) 에서 할당 0 · 해제 0. 블록 64/97/512/1024 · 모노 출력도 0. Null 백엔드의 실제 오디오 스레드를 800 ms 감시 — 할당 0 |
| 잠금 | 제어 → 오디오는 SPSC 큐, 오디오 → 제어는 원자 변수만 | 코드 검토 (뮤텍스 없음). TSan 실행은 Linux 에서 [계획] |
| 예외 | 콜백 경로의 모든 함수가 `noexcept` | 컴파일러 강제 |
| 로그 · 입출력 | 콜백 안에 `log::` 호출 없음. 장치 오류는 플래그로 넘기고 제어 스레드의 `update()` 가 기록 | 코드 검토 |
| 비정규 수 (denormal) 지연 | 콜백마다 `ScopedFlushDenormals` (FTZ/DAZ) | DSP 시험 · 벤치마크 |
| 무한 루프 · 큰 작업 | 콜백마다 명령 처리 수 상한, 목소리 수 상한 (`maxVoices`), 가청 목소리 상한 (`maxAudibleVoices`) | 벤치마크 |

제어 쪽 명령 (Source · 버스 · 리스너 조작) 도 할당하지 않는다 (같은 시험에서 0 회). `createSource` · `createClip` · `createBus` · `playOneShot` · `update` 는 할당할 수 있다. 이것들은 제어 스레드의 일이다.

## Axiontela 에서 콜백 안에 쓰는 것

| 쓰는 것 | 실시간 안전한 이유 |
|---|---|
| `threading::SpscQueue::tryPop` | 고정 크기 링, 원자 변수 두 개, 할당 없음 |
| `Vec3` 연산 (`dot` · `length` · `cross`) | 값 형식, 인라인 |

`log` · `Result/Error` (문자열 할당) · IO · Task 는 콜백 밖에서만 쓴다.

## 알려진 한계

- 큐가 가득 차면 명령을 버린다 (`droppedCommands`). 실행 중에 목소리 수천 개를 한꺼번에 설정하면 일어난다.
- `std::atomic<f32>` (버스 측정) 은 x64 MSVC 에서 잠금 없음을 가정한다. 다른 플랫폼에서는 `is_always_lock_free` 확인을 [계획] 한다.
- 지속 시간 상한은 장치 주기에 대한 처리 시간으로만 본다 (`EngineStats::overruns`). 우선순위 역전 같은 OS 쪽 원인은 측정하지 않는다.
