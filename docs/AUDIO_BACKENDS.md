# 오디오 백엔드 가이드 (AUDIO_BACKENDS)

Sonoryta는 OS 오디오 API 헤더를 `src/backend/<os>/` 내부로 완전히 격리하며, 공개 헤더에 플랫폼 종속 헤더를 노출하지 않는다.

## 1. 지원 백엔드 및 검증 상태

| 백엔드 | 플랫폼 | 구현 상태 | 검증 상태 | 비고 |
|---|---|---|---|---|
| **WASAPI** | Windows x64 | 구현 완료 | **실제 물리 장치 검증 완료** | Shared, `IAudioClient3` 저지연 공유 모드, Exclusive (+Shared 폴백), Event-driven, MMCSS "Pro Audio", 장치 열거/변경/분실 복구 |
| **ALSA** | Linux | 구현 완료 | 플랫폼 컴파일/실기 상태는 완료 보고 참조 | `dlopen("libasound.so.2")` (dev 헤더 없이 빌드 가능), hw/sw params 협상, XRUN/Suspend 복구, 장치 열거 |
| **PulseAudio** | Linux | 구현 완료 | 플랫폼 컴파일/실기 상태는 완료 보고 참조 | `dlopen("libpulse-simple.so.0")`, 데스크톱 Linux 및 `pipewire-pulse` 호환 경로 지원 |
| **PipeWire (Native)** | Linux | 미구현 (`Unsupported`) | 차단 (외부 libpipewire 의존성) | PulseAudio 호환 경로와 명확히 구분하여 보고 |
| **CoreAudio** | macOS | 구현 완료 | **실기 미검증** (macOS 장비 없음) | AudioUnit (`HALOutput`/`DefaultOutput`), 장치 열거, 기본 장치 변경/생존 리스너, Apple Silicon/x64 호환 |
| **Null** | 전체 | 구현 완료 | **검증 완료** | 타이머 기반 헤드리스 백엔드 (실제 소리 없음) |
| **Offline** | 전체 | 구현 완료 | **검증 완료** | 결정적 오프라인 렌더 (`AudioEngine::render`) |

## 2. 자동 선택 정책 (`BackendKind::Default`)

- **Windows**: WASAPI
- **Linux**: PulseAudio 시도 → 불가 시 ALSA
- **macOS**: CoreAudio
- **폴백**: `EngineConfig::fallbackToNull = true`(기본값)일 때 장치 열기에 실패하면 `Null` 백엔드로 전환하고 `engine.lastWarning()`에 실제 오디오 출력이 없음을 명확히 기록한다.

## 3. Windows WASAPI 배타 모드 주의사항

`EngineConfig::exclusiveMode = true`는 `AUDCLNT_SHAREMODE_EXCLUSIVE`로 장치를 열며, 지원 형식(F32 → S32 → S24 → S16)을 `IsFormatSupported`로 협상한다.
- **주의**: 배타 모드는 OS 믹서를 우회하므로 **다른 애플리케이션의 오디오 출력을 차단**할 수 있다.
- 배타 모드 초기화에 실패하면 `EngineConfig::fallbackToShared = true`(기본값)일 때 공유 모드로 자동 폴백한다.

## 4. 장치 복구 (Device Recovery)

- 기본 장치 변경(예: 헤드셋/USB DAC/Bluetooth 오디오 연결·해제) 또는 장치 손실 발생 시 백엔드가 원자 플래그를 설정한다.
- 제어 스레드에서 주기적으로 호출되는 `AudioEngine::update()`가 백엔드를 닫고 재초기화하며, 복구 실패 시 `EngineState::DeviceLost` 상태에서 1초 간격으로 재시도한다.
- 복구 과정에서 클립, 스트림, 소스, 버스 트리 상태는 유지된다.
- Bluetooth 오디오 출력은 v0.2.0에서 OS의 일반 출력 장치로 취급하며, Bluetooth 프로토콜/코덱 자체 구현은 후속 버전 범위이다.
