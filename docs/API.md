# API 요약 (v0.1)

헤더가 기준이다 (`include/sonoryta/**`). 모아 둔 헤더: `<sonoryta/audio.hpp>` (전부), `<sonoryta/dsp.hpp>` (DSP 만).
안정성: 0.x 동안은 MINOR 가 바뀌면 API · ABI 가 바뀔 수 있다 (`SonorytaConfigVersion` = SameMinorVersion).

## 공통 (`sonoryta/core/Types.hpp`)
- `u8 … u64`, `i32`, `f32`, `f64`, `usize`: Axiontela 형식을 다시 내보낸다.
- `Result<T>` = `std::expected<T, Error>`. `Error{code, message, context, systemCode}`, `describe()`.
- `version()`, `SONORYTA_VERSION_STRING`, `SONORYTA_GIT_COMMIT`.

## 형식 · 버퍼 (Core)
| 이름 | 헤더 | 요점 |
|---|---|---|
| `SampleFormat`, `ChannelLayout`, `AudioFormat` | `format/AudioFormat.hpp` | 모노~7.1 · 사용자 마스크. `validate()` |
| `InterleavedView<T>`, `PlanarView<T>`, `AudioBuffer`, `AudioBufferPool` | `buffer/AudioBuffer.hpp` | 뷰는 소유하지 않음. 풀은 할당 없이 빌려준다 |
| `AudioRingBuffer` | `buffer/AudioRingBuffer.hpp` | SPSC, 넘침 · 모자람 카운터 |
| `convertToF32`, `convertFromF32`, `interleave`, `deinterleave`, `swapEndianInPlace` | `buffer/SampleConvert.hpp` | 양자화 왕복이 정확하다 |
| `ChannelMatrix::create(from, to)` | `buffer/ChannelMixer.hpp` | ITU 다운믹스, 모노 업믹스는 단위 이득 |

## 코덱 (Core)
| 이름 | 요점 |
|---|---|
| `decodeWav`, `encodeWav`, `openWavDecoder`, `createWavFileWriter`, `probeWav` | `codec/Wav.hpp` |
| `CodecRegistry::withBuiltins()`, `registerDecoder/Encoder`, `openFile/openMemory`, `decodeFile`, `decodeMemory` | `codec/Codec.hpp`. 나중에 등록한 것이 우선. `AudioDecoder::read/seek` 로 스트리밍 |

## 엔진 (Audio, `engine/AudioEngine.hpp`)
- `AudioEngine(EngineConfig)`:
  - 수명: `start` · `stop` · `pause` · `resume` · `state`
  - 장치: `outputDevices` · `switchDevice`
  - 제어 스레드: `update()` (주기적으로 부른다)
  - Offline: `render(out, frames)`
  - 클립: `loadClip` · `loadClipFromMemory` · `createClip` · `unloadClip` · `clipInfo`
  - 버스: `createBus(name, parent)` · `destroyBus` · `setBusParent` (순환이면 오류) · `setBusVolume` · `setBusMute` · `setBusSolo` · `findBus` · `busMeter` · `setMasterVolume`
  - 재생: `createSource` · `playOneShot` · `setListener`
  - 상태: `stats` · `resetStats` · `currentFrame` · `currentTime` · `lastWarning`
- `Source` (move-only RAII):
  - 재생: `play` · `playAt(frame)` (표본 정확) · `pause` · `resume` · `stop` (4 ms 감쇠) · `restart` · `seek` · `seekSeconds`
  - 루프: `setLoop` · `setLoopRegion`
  - 소리: `setVolume(v, ramp)` · `setPitch` · `setPan` · `setMute` · `setPriority` · `setBus`
  - 페이드: `fadeIn` · `fadeOut`
  - 3D: `setPosition` · `setVelocity` · `setSpatial` · `setSpatialEnabled`
  - 조회: `state` · `playing` · `position` · `positionSeconds`
  - `state()` 는 보낸 명령을 바로 반영한다.
- `EngineStats`: 콜백 수 · 평균 · P50/P95/P99/최대 처리 시간 · 주기 · 부하 · overruns · deviceUnderruns · 활성/가상 목소리 · droppedCommands · deviceRecoveries.

## 공간 (`spatial/Spatial.hpp`)
`distanceGain`, `equalPowerPan`, `balancePan`, `azimuthPan`, `dopplerPitch` (OpenAL 1.1 식), `listenerRight`: 엔진이 쓰는 순수 함수.

## 백엔드 (`backend/Backend.hpp`)
`BackendKind {Default, Null, Offline, Wasapi}`, `backendAvailable`, `listOutputDevices`, `createBackend`, `AudioBackend`. 새 백엔드는 `RenderCallback` (`void(*)(void*, f32*, u32) noexcept`) 을 장치 스레드에서 부르면 된다.

## DSP (`dsp/*.hpp`, 네임스페이스 `sonoryta::dsp`)
- 레벨 · 변환: `Level` (dB ↔ 선형, peak, rms)
- 분석: `Fft`, `Window`
- 필터: `BiquadCoefficients::design` · `Biquad` · `BiquadCascade`
- 생성: `Oscillator` (PolyBLEP) · `WhiteNoise` · `PinkNoise`
- 리샘플: `StreamResampler` · `resample`. 앤티앨리어싱 필터가 없다: 48k → 16k 에서 12 kHz 가 0 dB 로 접힌다 (측정).
- 다이내믹스: `EnvelopeFollower` · `PeakLimiter` · `Compressor` (피크 감지) · `NoiseGate` · `SmoothedValue`
- 기타: `ScopedFlushDenormals`, `simd::*`
