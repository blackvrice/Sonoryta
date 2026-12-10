# Changelog

[SemVer](https://semver.org/) 을 따른다. 0.x 동안은 MINOR 가 바뀌면 API · ABI 가 바뀔 수 있다.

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
