# Changelog

[SemVer](https://semver.org/) 을 따른다. 0.x 동안은 MINOR 가 바뀌면 API · ABI 가 바뀔 수 있다.

## [0.2.0] — 2026-12-17

플랫폼 백엔드 확장, 긴 파일 스트리밍, 설정 가능한 명령 큐, 배치 API, 지연 진단 강화 및 Axiontela v0.3.0 연동.

### 추가
- **Axiontela v0.3.0 연동**: `axiontela.lock.json` 업그레이드 (`Memory::BudgetResource`, `Collections`, `Threading` 연결).
- **오디오 스트리밍 (`AudioStream` / `StreamingScheduler`)**:
  - `openStream`, `openStreamFromMemory`, `closeStream`, `createStreamSource`, `streamStats`, `streamMetadata`
  - 사전 할당 PCM 링 버퍼(`AudioRingBuffer`), 워터마크(Low/High) 기반 백프레셔, 전용 유한 백그라운드 워커 풀
  - 3단계 Epoch 프로토콜 기반 Seek 및 Stale Buffer Rejection, Loop / Loop Region 지원
  - `UnderrunPolicy` (`Silence`, `FadeOutIn`, `HoldPosition`, `Error`)
  - `Axiontela::BudgetResource` 기반 `streamingMemoryBudgetBytes` 예산 관리 및 초과 시 `OutOfMemory` 반환
- **플랫폼 백엔드 확장**:
  - Windows WASAPI: `IAudioClient3` 저지연 공유 모드, Exclusive Mode (`IsFormatSupported` 포맷 협상 및 Shared 폴백), 확장 `DeviceInfo`/`StreamFormat`
  - Linux ALSA (`dlopen("libasound.so.2")`) 및 PulseAudio (`dlopen("libpulse-simple.so.0")`) 백엔드 구현
  - macOS CoreAudio AudioUnit (`HALOutput`/`DefaultOutput`) 백엔드 구현 (실기 미검증)
- **코덱 및 메타데이터**:
  - `CodecKind` 및 `detectCodecKind` (Ogg 컨테이너 내 Vorbis vs Opus 구분)
  - `AudioMetadata`, `readMetadataFile`, `readMetadataMemory` (전체 디코딩 없이 헤더/태그 조회, 크기 상한 적용)
- **명령 큐 및 배치 API**:
  - 런타임 설정 가능한 Lock-free SPSC `CommandQueue` (`EngineConfig::commandQueueCapacity`)
  - `CommandBatch` 및 `AudioEngine::submitBatch()` (부분 실패/오버플로 보고, Play/Stop 보존형 안전한 파라미터 Coalescing)
- **지연 진단 확장**:
  - `EngineStats`: `minCallbackUs`, `p999CallbackUs`, `estimatedOutputLatencyMs`, `bufferedFrames`, `audibleVoices`, `backendErrors`, `commandQueueCapacity/Depth/Peak`, `acknowledgedCommands`, `coalescedCommands`, `activeStreams`, `streamUnderruns`, `streamMemoryBytes`, `averageStreamDecodeUs`
- **테스트 · 벤치마크 · 문서**:
  - `tests/unit/test_streaming.cpp`, `benchmarks/bench_streaming.cpp`, `tests/consumer/core_only.cpp`, `tests/consumer_dsp/`
  - `docs/SOURCE_MAP.md`, `docs/THREADING.md`, `docs/STREAMING.md`, `docs/CODECS.md`, `docs/AUDIO_BACKENDS.md`, `docs/ABI_POLICY.md`, `docs/performance/BENCHMARK_RESULTS.md`, `docs/roadmap/VERSION_ROADMAP.md`, `docs/reports/v0.2-COMPLETION.md`

### 알려진 한계 및 조건부 항목
- 외부 압축 코덱(`FLAC`, `Vorbis`, `Opus`) 및 Native PipeWire는 검증된 외부 라이브러리/플랫폼 확보 후 선택적 모듈로 연동한다.
- Linux 및 macOS 물리 장치 실기 검증은 해당 장비 환경 확보 후 진행한다.

## [0.1.1] — 2026-12-17

v0.1.0 안정화 및 패키징 계약 보강.

### 수정 및 개선
- `AudioEngine::recover()` 에서 장치 복구 중 임시로 끈 `config.fallbackToNull` 값이 복구 후 원래 값으로 복원되지 않던 버그 수정.
- `AudioRingBuffer` 및 `Mixer` 의 실시간 공개 원자 변수(`u64`, `u32`, `f32`)에 `is_always_lock_free` 컴파일 타임 검증 추가.
- `SonorytaConfig.cmake`: `COMPONENTS DSP` 단독 소비 시 Axiontela 를 찾거나 다운로드하지 않도록 `SonorytaDSPTargets.cmake` 분리.
- `BUILD_SHARED_LIBS=ON` (Windows DLL) 빌드 및 테스트 검증 완료.
- AI 개발 효율 및 저장소 규칙 문서 `AGENTS.md` 추가.

## [0.1.0] — 2026-12-10

첫 버전 (Windows 에서 검증).

### 추가
- `Sonoryta::DSP`:
  - FFT · 창 함수 · RBJ 바이쿼드 · PolyBLEP 발진기 · 노이즈
  - 스트림 리샘플러 (선형 · 3차)
  - 엔벨로프 · 피크 리미터 · 컴프레서 · 노이즈 게이트 · 평활 값
  - SIMD 커널 · FTZ/DAZ
- `Sonoryta::Core`:
  - 오디오 형식 · 채널 배치 · 버퍼 뷰/풀 · SPSC 링 버퍼 · 표본 변환 · ITU 채널 믹스
  - 코덱 레지스트리 · WAV 디코더/인코더 (Sandbox 디코더 확장)
- `Sonoryta::Audio`:
  - 잠금 없는 엔진 · 버스 트리 · 소스 · 원샷 · 3D (거리 · 패닝 · 도플러) · 가상화 · 마스터 리미터 · 통계
  - WASAPI · Null · Offline 백엔드
- 예제 (devices · play · render), 벤치마크 (mixer · dsp).
- 설치 · export (`find_package(Sonoryta)`), 바이너리 패키지 (`tools/package.cmake`), 소비자 시험, `cmake/SonorytaDependency.cmake`.
- CI 정의 (Windows MSVC + ASan · Linux GCC · macOS). 아직 실행하지 않았다.

### 알려진 한계
[docs/reports/v0.1-COMPLETION.md](docs/reports/v0.1-COMPLETION.md) 10 항.
