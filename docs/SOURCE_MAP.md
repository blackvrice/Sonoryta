# Sonoryta 소스 맵 (SOURCE_MAP)

AI 에이전트와 개발자가 전체 저장소를 반복 탐색하지 않고 필요한 파일을 즉시 찾을 수 있도록 정리한 색인이다.

## 1. 공개 헤더 (`include/sonoryta/`)

| 경로 | 모듈 | 설명 |
|---|---|---|
| `include/sonoryta/audio.hpp` | Audio | 전체 우산 헤더 (Core + DSP + Audio) |
| `include/sonoryta/dsp.hpp` | DSP | DSP 우산 헤더 (표준 라이브러리만 의존) |
| `include/sonoryta/core/Types.hpp` | Core | 기본 정수/실수 타입, `Result<T>`, `Error`, `Handle<Tag>` |
| `include/sonoryta/format/AudioFormat.hpp` | Core | `SampleFormat`, `ChannelLayout`, `AudioFormat`, 시간↔프레임 변환 |
| `include/sonoryta/buffer/AudioBuffer.hpp` | Core | `AudioBuffer`, `InterleavedView`, `AudioBufferPool` |
| `include/sonoryta/buffer/AudioRingBuffer.hpp` | Core | 잠금 없는 SPSC PCM 링 버퍼 (`is_always_lock_free` 검증) |
| `include/sonoryta/buffer/SampleConvert.hpp` | Core | U8/S16/S24/S32/F32/F64, 엔디안 변환 |
| `include/sonoryta/buffer/ChannelMixer.hpp` | Core | 채널 레이아웃 변환, ITU 다운믹스/업믹스 |
| `include/sonoryta/codec/Codec.hpp` | Core | `ByteSource`, `AudioDecoder`, `AudioEncoder`, `CodecRegistry`, `AudioMetadata`, `CodecKind` |
| `include/sonoryta/codec/Wav.hpp` | Core | WAV 디코더/인코더 공개 진입점 |
| `include/sonoryta/dsp/*.hpp` | DSP | `Biquad`, `Denormal`, `Dynamics`, `Fft`, `Level`, `Oscillator`, `Resampler`, `Simd`, `Window` |
| `include/sonoryta/backend/Backend.hpp` | Audio | `AudioBackend`, `BackendKind`, `DeviceInfo`, `StreamRequest`, `StreamFormat` |
| `include/sonoryta/engine/AudioStream.hpp` | Audio | `StreamHandle`, `StreamState`, `UnderrunPolicy`, `StreamConfig`, `StreamStats` |
| `include/sonoryta/engine/AudioEngine.hpp` | Audio | `AudioEngine`, `Source`, `EngineConfig`, `EngineStats`, `CommandBatch`, `BatchResult` |
| `include/sonoryta/spatial/Spatial.hpp` | Audio | 거리 감쇠 모델, 등파워/균형 패닝, 도플러 계산 |

## 2. 내부 구현 (`src/`)

| 경로 | 설명 |
|---|---|
| `src/core/Version.cpp` | 버전/ABI 문자열 조회 |
| `src/format/AudioFormat.cpp` | 형식/채널 레이아웃 유틸리티 |
| `src/buffer/*.cpp` | `AudioBuffer`, `AudioRingBuffer`, `ChannelMixer`, `SampleConvert` |
| `src/codec/CodecRegistry.cpp` | `ByteSource`, 컨테이너/코덱 감지, `AudioMetadata`, 레지스트리 |
| `src/codec/WavDecoder.cpp`, `WavEncoder.cpp` | RIFF/WAVE 디코딩·인코딩 |
| `src/dsp/*.cpp` | 순수 C++23 DSP 커널 구현 |
| `src/engine/Mixer.hpp`, `Mixer.cpp` | 실시간 오디오 스레드 믹서, 설정 가능 `CommandQueue`, 클립/스트림 렌더링 |
| `src/engine/StreamScheduler.hpp`, `StreamScheduler.cpp` | 백그라운드 스트리밍 워커 풀, Epoch 기반 Seek, `BudgetResource` 예산 관리 |
| `src/engine/Stats.cpp` | 콜백 지연 히스토그램 (Min/Avg/P50/P95/P99/P99.9/Max) |
| `src/engine/AudioEngine.cpp` | 제어 스레드 엔진, `Source`, `CommandBatch`, 장치 복구, 지연 해제 |
| `src/engine/Spatial.cpp` | 3D 공간 음향 수학 구현 |
| `src/backend/Backend.cpp`, `Backends.hpp` | 백엔드 팩토리 및 플랫폼 자동 선택 |
| `src/backend/null/NullBackend.cpp` | 타이머 기반 헤드리스 Null 백엔드 |
| `src/backend/wasapi/WasapiBackend.cpp` | Windows WASAPI (Shared, IAudioClient3 Low-latency, Exclusive, MMCSS, Hotplug) |
| `src/backend/alsa/AlsaBackend.cpp` | Linux ALSA PCM (`dlopen("libasound.so.2")`) |
| `src/backend/pulse/PulseBackend.cpp` | Linux PulseAudio (`dlopen("libpulse-simple.so.0")`, pipewire-pulse 호환) |
| `src/backend/coreaudio/CoreAudioBackend.cpp` | macOS CoreAudio AudioUnit (HALOutput / DefaultOutput) |

## 3. 테스트 · 벤치마크 · 패키징

| 경로 | 설명 |
|---|---|
| `tests/unit/test_dsp_*.cpp` | DSP 단위/정확도 테스트 |
| `tests/unit/test_format.cpp`, `test_buffer.cpp`, `test_wav.cpp` | Core 형식/버퍼/WAV 테스트 |
| `tests/unit/test_engine.cpp`, `test_spatial.cpp` | 엔진/버스/3D 테스트 |
| `tests/unit/test_streaming.cpp` | 스트리밍/Seek/Loop/예산/언더런/명령큐/배치/진단 테스트 |
| `tests/realtime/test_realtime.cpp` | 전역 `operator new/delete` 기반 실시간 무할당 검증 |
| `tests/device/test_wasapi.cpp` | Windows 물리 WASAPI 장치 테스트 |
| `tests/fuzz/wav_fuzz.cpp` | 결정적 변형 기반 WAV 퍼즈 테스트 |
| `tests/consumer/`, `tests/consumer_dsp/` | 설치된 패키지 대상 Full / Core-only / DSP-only 소비자 검증 |
| `benchmarks/bench_mixer.cpp`, `bench_dsp.cpp`, `bench_streaming.cpp` | 믹서·DSP·스트리밍 벤치마크 |
| `cmake/`, `tools/package.cmake`, `tools/test_consumer.cmake` | CMake Export, Axiontela/Sonoryta 의존성 로더, 바이너리 패키징 및 검증 |
