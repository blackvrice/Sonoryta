#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>

#include "sonoryta/buffer/SampleConvert.hpp"
#include "sonoryta/codec/Wav.hpp"

namespace sonoryta {
namespace {

constexpr u16 kFormatPcm = 1;
constexpr u16 kFormatFloat = 3;
constexpr u16 kFormatExtensible = 0xFFFE;
constexpr u64 kMaxInfoChunk = 64 * 1024; // LIST 덩어리는 이만큼까지만 읽는다
constexpr u64 kReadChunkFrames = 4096;

u16 le16(const u8* p) noexcept {
    return static_cast<u16>(p[0] | (p[1] << 8));
}
u32 le32(const u8* p) noexcept {
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) | (static_cast<u32>(p[2]) << 16) |
           (static_cast<u32>(p[3]) << 24);
}

std::unexpected<Error> bad(std::string what) {
    return makeError(ErrorCode::ParseError, std::format("WAV: {}", what), "wav");
}
std::unexpected<Error> unsupported(std::string what) {
    return makeError(ErrorCode::Unsupported, std::format("WAV: {}", what), "wav");
}

std::string_view infoKey(const u8* id) noexcept {
    struct Pair {
        const char* id;
        const char* key;
    };
    static constexpr Pair kKeys[] = {{"INAM", "title"},   {"IART", "artist"},   {"IPRD", "album"},
                                     {"ICMT", "comment"}, {"ICRD", "date"},     {"IGNR", "genre"},
                                     {"ISFT", "software"}, {"ICOP", "copyright"}, {"ITRK", "track"}};
    for (const Pair& p : kKeys) {
        if (std::memcmp(id, p.id, 4) == 0) {
            return p.key;
        }
    }
    return {};
}

class WavDecoder final : public AudioDecoder {
public:
    static Result<std::unique_ptr<AudioDecoder>> open(std::unique_ptr<ByteSource> src) {
        auto d = std::unique_ptr<WavDecoder>(new WavDecoder(std::move(src)));
        if (auto r = d->parse(); !r) {
            return std::unexpected(r.error());
        }
        return std::unique_ptr<AudioDecoder>(std::move(d));
    }

    const StreamInfo& info() const noexcept override { return m_info; }
    u64 position() const noexcept override { return m_pos; }

    Result<void> seek(u64 frame) override {
        if (frame > m_info.frames) {
            return makeError(ErrorCode::OutOfRange,
                             std::format("WAV: seek {} past end {}", frame, m_info.frames), "wav");
        }
        m_pos = frame;
        return {};
    }

    Result<u64> read(f32* out, u64 frames) override {
        u64 done = 0;
        while (done < frames && m_pos < m_info.frames) {
            const u64 n = std::min({frames - done, m_info.frames - m_pos, kReadChunkFrames});
            const usize bytes = static_cast<usize>(n) * m_blockAlign;
            auto got = m_src->readAt(m_dataOffset + m_pos * m_blockAlign, std::span(m_scratch.data(), bytes));
            if (!got) {
                return std::unexpected(got.error());
            }
            const u64 gotFrames = *got / m_blockAlign;
            if (gotFrames == 0) {
                m_info.frames = m_pos; // 소스가 짧아졌다 — 끝으로 본다
                break;
            }
            f32* dst = out + done * m_info.layout.channels;
            const usize samples = static_cast<usize>(gotFrames) * m_info.layout.channels;
            convertToF32(m_scratch.data(), m_info.sourceFormat, Endian::Little, dst, samples);
            if (isFloat(m_info.sourceFormat)) {
                for (usize i = 0; i < samples; ++i) {
                    const f32 v = dst[i];
                    dst[i] = std::isfinite(v) ? std::clamp(v, -1.f, 1.f) : 0.f;
                }
            }
            done += gotFrames;
            m_pos += gotFrames;
        }
        return done;
    }

private:
    explicit WavDecoder(std::unique_ptr<ByteSource> src) : m_src(std::move(src)) {}

    Result<void> parse() {
        const u64 total = m_src->size();
        std::array<u8, 12> head{};
        auto got = m_src->readAt(0, head);
        if (!got) {
            return std::unexpected(got.error());
        }
        if (*got < 12 || std::memcmp(head.data(), "RIFF", 4) != 0 || std::memcmp(head.data() + 8, "WAVE", 4) != 0) {
            if (*got >= 4 && std::memcmp(head.data(), "RF64", 4) == 0) {
                return unsupported("RF64 (>4 GiB) is not supported yet");
            }
            return bad("not a RIFF WAVE header");
        }
        bool haveFmt = false;
        bool haveData = false;
        u16 format = 0;
        u16 channels = 0;
        u32 rate = 0;
        u32 avgBytes = 0;
        u16 blockAlign = 0;
        u16 bits = 0;
        u32 channelMask = 0;
        u64 dataSize = 0;
        u64 at = 12;
        while (at + 8 <= total) {
            std::array<u8, 8> ch{};
            got = m_src->readAt(at, ch);
            if (!got) {
                return std::unexpected(got.error());
            }
            if (*got < 8) {
                break;
            }
            const u64 size = le32(ch.data() + 4);
            const u64 body = at + 8;
            const u64 avail = total - body;
            if (std::memcmp(ch.data(), "fmt ", 4) == 0) {
                if (size < 16 || size > avail) {
                    return bad("fmt chunk size mismatch");
                }
                std::array<u8, 40> f{};
                const usize want = static_cast<usize>(std::min<u64>(size, f.size()));
                got = m_src->readAt(body, std::span(f.data(), want));
                if (!got) {
                    return std::unexpected(got.error());
                }
                if (*got < want) {
                    return bad("fmt chunk truncated");
                }
                format = le16(f.data());
                channels = le16(f.data() + 2);
                rate = le32(f.data() + 4);
                avgBytes = le32(f.data() + 8);
                blockAlign = le16(f.data() + 12);
                bits = le16(f.data() + 14);
                if (format == kFormatExtensible) {
                    if (size < 40) {
                        return bad("WAVE_FORMAT_EXTENSIBLE fmt chunk too short");
                    }
                    channelMask = le32(f.data() + 20);
                    format = le16(f.data() + 24); // 하위 형식 GUID 의 앞 두 바이트 = PCM 1 · float 3
                }
                haveFmt = true;
            } else if (std::memcmp(ch.data(), "data", 4) == 0) {
                if (!haveData) {
                    m_dataOffset = body;
                    dataSize = std::min(size, avail); // 잘린 파일은 있는 만큼
                    haveData = true;
                }
            } else if (std::memcmp(ch.data(), "LIST", 4) == 0 && size >= 4 && size <= std::min(avail, kMaxInfoChunk)) {
                parseList(body, size);
            }
            const u64 step = 8 + size + (size & 1u); // 홀수 덩어리는 채움 한 바이트
            if (step > total - at) {
                break;
            }
            at += step;
        }
        if (!haveFmt) {
            return bad("missing fmt chunk");
        }
        if (!haveData) {
            return bad("missing data chunk");
        }
        const bool isFloatFmt = format == kFormatFloat;
        if (format != kFormatPcm && !isFloatFmt) {
            return unsupported(std::format("format tag {} (PCM and IEEE float only)", format));
        }
        if (channels < 1 || channels > kMaxChannels) {
            return unsupported(std::format("{} channels (1..{})", channels, kMaxChannels));
        }
        if (rate < kMinSampleRate || rate > kMaxSampleRate) {
            return unsupported(std::format("sample rate {} ({}..{})", rate, kMinSampleRate, kMaxSampleRate));
        }
        SampleFormat sf = SampleFormat::Unknown;
        if (isFloatFmt) {
            sf = bits == 32 ? SampleFormat::F32 : (bits == 64 ? SampleFormat::F64 : SampleFormat::Unknown);
        } else {
            switch (bits) {
            case 8:
                sf = SampleFormat::U8;
                break;
            case 16:
                sf = SampleFormat::S16;
                break;
            case 24:
                sf = SampleFormat::S24;
                break;
            case 32:
                sf = SampleFormat::S32;
                break;
            default:
                break;
            }
        }
        if (sf == SampleFormat::Unknown) {
            return unsupported(std::format("{}-bit {} samples", bits, isFloatFmt ? "float" : "PCM"));
        }
        const u32 sampleBytes = bytesPerSample(sf);
        if (blockAlign != sampleBytes * channels) {
            return bad(std::format("blockAlign {} != channels x sample size {}", blockAlign, sampleBytes * channels));
        }
        m_blockAlign = blockAlign;
        m_info.codec = isFloatFmt ? "ieee-float" : "pcm";
        m_info.container = ContainerFormat::Wav;
        m_info.sampleRate = rate;
        m_info.layout = channelMask != 0 ? ChannelLayout::fromMask(channels, channelMask)
                                         : ChannelLayout::defaultFor(channels);
        m_info.sourceFormat = sf;
        m_info.frames = dataSize / blockAlign;
        m_info.bitrate = avgBytes != 0 ? (avgBytes <= std::numeric_limits<u32>::max() / 8 ? avgBytes * 8 : 0)
                                       : rate * blockAlign * 8;
        m_scratch.resize(static_cast<usize>(kReadChunkFrames) * blockAlign);
        return {};
    }

    void parseList(u64 body, u64 size) {
        std::vector<u8> buf(static_cast<usize>(size));
        auto got = m_src->readAt(body, buf);
        if (!got || *got < size || std::memcmp(buf.data(), "INFO", 4) != 0) {
            return;
        }
        usize at = 4;
        while (at + 8 <= buf.size()) {
            const usize n = le32(buf.data() + at + 4);
            if (n > buf.size() - at - 8) {
                break;
            }
            const std::string_view key = infoKey(buf.data() + at);
            if (!key.empty()) {
                std::string value(reinterpret_cast<const char*>(buf.data() + at + 8), n);
                while (!value.empty() && value.back() == '\0') {
                    value.pop_back();
                }
                m_info.metadata.emplace_back(std::string(key), std::move(value));
            }
            at += 8 + n + (n & 1u);
        }
    }

    std::unique_ptr<ByteSource> m_src;
    StreamInfo m_info;
    u64 m_dataOffset = 0;
    u32 m_blockAlign = 0;
    u64 m_pos = 0;
    std::vector<u8> m_scratch;
};

} // namespace

bool probeWav(std::span<const u8> head) noexcept {
    return head.size() >= 12 && std::memcmp(head.data(), "RIFF", 4) == 0 && std::memcmp(head.data() + 8, "WAVE", 4) == 0;
}

Result<std::unique_ptr<AudioDecoder>> openWavDecoder(std::unique_ptr<ByteSource> source) {
    if (!source) {
        return makeError(ErrorCode::InvalidArgument, "null byte source", "wav");
    }
    return WavDecoder::open(std::move(source));
}

Result<DecodedAudio> decodeWav(std::span<const u8> bytes, const DecodeOptions& options) {
    auto dec = openWavDecoder(memorySource(bytes));
    if (!dec) {
        return std::unexpected(dec.error());
    }
    return decodeAll(**dec, options);
}

} // namespace sonoryta
