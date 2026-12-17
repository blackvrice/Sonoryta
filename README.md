# Sonoryta

크로스 플랫폼 C++23 실시간 오디오 SDK. 네임스페이스 `sonoryta`, CMake 타깃 `Sonoryta::DSP` · `Sonoryta::Core` · `Sonoryta::Audio`.
Sandbox (Genesyra) 의 오디오 코드 (WAV 디코더 · 소프트웨어 믹서 · Null 백엔드) 를 출발점으로, 잠금 없는 실시간 엔진으로 다시 설계했다.
기반 라이브러리 [Axiontela](../Axiontela) 는 필수 의존성이다 (버전 · SHA-256 고정 패키지).

> 상태: **v0.2.0** (Axiontela v0.3.0 연동). Windows x64 (MSVC 2022) 에서 Debug · Release · ASan · Shared Library · WASAPI 실기 · 벤치마크 · 바이너리 패키지 · Full/Core/DSP-only 소비자 검증을 완료했다.
> Linux (ALSA · PulseAudio) · macOS (CoreAudio) 백엔드는 구현되었으나 실기 장비 환경에서 아직 검증하지 않았다. [docs/roadmap/VERSION_ROADMAP.md](docs/roadmap/VERSION_ROADMAP.md)

## 무엇이 있나

| 타깃 | 내용 | 의존성 |
|---|---|---|
| `Sonoryta::DSP` | FFT · 창 함수 · RBJ 바이쿼드 · PolyBLEP 발진기 · 화이트/핑크 노이즈 · 스트림 리샘플러 (선형 · 3차) · 엔벨로프 · 피크 리미터 · 컴프레서 · 노이즈 게이트 · SIMD 커널 (SSE2 · AVX2 · NEON 자리) · 비정규 수 차단 | 표준 라이브러리만 |
| `Sonoryta::Core` | 오디오 형식 · 채널 배치 (모노~7.1) · 버퍼 뷰 · 버퍼 풀 · SPSC 링 버퍼 · 표본 형식 변환 · ITU 다운믹스 · 코덱 레지스트리 · WAV 디코더/인코더 | Axiontela Base · IO |
| `Sonoryta::Audio` | 엔진 · 믹서 · 버스 트리 (솔로/뮤트) · 소스 (루프 구간 · 피치 · 페이드 · 예약 재생) · 원샷 · 3D (거리 모델 · 패닝 · 도플러) · 목소리 가상화 · 마스터 리미터 · 측정 · 통계 · 백엔드 (WASAPI · Null · Offline) | Core · DSP · Axiontela Math · Threading · Diagnostics |

## 빠른 시작

```cpp
#include <sonoryta/audio.hpp>
using namespace sonoryta;

AudioEngine engine;                       // 기본 장치 (없으면 Null 백엔드로)
if (auto r = engine.start(); !r) { /* r.error().describe() */ }
auto clip = engine.loadClip("explosion.wav");
Source s = engine.createSource(*clip);
s.setVolume(0.8f);
s.play();
// 게임 루프 (제어 스레드):
engine.update();                          // 장치 복구 · 끝난 자원 정리
```

장치 없이 결정적으로 렌더 (서버 · CI · 회귀 시험):

```cpp
EngineConfig cfg; cfg.backend = BackendKind::Offline;
AudioEngine engine(cfg); engine.start();
std::vector<f32> out(2 * 512);
engine.render(out.data(), 512);
```

예제: [`examples/devices`](examples/devices/main.cpp) (장치 목록) · [`examples/play`](examples/play/main.cpp) (WAV 재생) · [`examples/render`](examples/render/main.cpp) (오프라인 장면 → WAV).

## 빌드

요구: CMake 3.28+, Ninja, C++23 컴파일러 (MSVC 2022 17.10+ 에서 확인). Axiontela 패키지는 처음 구성할 때 `axiontela.lock.json` 의 URL 에서 받아 SHA-256 을 확인하고 캐시한다.

```powershell
.\build.cmd --preset windows-msvc
```
```powershell
.\build.cmd --build --preset windows-msvc-release
```
```powershell
.\build.cmd ctest --preset windows-msvc-release
```

`build.cmd` 는 MSVC 개발자 환경 (vcvars64) 안에서 `cmake` / `ctest` 를 부른다. 장치 시험은 `-LE device` 로 뺄 수 있다.

## 다른 프로젝트에서 쓰기

1. 바이너리 패키지 (권장): `cmake/SonorytaDependency.cmake` 와 잠금 파일 `sonoryta.lock.json` 을 소비자 저장소에 두고

```cmake
include(cmake/SonorytaDependency.cmake)
sonoryta_dependency(MODE PACKAGE LOCKFILE ${CMAKE_SOURCE_DIR}/sonoryta.lock.json COMPONENTS Audio)
target_link_libraries(game PRIVATE Sonoryta::Audio)
```

   Axiontela 는 Sonoryta 패키지 안의 잠금 파일로 자동으로 해석된다 (소비자가 이미 같은 버전을 연결했다면 그것을 쓴다).
2. 설치된 SDK: `find_package(Sonoryta 0.1 CONFIG REQUIRED)` (`CMAKE_PREFIX_PATH`).
3. 소스: `sonoryta_dependency(MODE SOURCE SOURCE_DIR ../Sonoryta)`.

패키지 만들기 · 검증:

```powershell
.\build.cmd -DPRESET=windows-msvc -P tools/package.cmake
```
```powershell
.\build.cmd -DPACKAGE_DIR=out/packages/Sonoryta-0.1.0-windows-x64-msvc -P tools/test_consumer.cmake
```

## 문서

[AGENTS](AGENTS.md) · [SOURCE_MAP](docs/SOURCE_MAP.md) · [ARCHITECTURE](docs/ARCHITECTURE.md) · [API](docs/API.md) · [REALTIME-SAFETY](docs/REALTIME-SAFETY.md) · [THREADING](docs/THREADING.md) · [STREAMING](docs/STREAMING.md) · [CODECS](docs/CODECS.md) · [AUDIO_BACKENDS](docs/AUDIO_BACKENDS.md) · [BENCHMARKS](docs/BENCHMARKS.md) · [BENCHMARK_RESULTS](docs/performance/BENCHMARK_RESULTS.md) · [DEPENDENCIES](docs/DEPENDENCIES.md) · [ABI_POLICY](docs/ABI_POLICY.md) · [MIGRATION](docs/MIGRATION.md) · [VERSION_ROADMAP](docs/roadmap/VERSION_ROADMAP.md) · [CHANGELOG](CHANGELOG.md) · [v0.2 완료 보고](docs/reports/v0.2-COMPLETION.md)

## 라이선스

MIT — [LICENSE](LICENSE). 서드파티: doctest (MIT, 시험 전용). [docs/DEPENDENCIES.md](docs/DEPENDENCIES.md)
