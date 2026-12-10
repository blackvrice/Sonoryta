#pragma once
// WAV (RIFF WAVE) 코덱 (Sonoryta::Core). Sandbox foundation/audio/WavDecoder 를 옮겨 넓혔다 (docs/MIGRATION.md).
//
//   디코드  PCM 정수 8 · 16 · 24 · 32 비트, IEEE float 32 · 64 비트, WAVE_FORMAT_EXTENSIBLE (같은 하위 형식 ·
//           채널 마스크 → 배치), 채널 1 ~ 32, 표본율 1 kHz ~ 768 kHz, LIST/INFO 메타데이터, 스트리밍 읽기 · seek.
//   결과    엇갈린 f32. 8 비트는 128 가운데. float 는 [-1, 1] 로 자르고 NaN · Inf 는 0 (Sandbox 와 같은 규칙).
//   인코드  PCM 8 · 16 · 24 · 32, float 32 · 64. 3 채널 이상 또는 24 비트 초과는 WAVE_FORMAT_EXTENSIBLE.
//           RIFF 크기 상한 4 GiB (넘으면 OutOfRange — RF64 는 [계획]).
//
// 믿지 않는 파일: 덩어리 크기 · 정렬 · 남는 바이트를 모두 본다 (잘린 data 덩어리는 있는 만큼, 홀수 덩어리는 한 바이트
// 채움, 크기 곱셈 넘침 검사).

#include <filesystem>
#include <memory>
#include <span>
#include <vector>

#include <sonoryta/codec/Codec.hpp>

namespace sonoryta {

[[nodiscard]] bool probeWav(std::span<const u8> head) noexcept;
[[nodiscard]] Result<std::unique_ptr<AudioDecoder>> openWavDecoder(std::unique_ptr<ByteSource> source);

// 메모리 전체 디코드 (Sandbox decodeWav 호환 진입점)
[[nodiscard]] Result<DecodedAudio> decodeWav(std::span<const u8> bytes, const DecodeOptions& options = {});

// 메모리로 인코드. sampleFormat: U8 · S16 · S24 · S32 · F32 · F64
[[nodiscard]] Result<std::vector<u8>> encodeWav(InterleavedView<const f32> audio, u32 sampleRate, ChannelLayout layout,
                                                SampleFormat sampleFormat = SampleFormat::S16);

// 파일로 조금씩 쓰는 인코더 (녹음). finish() 가 머리의 크기를 고친다 — 부르지 않고 없어져도 소멸자가 finish 한다
[[nodiscard]] Result<std::unique_ptr<AudioEncoder>> createWavFileWriter(const std::filesystem::path& path,
                                                                        const AudioFormat& format);

} // namespace sonoryta
