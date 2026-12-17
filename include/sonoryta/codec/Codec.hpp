#pragma once
// 코덱 기반 (Sonoryta::Core): 바이트 소스 · 디코더 / 인코더 인터페이스 · 컨테이너 감지 · 코덱 레지스트리.
//
// 컨테이너 (파일 구조 — RIFF/WAVE, Ogg, …) 와 코덱 (PCM, Vorbis, Opus, …) 은 다르다. 디코더 하나는
// "컨테이너 + 그 안의 코덱" 한 조합을 맡는다 (예: WAV = RIFF/WAVE + PCM/IEEE float).
//
// v0.1 내장: WAV (디코드 · 인코드). FLAC · MP3 · Ogg Vorbis · Opus · AIFF 는 감지만 하고 Unsupported 를 돌려준다 —
// 외부 코덱 어댑터는 v0.5 (docs/DEPENDENCIES.md 의 라이선스 검토 후).
//
// 스레드 안전: 레지스트리 등록은 시작 때 한 스레드에서. 등록이 끝난 뒤 open/decode 는 여러 스레드에서 불러도 된다.
// 디코더 객체 하나는 한 스레드에서만. 실시간 안전하지 않다 — 오디오 스레드에서 부르지 않는다 (스트리밍은 작업 스레드).

#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <sonoryta/buffer/AudioBuffer.hpp>
#include <sonoryta/format/AudioFormat.hpp>

namespace sonoryta {

// --- 바이트 소스 ------------------------------------------------------------------

class ByteSource {
public:
    virtual ~ByteSource() = default;
    // offset 부터 out.size() 바이트까지 읽는다 — 읽은 바이트 수 (끝이면 적거나 0)
    [[nodiscard]] virtual Result<usize> readAt(u64 offset, std::span<u8> out) = 0;
    [[nodiscard]] virtual u64 size() const = 0;
};

// 소유하지 않는 메모리 (bytes 가 소스보다 오래 살아야 한다)
[[nodiscard]] std::unique_ptr<ByteSource> memorySource(std::span<const u8> bytes);
// 소유하는 메모리
[[nodiscard]] std::unique_ptr<ByteSource> memorySource(std::vector<u8> bytes);
// 파일 (열린 채로 읽는다 — 전체를 메모리에 올리지 않는다)
[[nodiscard]] Result<std::unique_ptr<ByteSource>> openFileSource(const std::filesystem::path& path);

// --- 컨테이너 · 코덱 감지 ---------------------------------------------------------

enum class ContainerFormat : u8 { Unknown = 0, Wav, Rf64, Flac, Ogg, Mp3, Aiff };
enum class CodecKind : u8 { Unknown = 0, Wav, Flac, Vorbis, Opus };

[[nodiscard]] ContainerFormat detectContainer(std::span<const u8> head) noexcept; // 앞 12 바이트 이상 권장
[[nodiscard]] std::string_view containerName(ContainerFormat f) noexcept;
// Ogg 컨테이너 내부의 Vorbis / Opus 스트림까지 구분하여 실제 코덱 종류를 감지한다 (앞 64 바이트 이상 권장)
[[nodiscard]] CodecKind detectCodecKind(std::span<const u8> head) noexcept;
[[nodiscard]] std::string_view codecKindName(CodecKind kind) noexcept;
[[nodiscard]] bool codecAvailable(CodecKind kind) noexcept;

// --- 메타데이터 ------------------------------------------------------------------

inline constexpr usize kMaxMetadataEntries = 256;
inline constexpr usize kMaxMetadataBytes = 64 * 1024;

struct AudioMetadata {
    std::string title;
    std::string artist;
    std::string album;
    std::string comment;
    std::string genre;
    std::string date;
    std::string codec;
    ContainerFormat container = ContainerFormat::Unknown;
    u32 sampleRate = 0;
    u16 channels = 0;
    u32 bitrate = 0;
    u64 frames = 0;
    f64 durationSeconds = 0.0;
    u64 loopStart = 0;
    u64 loopEnd = 0;
    std::vector<std::pair<std::string, std::string>> customTags;
};

// --- 디코더 --------------------------------------------------------------------

struct StreamInfo {
    std::string codec;                                        // "pcm" · "ieee-float" …
    ContainerFormat container = ContainerFormat::Unknown;
    u32 sampleRate = 0;
    ChannelLayout layout;
    SampleFormat sourceFormat = SampleFormat::Unknown;        // 파일 안의 표본 형식
    u64 frames = 0;                                           // 0 = 알 수 없음
    u32 bitrate = 0;                                          // bit/s (모르면 0)
    std::vector<std::pair<std::string, std::string>> metadata; // ("title", "…") 등

    [[nodiscard]] f64 seconds() const noexcept { return framesToSeconds(frames, sampleRate); }
    [[nodiscard]] u16 channels() const noexcept { return layout.channels; }
    [[nodiscard]] AudioMetadata toMetadata() const;
};

class AudioDecoder {
public:
    virtual ~AudioDecoder() = default;
    [[nodiscard]] virtual const StreamInfo& info() const noexcept = 0;
    // 엇갈린 f32 로 최대 frames 프레임 — 읽은 프레임 수 (0 = 끝)
    [[nodiscard]] virtual Result<u64> read(f32* interleaved, u64 frames) = 0;
    [[nodiscard]] virtual Result<void> seek(u64 frame) = 0;
    [[nodiscard]] virtual Result<void> reset() { return seek(0); }
    [[nodiscard]] virtual bool supportsSeek() const noexcept { return true; }
    [[nodiscard]] virtual bool isEndOfStream() const noexcept {
        return info().frames > 0 && position() >= info().frames;
    }
    [[nodiscard]] virtual u64 position() const noexcept = 0;
};

struct DecodedAudio {
    u32 sampleRate = 0;
    ChannelLayout layout;
    std::vector<f32> samples; // 엇갈림, 크기 = frames × channels
    std::vector<std::pair<std::string, std::string>> metadata;

    [[nodiscard]] u16 channels() const noexcept { return layout.channels; }
    [[nodiscard]] u64 frames() const noexcept { return channels() == 0 ? 0 : samples.size() / channels(); }
    [[nodiscard]] f64 seconds() const noexcept { return framesToSeconds(frames(), sampleRate); }
    [[nodiscard]] InterleavedView<const f32> view() const noexcept {
        return {samples.data(), static_cast<u32>(frames()), channels()};
    }
};

struct DecodeOptions {
    // 메모리로 전부 디코드할 때의 상한 (넘으면 OutOfRange — 긴 음원은 스트리밍). 기본 2 시간 @ 48 kHz
    u64 maxFrames = 48'000ull * 60 * 60 * 2;
};

// 디코더를 끝까지 읽어 메모리에 (할당)
[[nodiscard]] Result<DecodedAudio> decodeAll(AudioDecoder& decoder, const DecodeOptions& options = {});

// --- 인코더 --------------------------------------------------------------------

class AudioEncoder {
public:
    virtual ~AudioEncoder() = default;
    [[nodiscard]] virtual Result<void> write(const f32* interleaved, u64 frames) = 0;
    // 머리 크기 고침 · 닫기. 두 번 불러도 된다
    [[nodiscard]] virtual Result<void> finish() = 0;
    [[nodiscard]] virtual u64 framesWritten() const noexcept = 0;
};

// --- 레지스트리 ------------------------------------------------------------------

struct DecoderFactory {
    std::string name; // "wav"
    std::function<bool(std::span<const u8> head)> probe;
    std::function<Result<std::unique_ptr<AudioDecoder>>(std::unique_ptr<ByteSource>)> open;
};

struct EncoderFactory {
    std::string name;      // "wav"
    std::string extension; // ".wav"
    // format.sampleFormat 이 코덱이 지원하지 않으면 Unsupported
    std::function<Result<std::unique_ptr<AudioEncoder>>(const std::filesystem::path&, const AudioFormat&)> create;
};

class CodecRegistry {
public:
    CodecRegistry() = default;               // 비어 있다
    [[nodiscard]] static CodecRegistry withBuiltins(); // WAV 디코더 · 인코더

    // 같은 이름이 있으면 AlreadyExists. 나중에 등록한 것이 감지에서 먼저 (사용자 코덱이 내장보다 앞선다)
    [[nodiscard]] Result<void> registerDecoder(DecoderFactory factory);
    [[nodiscard]] Result<void> registerEncoder(EncoderFactory factory);

    [[nodiscard]] Result<std::unique_ptr<AudioDecoder>> openDecoder(std::unique_ptr<ByteSource> source) const;
    [[nodiscard]] Result<std::unique_ptr<AudioDecoder>> openFile(const std::filesystem::path& path) const;
    [[nodiscard]] Result<std::unique_ptr<AudioDecoder>> openMemory(std::span<const u8> bytes) const;
    // 이름 ("wav") 또는 확장자 (".wav") 로 인코더를 찾는다
    [[nodiscard]] Result<std::unique_ptr<AudioEncoder>> createEncoder(std::string_view nameOrExtension,
                                                                      const std::filesystem::path& path,
                                                                      const AudioFormat& format) const;

    [[nodiscard]] std::vector<std::string> decoderNames() const;
    [[nodiscard]] std::vector<std::string> encoderNames() const;

private:
    std::vector<DecoderFactory> m_decoders;
    std::vector<EncoderFactory> m_encoders;
};

// 내장 코덱을 등록한 전역 레지스트리 (처음 부를 때 만든다). 사용자 코덱도 여기 등록할 수 있다 (시작 때)
[[nodiscard]] CodecRegistry& defaultCodecs();

// 편의: 전역 레지스트리로 전부 디코드 · 헤더만 읽어 메타데이터 조회
[[nodiscard]] Result<DecodedAudio> decodeFile(const std::filesystem::path& path, const DecodeOptions& options = {});
[[nodiscard]] Result<DecodedAudio> decodeMemory(std::span<const u8> bytes, const DecodeOptions& options = {});
[[nodiscard]] Result<AudioMetadata> readMetadataFile(const std::filesystem::path& path);
[[nodiscard]] Result<AudioMetadata> readMetadataMemory(std::span<const u8> bytes);

} // namespace sonoryta
