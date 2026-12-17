#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <format>
#include <limits>
#include <mutex>

#include "sonoryta/codec/Codec.hpp"
#include "sonoryta/codec/Wav.hpp"

namespace sonoryta {
namespace {

class MemorySource final : public ByteSource {
public:
    explicit MemorySource(std::span<const u8> bytes) : m_view(bytes) {}
    explicit MemorySource(std::vector<u8> bytes) : m_owned(std::move(bytes)), m_view(m_owned) {}

    Result<usize> readAt(u64 offset, std::span<u8> out) override {
        if (offset >= m_view.size()) {
            return usize{0};
        }
        const usize n = static_cast<usize>(std::min<u64>(out.size(), m_view.size() - offset));
        std::memcpy(out.data(), m_view.data() + offset, n);
        return n;
    }
    u64 size() const override { return m_view.size(); }

private:
    std::vector<u8> m_owned;
    std::span<const u8> m_view;
};

class FileSource final : public ByteSource {
public:
    FileSource(std::FILE* f, u64 size, std::string name) : m_file(f), m_size(size), m_name(std::move(name)) {}
    ~FileSource() override { std::fclose(m_file); }

    Result<usize> readAt(u64 offset, std::span<u8> out) override {
        if (offset >= m_size) {
            return usize{0};
        }
        if (offset != m_cursor) {
#if defined(_WIN32)
            const int rc = _fseeki64(m_file, static_cast<long long>(offset), SEEK_SET);
#else
            const int rc = fseeko(m_file, static_cast<off_t>(offset), SEEK_SET);
#endif
            if (rc != 0) {
                return makeError(ErrorCode::IoError, "seek failed", m_name);
            }
            m_cursor = offset;
        }
        const usize n = std::fread(out.data(), 1, out.size(), m_file);
        if (n < out.size() && std::ferror(m_file) != 0) {
            return makeError(ErrorCode::IoError, "read failed", m_name);
        }
        m_cursor += n;
        return n;
    }
    u64 size() const override { return m_size; }

private:
    std::FILE* m_file;
    u64 m_size;
    u64 m_cursor = 0;
    std::string m_name;
};

std::string lower(std::string_view s) {
    std::string r(s);
    for (char& c : r) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return r;
}

} // namespace

std::unique_ptr<ByteSource> memorySource(std::span<const u8> bytes) {
    return std::make_unique<MemorySource>(bytes);
}

std::unique_ptr<ByteSource> memorySource(std::vector<u8> bytes) {
    return std::make_unique<MemorySource>(std::move(bytes));
}

Result<std::unique_ptr<ByteSource>> openFileSource(const std::filesystem::path& path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        return axiontela::makeSystemError(ec, "cannot stat audio file", path.string());
    }
#if defined(_WIN32)
    std::FILE* f = _wfopen(path.c_str(), L"rb");
#else
    std::FILE* f = std::fopen(path.c_str(), "rb");
#endif
    if (f == nullptr) {
        return makeError(ErrorCode::IoError, "cannot open audio file", path.string());
    }
    return std::unique_ptr<ByteSource>(std::make_unique<FileSource>(f, static_cast<u64>(size), path.string()));
}

ContainerFormat detectContainer(std::span<const u8> h) noexcept {
    auto is = [&](usize at, const char* tag) { return h.size() >= at + 4 && std::memcmp(h.data() + at, tag, 4) == 0; };
    if (is(0, "RIFF") && is(8, "WAVE")) {
        return ContainerFormat::Wav;
    }
    if (is(0, "RF64") && is(8, "WAVE")) {
        return ContainerFormat::Rf64;
    }
    if (is(0, "fLaC")) {
        return ContainerFormat::Flac;
    }
    if (is(0, "OggS")) {
        return ContainerFormat::Ogg;
    }
    if (is(0, "FORM") && (is(8, "AIFF") || is(8, "AIFC"))) {
        return ContainerFormat::Aiff;
    }
    if (h.size() >= 3 && std::memcmp(h.data(), "ID3", 3) == 0) {
        return ContainerFormat::Mp3;
    }
    // MPEG 오디오 프레임 동기 (11 비트) + layer III
    if (h.size() >= 2 && h[0] == 0xFF && (h[1] & 0xE0) == 0xE0 && (h[1] & 0x06) == 0x02) {
        return ContainerFormat::Mp3;
    }
    return ContainerFormat::Unknown;
}

std::string_view containerName(ContainerFormat f) noexcept {
    switch (f) {
    case ContainerFormat::Wav:
        return "WAV";
    case ContainerFormat::Rf64:
        return "RF64";
    case ContainerFormat::Flac:
        return "FLAC";
    case ContainerFormat::Ogg:
        return "Ogg";
    case ContainerFormat::Mp3:
        return "MP3";
    case ContainerFormat::Aiff:
        return "AIFF";
    case ContainerFormat::Unknown:
        break;
    }
    return "unknown";
}

CodecKind detectCodecKind(std::span<const u8> h) noexcept {
    const ContainerFormat c = detectContainer(h);
    switch (c) {
    case ContainerFormat::Wav:
        return CodecKind::Wav;
    case ContainerFormat::Flac:
        return CodecKind::Flac;
    case ContainerFormat::Ogg: {
        // Ogg 첫 페이지 페이로드에서 OpusHead 또는 \x01vorbis 시그니처 검색
        for (usize i = 0; i + 8 <= h.size(); ++i) {
            if (std::memcmp(h.data() + i, "OpusHead", 8) == 0) {
                return CodecKind::Opus;
            }
        }
        for (usize i = 0; i + 7 <= h.size(); ++i) {
            if (h[i] == 0x01 && std::memcmp(h.data() + i + 1, "vorbis", 6) == 0) {
                return CodecKind::Vorbis;
            }
        }
        return CodecKind::Unknown;
    }
    default:
        return CodecKind::Unknown;
    }
}

std::string_view codecKindName(CodecKind kind) noexcept {
    switch (kind) {
    case CodecKind::Wav:
        return "WAV";
    case CodecKind::Flac:
        return "FLAC";
    case CodecKind::Vorbis:
        return "Vorbis";
    case CodecKind::Opus:
        return "Opus";
    case CodecKind::Unknown:
        break;
    }
    return "unknown";
}

bool codecAvailable(CodecKind kind) noexcept {
    switch (kind) {
    case CodecKind::Wav:
        return true;
    case CodecKind::Flac:
#if defined(SONORYTA_HAS_FLAC)
        return true;
#else
        return false;
#endif
    case CodecKind::Vorbis:
#if defined(SONORYTA_HAS_VORBIS)
        return true;
#else
        return false;
#endif
    case CodecKind::Opus:
#if defined(SONORYTA_HAS_OPUS)
        return true;
#else
        return false;
#endif
    case CodecKind::Unknown:
        return false;
    }
    return false;
}

AudioMetadata StreamInfo::toMetadata() const {
    AudioMetadata m;
    m.codec = codec;
    m.container = container;
    m.sampleRate = sampleRate;
    m.channels = layout.channels;
    m.bitrate = bitrate;
    m.frames = frames;
    m.durationSeconds = seconds();
    usize totalBytes = 0;
    for (const auto& [k, v] : metadata) {
        if (m.customTags.size() >= kMaxMetadataEntries) {
            break;
        }
        totalBytes += k.size() + v.size();
        if (totalBytes > kMaxMetadataBytes) {
            break;
        }
        if (k == "title") {
            m.title = v;
        } else if (k == "artist") {
            m.artist = v;
        } else if (k == "album") {
            m.album = v;
        } else if (k == "comment") {
            m.comment = v;
        } else if (k == "genre") {
            m.genre = v;
        } else if (k == "date") {
            m.date = v;
        } else {
            m.customTags.emplace_back(k, v);
        }
    }
    return m;
}

Result<DecodedAudio> decodeAll(AudioDecoder& decoder, const DecodeOptions& options) {
    const StreamInfo& info = decoder.info();
    const u16 ch = info.layout.channels;
    if (ch == 0) {
        return makeError(ErrorCode::InvalidArgument, "decoder reports zero channels");
    }
    if (info.frames > options.maxFrames) {
        return makeError(ErrorCode::OutOfRange,
                         std::format("{} frames exceeds limit {} (use streaming)", info.frames, options.maxFrames));
    }
    if (info.frames > std::numeric_limits<usize>::max() / ch / sizeof(f32)) {
        return makeError(ErrorCode::OutOfRange, "audio too large for memory");
    }
    DecodedAudio out;
    out.sampleRate = info.sampleRate;
    out.layout = info.layout;
    out.metadata = info.metadata;
    constexpr u64 kChunk = 16384;
    if (info.frames != 0) {
        out.samples.resize(static_cast<usize>(info.frames) * ch);
        u64 done = 0;
        while (done < info.frames) {
            auto r = decoder.read(out.samples.data() + done * ch, std::min(kChunk, info.frames - done));
            if (!r) {
                return std::unexpected(r.error());
            }
            if (*r == 0) {
                break;
            }
            done += *r;
        }
        out.samples.resize(static_cast<usize>(done) * ch);
        return out;
    }
    // 길이를 모르는 디코더: 끝까지 늘려 가며
    std::vector<f32> chunk(static_cast<usize>(kChunk) * ch);
    while (true) {
        auto r = decoder.read(chunk.data(), kChunk);
        if (!r) {
            return std::unexpected(r.error());
        }
        if (*r == 0) {
            break;
        }
        if (out.frames() + *r > options.maxFrames) {
            return makeError(ErrorCode::OutOfRange, std::format("decoded audio exceeds limit {}", options.maxFrames));
        }
        out.samples.insert(out.samples.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(*r * ch));
    }
    return out;
}

CodecRegistry CodecRegistry::withBuiltins() {
    CodecRegistry r;
    (void)r.registerDecoder({"wav", [](std::span<const u8> h) { return probeWav(h); },
                             [](std::unique_ptr<ByteSource> s) { return openWavDecoder(std::move(s)); }});
    (void)r.registerEncoder({"wav", ".wav", [](const std::filesystem::path& p, const AudioFormat& f) {
                                 return createWavFileWriter(p, f);
                             }});
    return r;
}

Result<void> CodecRegistry::registerDecoder(DecoderFactory factory) {
    if (factory.name.empty() || !factory.probe || !factory.open) {
        return makeError(ErrorCode::InvalidArgument, "decoder factory needs name, probe and open");
    }
    if (std::ranges::any_of(m_decoders, [&](const DecoderFactory& d) { return d.name == factory.name; })) {
        return makeError(ErrorCode::AlreadyExists, std::format("decoder '{}' already registered", factory.name));
    }
    m_decoders.insert(m_decoders.begin(), std::move(factory));
    return {};
}

Result<void> CodecRegistry::registerEncoder(EncoderFactory factory) {
    if (factory.name.empty() || !factory.create) {
        return makeError(ErrorCode::InvalidArgument, "encoder factory needs name and create");
    }
    if (std::ranges::any_of(m_encoders, [&](const EncoderFactory& e) { return e.name == factory.name; })) {
        return makeError(ErrorCode::AlreadyExists, std::format("encoder '{}' already registered", factory.name));
    }
    m_encoders.insert(m_encoders.begin(), std::move(factory));
    return {};
}

Result<std::unique_ptr<AudioDecoder>> CodecRegistry::openDecoder(std::unique_ptr<ByteSource> source) const {
    if (!source) {
        return makeError(ErrorCode::InvalidArgument, "null byte source");
    }
    std::array<u8, 64> head{};
    auto got = source->readAt(0, head);
    if (!got) {
        return std::unexpected(got.error());
    }
    const std::span<const u8> h(head.data(), *got);
    for (const DecoderFactory& d : m_decoders) {
        if (d.probe(h)) {
            return d.open(std::move(source));
        }
    }
    const ContainerFormat c = detectContainer(h);
    if (c != ContainerFormat::Unknown) {
        return makeError(ErrorCode::Unsupported,
                         std::format("{} detected but no decoder is registered for it", containerName(c)));
    }
    return makeError(ErrorCode::Unsupported, "unrecognized audio format");
}

Result<std::unique_ptr<AudioDecoder>> CodecRegistry::openFile(const std::filesystem::path& path) const {
    auto src = openFileSource(path);
    if (!src) {
        return std::unexpected(src.error());
    }
    auto dec = openDecoder(std::move(*src));
    if (!dec) {
        Error e = dec.error();
        if (e.context.empty()) {
            e.context = path.string();
        }
        return std::unexpected(std::move(e));
    }
    return dec;
}

Result<std::unique_ptr<AudioDecoder>> CodecRegistry::openMemory(std::span<const u8> bytes) const {
    return openDecoder(memorySource(bytes));
}

Result<std::unique_ptr<AudioEncoder>> CodecRegistry::createEncoder(std::string_view nameOrExtension,
                                                                  const std::filesystem::path& path,
                                                                  const AudioFormat& format) const {
    const std::string key = lower(nameOrExtension);
    for (const EncoderFactory& e : m_encoders) {
        if (e.name == key || lower(e.extension) == key) {
            return e.create(path, format);
        }
    }
    return makeError(ErrorCode::Unsupported, std::format("no encoder named '{}'", nameOrExtension));
}

std::vector<std::string> CodecRegistry::decoderNames() const {
    std::vector<std::string> r;
    for (const auto& d : m_decoders) {
        r.push_back(d.name);
    }
    return r;
}

std::vector<std::string> CodecRegistry::encoderNames() const {
    std::vector<std::string> r;
    for (const auto& e : m_encoders) {
        r.push_back(e.name);
    }
    return r;
}

CodecRegistry& defaultCodecs() {
    static CodecRegistry registry = CodecRegistry::withBuiltins();
    return registry;
}

Result<DecodedAudio> decodeFile(const std::filesystem::path& path, const DecodeOptions& options) {
    auto dec = defaultCodecs().openFile(path);
    if (!dec) {
        return std::unexpected(dec.error());
    }
    return decodeAll(**dec, options);
}

Result<DecodedAudio> decodeMemory(std::span<const u8> bytes, const DecodeOptions& options) {
    auto dec = defaultCodecs().openMemory(bytes);
    if (!dec) {
        return std::unexpected(dec.error());
    }
    return decodeAll(**dec, options);
}

Result<AudioMetadata> readMetadataFile(const std::filesystem::path& path) {
    auto dec = defaultCodecs().openFile(path);
    if (!dec) {
        return std::unexpected(dec.error());
    }
    return (*dec)->info().toMetadata();
}

Result<AudioMetadata> readMetadataMemory(std::span<const u8> bytes) {
    auto dec = defaultCodecs().openMemory(bytes);
    if (!dec) {
        return std::unexpected(dec.error());
    }
    return (*dec)->info().toMetadata();
}

} // namespace sonoryta
