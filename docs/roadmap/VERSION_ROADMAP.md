# Sonoryta 버전별 로드맵 (VERSION_ROADMAP)

기존 [ROADMAP.md](../ROADMAP.md)와 동기화된 장기 버전별 개발 계획이다.

## 완료 및 현재 버전

- **v0.1.0** (2026-12-10): 기본 DSP, Core(WAV/버퍼/변환), 잠금 없는 AudioEngine/Mixer, WASAPI/Null/Offline, 바이너리 패키징, 벤치마크 기준선.
- **v0.1.1** (2026-12-17): 안정화 — `recover()` fallbackToNull 복원 버그 수정, 실시간 atomic `is_always_lock_free` 컴파일 타임 검증, `Sonoryta::DSP` 단독 CMake Export 분리, 공유 라이브러리(`BUILD_SHARED_LIBS=ON`) 검증, `AGENTS.md` 작성.
- **v0.2.0** (2026-12-17): **Platform & Streaming**
  - Axiontela v0.3.0 연동 (`Memory::BudgetResource`, `Collections`, `Threading`)
  - WASAPI 개선 (`IAudioClient3` 저지연 공유 모드, Exclusive Mode + Shared 폴백, 장치 메타데이터 확장)
  - Linux ALSA / PulseAudio 백엔드 구현 (`dlopen` 기반) 및 macOS CoreAudio AudioUnit 백엔드 구현
  - 긴 파일 스트리밍 파이프라인 (`AudioStream`, `StreamingScheduler`, Epoch 기반 Seek & Stale Buffer Rejection, Loop, `UnderrunPolicy`, 메모리 예산)
  - `CodecRegistry` 코덱 감지(Ogg Vorbis vs Opus 구분) 및 비디코딩 `AudioMetadata` 조회
  - 설정 가능한 Lock-free `CommandQueue`, `CommandBatch` + 안전한 Coalescing
  - 지연 진단 확장 (`Min/P50/P95/P99/P99.9/Max`, `audibleVoices`, 큐/스트림 지표)
  - 조건부/차단 항목: 외부 압축 코덱(FLAC/Vorbis/Opus), Native PipeWire, Linux/macOS 물리 장치 실기 검증

## 향후 계획

- **v0.3.0 — Audio Quality & Parallel Performance**: 다위상 Windowed-sinc 앤티앨리어싱 리샘플러, SIMD `applyGainRamp`/믹싱/표본 변환, 버스 효과 슬롯(EQ/Compressor/Reverb/Sidechain), 실시간 데드라인 보장형 병렬 버스 믹싱.
- **v0.4.0 — Advanced DSP**: IIR/FIR, Parametric/Graphic EQ, Multiband Compressor, Look-ahead Limiter, Delay/Chorus/Flanger/Phaser, Algorithmic/Convolution Reverb, Spectrum/Loudness Meter, Effect Chain.
- **v0.5.0 — Advanced Spatial Audio**: 서라운드 패닝(VBAP), HRTF/Binaural, Ambisonics, Sound Cone, Occlusion/Obstruction 입력(상위 앱/선택적 어댑터 전달), Acoustic Zone.
- **v0.6.0 — Audio Capture & Input**: 마이크 캡처, 루프백 캡처, Full-duplex, 입력 장치 복구, VAD 검토.
- **v0.7.0 — Audio Production**: 타임라인/트랙/리전/마커, 파형 생성, 멀티트랙 믹싱, 오토메이션, 오프라인 익스포트, 오디오 그래프.
- **v0.8.0 — Audio Communication**: Opus 음성 인코드/디코드, VAD, Jitter Buffer, PLC, 클럭 드리프트 보정 (Nexoryta 선택적 어댑터).
- **v0.9.0 — Advanced Performance**: SIMD 디스패치(SSE2/AVX2/AVX-512 타당성/ARM NEON), SoA Voice 저장, 캐시 지역성 및 멀티코어 스케일링.
- **v0.10.0 — Native Interoperability**: C ABI 래퍼(Opaque Handle), ABI 버전 쿼리, Nova/C#/Python/Rust FFI.
- **v0.11.0 — Audio Device Extension**: JACK, ASIO(라이선스 검토), 멀티 장치 라우팅/동기화, Bluetooth/USB/Audio-over-IP 검토.
- **v0.12.0~v0.13.0 — Stabilization**: API/ABI 동결, 장시간 실시간 안전성 감사, 크로스 플랫폼/퍼징/성능 회귀 검증, RC.
- **v1.0.0 — Stable Release**: `SameMajorVersion` 안정 릴리스 및 장기 유지보수 정책 확립.
