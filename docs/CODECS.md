# 오디오 코덱 및 메타데이터 가이드 (CODECS)

## 1. 컨테이너와 코덱의 구분

Sonoryta는 컨테이너(파일 구조)와 코덱(압축/인코딩 알고리즘)을 명확히 구분한다.
- `detectContainer(head)` → `ContainerFormat` (`Wav`, `Rf64`, `Flac`, `Ogg`, `Mp3`, `Aiff`)
- `detectCodecKind(head)` → `CodecKind` (`Wav`, `Flac`, `Vorbis`, `Opus`) — Ogg 컨테이너 내부의 `OpusHead`와 `\x01vorbis`를 구분한다.
- 파일 확장자만으로 코덱을 결정하지 않고, 실제 바이트 헤더를 검증한다.

## 2. 지원 현황 (v0.2.0)

| 코덱 | 상태 | 대상 CMake 타깃 | 비고 |
|---|---|---|---|
| **WAV (RIFF/WAVE)** | **내장 지원** (디코드 · 인코드) | `Sonoryta::Core` | PCM U8/S16/S24/S32, IEEE Float32/Float64, `WAVE_FORMAT_EXTENSIBLE`, 1~32ch, LIST/INFO 메타데이터, 스트리밍 read/seek |
| **FLAC** | 조건부 (미포함, `Unsupported`) | `Sonoryta::CodecFlac` (예정) | 검증된 외부 libFLAC 확보 및 라이선스/체크섬 검토 후 선택적 모듈로 연동 |
| **Ogg Vorbis** | 조건부 (미포함, `Unsupported`) | `Sonoryta::CodecVorbis` (예정) | 검증된 외부 libvorbis/libogg 확보 후 선택적 모듈로 연동 |
| **Opus** | 조건부 (미포함, `Unsupported`) | `Sonoryta::CodecOpus` (예정) | 검증된 외부 libopus/libopusfile 확보 후 선택적 모듈로 연동 |
| **RF64 / MP3 / AIFF** | 감지만 수행 (`Unsupported`) | — | |

검증되지 않은 자체 압축 코덱은 구현하지 않으며, 사용자 코덱은 `CodecRegistry::registerDecoder()` / `registerEncoder()`로 등록할 수 있다.

## 3. 메타데이터 (`AudioMetadata`)

- `readMetadataFile(path)` / `readMetadataMemory(bytes)` / `AudioEngine::streamMetadata(handle)`은 전체 오디오 데이터를 디코딩하지 않고 헤더와 태그만 읽는다.
- 비정상적으로 큰 태그 공격을 막기 위해 `kMaxMetadataEntries = 256`, `kMaxMetadataBytes = 64 KiB` 상한을 적용한다.
- 손상된 헤더, 잘린 파일, 비정상 채널 수, 정수 오버플로는 `wav_fuzz` (20,000 변형)로 지속 검증한다.
