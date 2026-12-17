# 의존성

| 이름 | 버전 | 쓰는 곳 | 연결 | 라이선스 |
|---|---|---|---|---|
| Axiontela | 0.3.0 (정확히, `axiontela.lock.json` — 플랫폼별 SHA-256) | Core (Base · IO), Audio (Math · Memory · Collections · Threading · Diagnostics) | 정적, PACKAGE · SYSTEM · SOURCE 모드 | MIT |
| C++ 표준 라이브러리 (C++23) | MSVC STL 14.44 에서 확인 | 전부 | | 컴파일러에 딸림 |
| Threads | 시스템 | Audio | | |
| ole32 · avrt (Windows) | 시스템 | WASAPI 백엔드 | | Windows SDK |
| doctest | 2.5.0 (`tests/third_party/doctest`, 라이선스 동봉) | **시험 전용** — 패키지에 들어가지 않는다 | 헤더 | MIT |

DSP 타깃은 표준 라이브러리 말고는 아무것에도 의존하지 않는다.

## 고정 · 갱신 규칙

- Axiontela 버전은 잠금 파일로만 바꾼다. 최신 버전을 자동으로 받지 않는다. 되돌리려면 잠금 파일을 되돌린다.
- 받은 아카이브는 SHA-256 이 맞지 않으면 쓰지 않는다. 캐시: `%LOCALAPPDATA%/axiontela/cache` 또는 `~/.cache/axiontela`.
- Sonoryta 패키지는 Axiontela 를 담지 않는다. 대신 `lib/cmake/Sonoryta/axiontela.lock.json` 으로 가리킨다. `SonorytaConfig.cmake` 가 찾는 순서: 기존 타깃 → `find_package` → 잠금 파일.
- 소비자 (Sandbox) 는 `sonoryta.lock.json` 으로 Sonoryta 를 같은 방식으로 고정한다 (`cmake/SonorytaDependency.cmake`).

## 쓰지 않은 것 (이유)

| 후보 | 이유 |
|---|---|
| miniaudio · PortAudio · RtAudio | 장치 계층을 직접 갖고 실시간 규칙 (할당 없음 · 잠금 없음) 을 끝까지 시험하려고. Sandbox 의 장치 코드를 이어받는다 |
| libsndfile · dr_wav | WAV 는 Sandbox 디코더를 확장했다. 압축 코덱 (Vorbis · Opus · FLAC) 은 v0.2 에서 검토 — 라이선스 (BSD · LGPL) 확인 뒤 |
| Serivexa | v0.1 에는 직렬화 대상이 없다 |
