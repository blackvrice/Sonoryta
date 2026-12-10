# 로드맵

## v0.1.0: 완료 (2026-12-10, Windows)
재생 · WAV · 믹서 · 버스 · 3D · Null/Offline/WASAPI · 형식 · 버퍼 · 변환 · DSP · 시험 · 벤치마크 · 바이너리 패키지 · CI 정의.
[완료 보고](reports/v0.1-COMPLETION.md)

## v0.1.x: 남은 검증 (코드 변경 최소)
- [ ] GitHub 저장소를 만들고 CI 를 실제로 돌린다. 지금은 원격 저장소가 없어 한 번도 돌지 않았다.
- [ ] Linux GCC 14 · macOS AppleClang 빌드 확인 (이식성 오류 수정)
- [ ] Linux TSan 으로 명령 큐 · 공개 원자 변수 검사
- [ ] 장치를 실제로 뽑아 분실 · 복구 경로 확인 (WASAPI)
- [ ] 공유 라이브러리 (`BUILD_SHARED_LIBS=ON`) 빌드 · 패키지 확인

## v0.2: 플랫폼 · 스트리밍
- ALSA (Sandbox `AlsaDevice` 이식) · PulseAudio/PipeWire · CoreAudio (Sandbox `AudioQueueDevice` → AudioUnit)
- 긴 파일 스트리밍 재생 (디코더 + 링 버퍼 + 읽기 스레드)
- 압축 코덱: FLAC · Ogg Vorbis · Opus (라이선스 검토 뒤)
- 실행 중 대량 설정을 위한 명령 묶음 API · 큐 크기 설정. 지금은 8192 칸이 넘으면 명령을 버린다.
- WASAPI 배타 모드 · 낮은 지연 공유 모드 (`IAudioClient3`)
- Sandbox 이전 (MIGRATION.md 의 대응대로 `platform/audio` 대체)

## v0.3: 품질 · 성능
- 다위상 (windowed-sinc) 리샘플러. 선형 · 3차에는 앤티앨리어싱이 없다 (측정 0 dB 접힘).
- 서라운드 패닝 (VBAP), HRTF (선택)
- 버스 효과 슬롯 (EQ · 컴프레서 · 리버브), 사이드체인 덕킹
- 다중 스레드 믹스 (버스 단위 병렬). 측정상 목소리 10,000 개 전부 믹스는 한 코어로 안 된다.
- `applyGainRamp` 등 SIMD 경로 보강 (측정상 수준별 차이 없음)

## v1.0
- API · ABI 안정 (SameMajorVersion), 문서화된 스레드 계약, 퍼징 상시 (libFuzzer · OSS-Fuzz)
