# Sandbox → Sonoryta 이전 안내

Sandbox 의 오디오 코드 (`foundation/audio`, `platform/audio`, `platform/common/Audio.hpp`) 를 Sonoryta 로 바꾸는 방법.
**Sonoryta 소스를 Sandbox 에 복사하지 않는다.** 바이너리 패키지로 연결한다 (`cmake/SonorytaDependency.cmake` + `sonoryta.lock.json`).
v0.1 에서는 이 문서만 썼다. Sandbox 쪽 코드는 아직 바꾸지 않았다 (Sandbox 의 변경은 그 저장소의 작업이다).

## 연결

```cmake
# Sandbox/CMakeLists.txt
include(cmake/SonorytaDependency.cmake)
sonoryta_dependency(MODE PACKAGE LOCKFILE ${CMAKE_SOURCE_DIR}/sonoryta.lock.json COMPONENTS Core Audio)
target_link_libraries(sbx_platform PRIVATE Sonoryta::Audio)
```

Sandbox 는 이미 `axiontela_dependency` 로 Axiontela 0.1.0 을 연결한다. Sonoryta 는 그 타깃을 그대로 쓴다. 버전이 Sonoryta 의 `axiontela.lock.json` 과 같아야 한다.

## API 대응

| Sandbox | Sonoryta | 차이 |
|---|---|---|
| `sbx::audio::decodeWav(bytes)` | `sonoryta::decodeWav(bytes, DecodeOptions{})` | 결과 `DecodedAudio` 에 `layout` (채널 배치) 과 `metadata` 가 더 있다. 채널 1~32 (Sandbox 1~2), float64 · EXTENSIBLE 하위 형식, 표본율 1 kHz ~ 768 kHz. 길이 상한은 `DecodeOptions::maxFrames` (기본 48 kHz 기준 2 시간). Sandbox 의 `kMaxWavFrames` (10 분) 를 지키려면 `maxFrames = 48000 * 600` |
| `IAudioBackend::init(AudioDesc)` | `AudioEngine(EngineConfig)` + `start()` | `maxVoices` 기본 256 (Sandbox 64). 장치 실패 시 Null 로 (`fallbackToNull`) |
| `load(SoundAsset)` → `SoundHandle` | `createClip(samples, rate, channels, name)` → `ClipHandle` 또는 `loadClip(path)` · `loadClipFromMemory(bytes)` | 표본을 복사한다. Sandbox 는 `shared_ptr` 를 공유했다 |
| `unload(sound)` | `unloadClip(clip)` | 해제는 늦춘다 (`update()` 때) |
| `play(sound, PlayParams)` → `VoiceId` | 일회성: `playOneShot(clip, OneShotParams)`. 조작하려면 `createSource(clip)` → `Source::play()` | `Source` 는 RAII. 없어질 때 목소리를 돌려준다 |
| `PlayParams::volume · pitch · loop` | `setVolume` · `setPitch` · `setLoop` | 볼륨 0~4 (Sandbox 0~1), 램프 시간 선택 |
| `PlayParams::positional + position (Vec2)` | `setPosition(Vec3{x, 0, y})` + `SpatialSettings` | Sandbox 는 2D 좌우 패닝뿐이고, pan = clamp(dx / kAudioPanRange) 로 거리에 비례했다. Sonoryta 는 방향 (단위 벡터의 좌우 성분) 으로 패닝하고 거리 감쇠 (기본 Inverse, min 1 m) 를 따로 곱한다. 감쇠를 빼려면 `model = DistanceModel::None`. Sandbox 처럼 거리 비례 패닝이 필요하면 2D 소스로 두고 `setPan(dx / range)` 을 직접 부른다 |
| `PlayParams::bus` (`AudioBus::Sfx` 등) | `createBus("sfx")` 로 만든 `BusHandle` | 버스는 임의 트리. 시작할 때 Sfx/Ambient/Ui 세 개를 만들어 두면 같다 |
| `setBusVolume(bus, v)` | `setBusVolume(bus, v, rampSeconds)` | |
| `stop(voice)` | `Source::stop()` | 4 ms 감쇠 뒤 멈춘다 (딸깍 소리 방지) |
| `playing(voice)` | `Source::playing()` | 가상화 중에도 true |
| `setListener(Vec2)` | `setListener(Listener{position, forward, up, velocity, volume})` | |
| `update(dt)` | `update()` | 시간 인자 없음 (오디오 시계는 장치가 진행) |
| `activeVoiceCount()` | `activeVoiceCount()` · `stats()` | |
| `MixerAudioBackend::render(out, frames)` | Offline 백엔드 + `AudioEngine::render` | |
| `IAudioDevice` (waveOut · ALSA · AudioQueue) | `AudioBackend` (WASAPI · Null · Offline) | Linux · macOS 장치는 v0.2 에 Sandbox 코드를 옮겨 온다 |

## 소리가 달라지는 곳

- 패닝: 같은 법칙 (등파워 × √2, 가운데 단위 이득). 다만 스테레오 클립은 균형 (balance) 법칙이다 (가운데 (1, 1)).
- 끝 처리: Sandbox 는 멈추면 바로 0 이 되었다. Sonoryta 는 4 ms 감쇠한다.
- 마스터 리미터가 기본으로 켜져 있다 (−0.3 dBFS). Sandbox 는 자르기만 했다. 같은 결과를 원하면 `masterLimiter = false`.
