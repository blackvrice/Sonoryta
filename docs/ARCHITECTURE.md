# Sonoryta 아키텍처

## 1. 기존 저장소 분석과 재사용 분류

로컬 체크아웃 (`E:/source/*`) 의 실제 소스를 읽고 나눴다. "재사용" = 그대로 쓰거나 옮김, "개선" = 출발점으로 쓰되 다시 씀, "신규" = Sonoryta 에서 새로 만듦.

| 저장소 | 오디오 관련 내용 | Sonoryta 와의 관계 |
|---|---|---|
| **Sandbox** (Genesyra) | `foundation/audio/WavDecoder` (137 줄, PCM 8/16/24/32 · float32), `platform/common/Audio.hpp` (`IAudioBackend` — 버스 4 개 고정, 2D 위치 패닝), `platform/audio/MixerAudioBackend` (뮤텍스로 보호하는 소프트웨어 믹서), `NullAudioBackend`, 장치 (`WaveOutDevice` winmm 60 ms · `AlsaDevice` · `AudioQueueDevice`), `apps/client/presentation/PackSounds` (게임 쪽 소리 팩) | 오디오의 출발점. 디코더 · 믹서 규칙 (가운데 단위 이득 등파워 패닝 등) 을 가져와 **개선**. 게임 전용 PackSounds 는 Sandbox 에 남는다 |
| **Axiontela** | 오디오 없음. Base (Result · Error · Handle · 정수 형식) · Math (Vec3) · Threading (SpscQueue · 스레드 이름) · Diagnostics (log) · IO | **필수 의존성으로 재사용** (기능 중복 구현 안 함). 오디오 콜백 안에서는 실시간 안전한 것만: SpscQueue 의 tryPop, Vec3 연산 |
| **Serivexa** | 직렬화 SDK. 오디오 없음 | 의존하지 않음 (v0.2 의 사운드 뱅크 · 설정 저장에서 검토) |
| **Nexoryta** | 네트워크 SDK. 오디오 없음 (음성 채팅 없음) | 의존하지 않음 |
| **Cytoryta** | ECS SDK. 오디오 컴포넌트 없음 | 의존하지 않음. ECS 연결 (AudioSource 컴포넌트) 은 Sandbox 쪽 어댑터로 [계획] |
| **Dynamoryta** | 물리 SDK (충돌 · 재질). 오디오 없음 | 의존하지 않음. 충돌 소리 (재질 → 클립) 는 게임 쪽에서 |
| **GraphicsSDK** | 그래픽 SDK (`gfx`). 오디오 없음 | 의존하지 않음 |

### 구성 요소별 분류

| 구성 요소 | 분류 | 근거 |
|---|---|---|
| WAV 디코더 | **개선** (Sandbox `WavDecoder` 포팅) | 형식 판별 · 청크 걷기 규칙은 유지. 추가: WAVE_FORMAT_EXTENSIBLE, 1~32 채널, float64, LIST/INFO 메타데이터, 스트리밍 read/seek, 거짓 크기 방어, NaN → 0. RF64 는 Unsupported 로 명확히 거절 |
| WAV 인코더 · 코덱 레지스트리 · ByteSource | **신규** | Sandbox 에 없음 |
| 믹서 | **개선** (Sandbox `MixerAudioBackend` 규칙) | Sandbox 는 뮤텍스를 오디오 스레드와 공유하고 `play` 가 할당한다 → 잠금 없는 명령 큐 · 미리 할당한 목소리로 다시 씀. 패닝 관례 (등파워 × √2 → 가운데 단위 이득) 는 그대로 |
| 버스 | **개선** | 고정 4 버스 (Master/Sfx/Ambient/Ui) → 임의 트리 (순환 거절), 솔로 · 뮤트 · 램프 볼륨 · 측정 |
| 백엔드 인터페이스 | **개선** | `IAudioBackend` (믹서 + 장치가 한 덩어리) → 장치만 맡는 `AudioBackend` (렌더 콜백 함수 포인터) |
| Null 백엔드 | **개선** | 진행만 하던 것 → 실제 주기로 콜백을 부르는 스레드 (시간 의존 코드를 장치 없이 시험) |
| Offline 백엔드 | **신규** | 결정적 렌더 (`AudioEngine::render`) |
| WASAPI 백엔드 | **신규** | Sandbox 는 waveOut (60 ms). 공유 모드 · 이벤트 구동 · 장치 변경 · 분실 복구 |
| 3D (거리 모델 · 도플러) | **신규** | Sandbox 는 2D 패닝뿐 |
| DSP 라이브러리 | **신규** | Sandbox 에 없음 |
| ALSA · CoreAudio 장치 | **재사용 예정** (v0.2) | Sandbox `AlsaDevice` · `AudioQueueDevice` 를 새 `AudioBackend` 형태로 옮긴다 |

## 2. 계층 · 의존성

```
Sonoryta::Audio  ── 엔진 · 믹서 · 버스 · 소스 · 3D · 백엔드
   │  PUBLIC: Core, DSP, Axiontela::Math        PRIVATE: Axiontela::Threading, Diagnostics, Threads, (ole32, avrt)
Sonoryta::Core   ── 형식 · 버퍼 · 변환 · 채널 믹스 · 링 버퍼 · 코덱
   │  PUBLIC: Axiontela::Base                   PRIVATE: Axiontela::IO
Sonoryta::DSP    ── 표준 라이브러리만 (Axiontela 없이도 쓸 수 있음 — 소비자 시험 consumer_dsp 가 확인)
```

순환 없음. 공개 헤더가 Axiontela 를 드러내는 곳은 `Result/Error/Handle` (Core) 와 `Vec3` (Audio) 뿐이다.

## 3. 스레드 모델

| 스레드 | 하는 일 | 금지 |
|---|---|---|
| 제어 (게임 · 앱) | 클립 적재 · 소스/버스 조작 · `update()` · 통계 읽기 | 없음 (단, `AudioEngine` 과 그 `Source` 는 한 제어 스레드에서만) |
| 오디오 (백엔드 소유) | `EngineImpl::callback` → 명령 비우기 → 믹스 → 공개 | 할당 · 잠금 · 예외 · 로그 · 시스템 호출 |
| WASAPI COM 스레드 | 장치 열기 · 알림 (`IMMNotificationClient`) | — |

### 제어 → 오디오: 명령 큐
- `axiontela::threading::SpscQueue<Command, 8192>`. `Command` 는 64 바이트 POD (복사만).
- 콜백마다 최대 `kMaxCommandsPerCallback` 개를 적용한다.
- 큐가 가득 차면 명령을 버리고 `EngineStats::droppedCommands` 를 올린다. 실행 중에 수천 개의 목소리를 한꺼번에 설정하면 이렇게 된다 (벤치마크에서 확인). 장면은 `start()` 전에 만들거나 여러 프레임에 나눠 보낸다.
- 오디오 스레드가 없을 때 (start 전 · stop 뒤 · Offline 에서 render 밖) 는 제어 스레드가 바로 적용한다.

### 오디오 → 제어: 원자 변수
- 목소리마다 `stateGen = (generation << 8) | state` 와 `position`. 버스마다 피크 · RMS · 홀드 · 클립 수.
- 적용한 명령 수 (`appliedCommands`) 를 목소리 상태와 함께 render 끝에 공개한다. 제어 쪽은 `play()/pause()/stop()` 이 적용될 때까지 기대 상태를 돌려준다. 그래서 `play()` 바로 뒤의 `playing()` 은 경합 없이 true 다.

### 자원 수명
- 클립 (`ClipData`) 은 만든 뒤 바뀌지 않는다. 지우기는 늦춘다: 제어 쪽이 `ClipRelease` 명령을 순번과 함께 보낸다 → 오디오 스레드가 그 목소리들을 멈추고 순번을 확인 (`clipAck`) → `update()` 가 실제로 해제한다.
- 핸들은 세대 번호를 갖는다 (지운 버스 · 끝난 원샷의 핸들은 무효가 된다).
- `Source` 는 `weak_ptr<EngineImpl>` 을 가진다. 엔진보다 오래 살아도 안전하다 (메서드가 아무 일도 하지 않는다).

## 4. 믹서 (블록마다)

1. 버스 버퍼 비우기
2. `selectAudible(n)`: 목소리마다 이번 블록 첫 · 끝 이득 (볼륨 램프 · 페이드 · 거리 · 패닝 · 리스너 볼륨 · 버스 가청성) 과 도플러 피치를 계산한다. 가상화 대상을 고른다:
   - 무음 (뮤트 포함)
   - 3D 감쇠가 `virtualizeBelowDb` 아래
   - `maxAudibleVoices` 초과 (우선순위 → 크기, `nth_element`)
3. 목소리 렌더: 선형 · 3차 보간, 루프 구간, 예약 시작 (표본 정확), 블록 안 이득 직선 램프. 페이드가 블록 중간에 끝나면 램프도 거기서 끝난다. 가상 목소리는 위치만 진행한다.
4. 버스: 자식 → 부모 순 (위상 정렬, 순환 거절). 램프 볼륨 · 측정 · 부모에 더하기. 신호 없는 버스는 건너뛴다.
5. 마스터: 측정 (리미터 앞에서 클립 수를 센다) → 피크 리미터 (−0.3 dBFS) → NaN · Inf 정리 → 출력 채널 배치 (모노 · 스테레오 · 그 이상은 앞 L/R).

## 5. 백엔드

| 백엔드 | 상태 | 비고 |
|---|---|---|
| WASAPI (Windows) | 구현 · 실제 장치에서 시험 | 공유 모드, 이벤트 구동, `AUTOCONVERTPCM`, float32, MMCSS "Pro Audio". 기본 장치 변경 · 장치 분실 → `update()` 가 1 초마다 다시 연다. 공유 모드라 실제 주기는 장치가 정한다 (시험한 장치 10 ms) |
| Null | 구현 · 시험 | `sleep_until` 로 주기를 맞춘다 |
| Offline | 구현 · 시험 | `AudioEngine::render` 가 콜백을 직접 부른다 |
| ALSA · PulseAudio · CoreAudio | [계획 v0.2] | Linux · macOS 는 지금 Null · Offline 만 |
| WASAPI 배타 모드 | [계획] | |

`EngineConfig::fallbackToNull` (기본 켜짐): 기본 장치를 열 수 없으면 Null 로 시작하고 `lastWarning()` 에 이유를 남긴다.

## 6. 오류 처리

- 실패할 수 있는 공개 API 는 `Result<T>` (`std::expected<T, axiontela::Error>`) 를 돌려준다. 오류 코드 · 메시지 · 문맥 · 시스템 코드를 담는다.
- 오디오 스레드에서는 오류를 만들지 않는다. 대신 상태와 카운터로 알린다: 장치 분실 → `EngineState::DeviceLost`, 버린 명령 → `droppedCommands`, 처리 초과 → `overruns`.
- 예외: 제어 쪽 할당 실패 (`std::bad_alloc`) 만 밖으로 나간다.
