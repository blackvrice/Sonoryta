# 개발 기록

## 2026-12-10: v0.1.0

1. **분석**: Sandbox · Axiontela · Serivexa · Nexoryta · Cytoryta · Dynamoryta · GraphicsSDK 의 소스를 읽었다. 오디오 코드는 Sandbox 에만 있다 (`foundation/audio`, `platform/audio`). 나머지는 의존하지 않기로 했다. 분류: [ARCHITECTURE.md](docs/ARCHITECTURE.md) 1 장.
2. **기반**: CMake (C++23 — Axiontela 의 `std::expected` 때문), Ninja Multi-Config 프리셋. Axiontela 는 Sandbox 와 같은 `AxiontelaDependency.cmake` + 잠금 파일로 연결했다. `build.cmd` 는 vcvars64 안에서 cmake/ctest 를 부른다 (ASCII · CRLF — cmd 가 UTF-8 배치 파일을 잘못 읽었다).
3. **구현** 순서: DSP → Core (형식 · 버퍼 · 변환) → 코덱 (Sandbox 디코더 포팅 · 확장) → 엔진 · 믹서 → 백엔드 (Null · Offline · WASAPI).
4. **시험**에서 찾은 결함: 도플러 부호, 컴프레서 인자 순서 · 감지 방식, 블록 안 페이드 램프, 새 목소리의 시작 이득. 고친 뒤 Debug · Release 모두 통과.
5. **예제 실행**: `play()` 직후 `playing()` 이 false 인 경합을 찾았다. 적용 순번 공개와 기대 상태로 고쳤고 회귀 시험을 넣었다.
6. **벤치마크**: 처음 결과의 두 왜곡 (비정규 수 · 명령 큐 넘침) 을 찾아 측정 방법을 고쳤다. 목소리 10,000 개를 전부 믹스하는 것은 한 코어로 실시간이 안 됨을 확인했다. [BENCHMARKS.md](docs/BENCHMARKS.md)
7. **패키지**: 설치 규칙 · `SonorytaConfig` (Axiontela 자동 해석) · `tools/package.cmake` · 소비자 시험 · `SonorytaDependency.cmake` 를 만들고, PACKAGE 모드를 file:// 잠금 파일로 끝까지 확인했다.
8. **ASan**: 미리 빌드된 Axiontela 와 링크가 실패했다 (`annotate_*`). 컨테이너 주석을 끈 뒤 통과.

작업 방식: 기능별 로컬 커밋, 원격 · push 없음, Sandbox 는 건드리지 않음.


## 2026-12-17 — v0.1.1 안정화 및 v0.2.0 Platform & Streaming 개발 완료

- **v0.1.1**: `AudioEngine::recover()`의 `fallbackToNull` 복원 버그 수정, 실시간 atomic `is_always_lock_free` 컴파일 타임 검증, `SonorytaDSPTargets.cmake` 분리(DSP 단독 소비 시 Axiontela 미의존), `BUILD_SHARED_LIBS=ON` 검증, `AGENTS.md` 작성.
- **v0.2.0**:
  - Axiontela v0.3.0 연동 (`Memory::BudgetResource`, `Collections`, `Threading`)
  - Windows WASAPI 개선 (`IAudioClient3` 저지연 공유 모드, Exclusive Mode + Shared 폴백, 장치 메타데이터 확장)
  - Linux ALSA / PulseAudio (`dlopen`) 및 macOS CoreAudio AudioUnit 백엔드 구현
  - 긴 파일 스트리밍(`AudioStream`, `StreamingScheduler`, Epoch Seek & Stale Buffer Rejection, Loop, `UnderrunPolicy`, 메모리 예산)
  - `CodecKind` / `detectCodecKind` (Ogg Vorbis vs Opus 구분), 비디코딩 `AudioMetadata` 조회
  - 런타임 설정 가능한 `CommandQueue`, `CommandBatch` + 안전한 Coalescing, `EngineStats` 지연 진단 확장
  - Windows x64 Debug/Release/ASan/Shared/WASAPI/Fuzz 전체 통과, `Sonoryta-0.2.0-windows-x64-msvc.zip` 생성 및 Full/Core/DSP-only 소비자 검증 통과.
