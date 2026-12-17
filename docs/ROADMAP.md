# 로드맵

전체 장기 버전 로드맵은 [docs/roadmap/VERSION_ROADMAP.md](roadmap/VERSION_ROADMAP.md)와 동기화하여 관리한다.

## v0.1.0 — 완료 (2026-12-10, Windows)
재생 · WAV · 믹서 · 버스 · 3D · Null/Offline/WASAPI · 형식 · 버퍼 · 변환 · DSP · 시험 · 벤치마크 · 바이너리 패키지 · CI 정의. [완료 보고](reports/v0.1-COMPLETION.md)

## v0.1.1 — 완료 (2026-12-17, Windows)
- `AudioEngine::recover()` `fallbackToNull` 복원 버그 수정
- 실시간 공개 원자 변수 `is_always_lock_free` 컴파일 타임 검증
- `Sonoryta::DSP` 단독 소비 시 Axiontela 미의존 CMake Export 분리
- 공유 라이브러리(`BUILD_SHARED_LIBS=ON`) Windows 빌드 및 테스트 검증
- `AGENTS.md` 작성

## v0.2.0 — 완료 (2026-12-17, Windows 검증; Linux/macOS 실기 미검증)
- Axiontela v0.3.0 연동 (`Memory::BudgetResource`, `Collections`, `Threading`)
- WASAPI 개선 (`IAudioClient3` 저지연 공유 모드, Exclusive Mode + Shared 폴백, 장치 메타데이터 확장)
- Linux ALSA · PulseAudio 백엔드 구현 (`dlopen`), macOS CoreAudio AudioUnit 백엔드 구현
- 긴 파일 스트리밍 (`AudioStream`, `StreamingScheduler`, Epoch Seek, Loop, `UnderrunPolicy`, 메모리 예산)
- `AudioMetadata` 비디코딩 조회, Ogg Vorbis/Opus 구분 감지
- 설정 가능한 Lock-free `CommandQueue`, `CommandBatch` + 안전한 Coalescing
- 지연 진단 확장 (`Min/P50/P95/P99/P99.9/Max`, `audibleVoices`, 큐/스트림 지표)
- [v0.2.0 완료 보고](reports/v0.2-COMPLETION.md)

## v0.3.0 ~ v1.0.0
- **v0.3.0**: 다위상 Windowed-sinc 리샘플러, SIMD 믹싱/램프, 버스 효과 슬롯, 실시간 병렬 버스 믹싱
- **v0.4.0**: 고급 DSP (IIR/FIR, EQ, Multiband Compressor, Reverb, Meter, Effect Chain)
- **v0.5.0**: 고급 공간 음향 (VBAP, HRTF, Ambisonics, Occlusion/Obstruction 입력)
- **v0.6.0**: 오디오 캡처 및 입력 (마이크, 루프백, Full-duplex)
- **v0.7.0**: 오디오 프로덕션 (타임라인, 트랙, 파형, 오토메이션, 오프라인 익스포트)
- **v0.8.0**: 오디오 통신 (Opus Voice, Jitter Buffer, PLC, Nexoryta 선택적 어댑터)
- **v0.9.0**: 고급 성능 최적화 (SIMD Dispatch, SoA Voice, 캐시 지역성)
- **v0.10.0**: C ABI 및 FFI (Nova, C#, Python, Rust)
- **v0.11.0**: 전문가용 장치 확장 (JACK, ASIO 검토, 멀티 장치)
- **v0.12.0~v0.13.0**: 안정화 및 Release Candidate
- **v1.0.0**: Stable Release (`SameMajorVersion`)
