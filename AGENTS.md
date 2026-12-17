# AGENTS.md — Sonoryta Audio SDK 개발 가이드

이 문서는 AI 에이전트와 개발자가 Sonoryta 저장소를 빠르게 이해하고 안전하게 작업하기 위한 규칙과 기준을 정리한다.

## 1. 프로젝트 개요

- **이름**: Sonoryta (Cross-Platform High-Performance Real-Time Audio SDK)
- **네임스페이스**: `sonoryta` (DSP는 `sonoryta::dsp`, 내부 구현은 `sonoryta::detail`)
- **언어 / 빌드**: C++23, CMake 3.28+, Ninja Multi-Config
- **공식 CMake 타깃**:
  - `Sonoryta::DSP` — 표준 라이브러리만 의존 (Axiontela 불필요)
  - `Sonoryta::Core` — 형식, 버퍼, 링 버퍼, 표본 변환, 채널 믹스, 코덱 레지스트리, WAV, 메타데이터 (`Axiontela::Base`, `Axiontela::IO`)
  - `Sonoryta::Audio` — 엔진, 믹서, 버스, 소스, 스트리밍, 3D 공간 음향, 진단, 백엔드 (`Sonoryta::Core`, `Sonoryta::DSP`, `Axiontela::Math`, `Axiontela::Threading`, `Axiontela::Diagnostics`)
- **필수 외부 SDK**: `Axiontela` (`axiontela.lock.json`에 버전 및 SHA-256 고정)
- **의존 금지**: Graphoryta, Interforyta, Nexoryta, Cytoryta, Dynamoryta, Thesoryta, Serivexa 등 다른 자체 SDK에 필수 의존성을 추가하지 않는다.

## 2. 절대 규칙: 실시간 오디오 안전성 (Real-Time Audio Safety)

오디오 콜백 경로(`EngineImpl::callback` → `Mixer::drainCommands` → `Mixer::render`)에서는 다음을 **절대 금지**한다.

- 힙 할당 / 해제 (`new`, `delete`, `malloc`, `std::vector` 재할당, `std::string` 생성, `Result`/`Error` 생성)
- 블로킹 뮤텍스 / 조건 변수 / 블로킹 대기
- 파일 I/O, 네트워크 I/O, 로깅 (`axiontela::log::*`)
- 예외 throw (`noexcept` 유지)
- 무한 루프 또는 비바운드 작업
- 스레드 생성 또는 공용 JobSystem 동기 완료 대기

모든 실시간 경로 변경 후에는 반드시 `tests/realtime/test_realtime.cpp`로 0 할당 / 0 해제를 검증한다.

## 3. 빌드 및 테스트 명령 (Windows MSVC)

`build.cmd`는 Visual Studio 개발자 환경(`vcvars64`)을 자동으로 로드한다.

```powershell
# 구성
.\build.cmd --preset windows-msvc

# 빌드 (Debug / Release)
.\build.cmd --build --preset windows-msvc-debug
.\build.cmd --build --preset windows-msvc-release

# 테스트
.\build.cmd ctest --preset windows-msvc-debug --output-on-failure
.\build.cmd ctest --preset windows-msvc-release --output-on-failure

# ASan
.\build.cmd --preset windows-msvc-asan
.\build.cmd --build --preset windows-msvc-asan-debug
.\build.cmd ctest --preset windows-msvc-asan-debug -LE device --output-on-failure

# 바이너리 패키지 및 소비자 검증
.\build.cmd -DPRESET=windows-msvc -P tools/package.cmake
.\build.cmd -DPACKAGE_DIR=out/packages/Sonoryta-<ver>-windows-x64-msvc -P tools/test_consumer.cmake
```

## 4. 디렉토리 구조

- `include/sonoryta/` — 공개 헤더 (`core`, `format`, `buffer`, `codec`, `dsp`, `engine`, `spatial`, `backend`)
- `src/` — 구현 소스 (OS 백엔드 헤더는 `src/backend/<os>/` 내부로 격리, 공개 헤더 노출 금지)
- `tests/` — `unit`, `realtime`, `device`, `fuzz`, `consumer`
- `benchmarks/` — `bench_mixer`, `bench_dsp`, `bench_streaming`
- `cmake/` — 컴파일러 설정, 설치/export, `AxiontelaDependency.cmake`, `SonorytaDependency.cmake`
- `tools/` — `package.cmake`, `test_consumer.cmake`
- `docs/` — 아키텍처, API, 실시간 안전성, 스레딩, 스트리밍, 백엔드, 벤치마크, 로드맵

자세한 파일 색인은 [docs/SOURCE_MAP.md](docs/SOURCE_MAP.md)를 참고한다.

## 5. Git 및 문서 정책

- 모든 대화, 문서, 주석은 한국어로 명확하게 작성한다.
- 기능 단위 커밋을 유지하며, 승인 없이 push / merge / release 공개를 수행하지 않는다.
- 실행하지 않은 테스트나 측정하지 않은 벤치마크 수치를 성공 또는 실측 결과로 기록하지 않는다.
- 외부 저장소(`Sandbox`, `Axiontela` 등)는 읽기 전용으로만 참조하고 무단 수정하지 않는다.
