#include <algorithm>
#include <cstdio>
#include <cstring>
#include <format>
#include <limits>

#include "sonoryta/buffer/SampleConvert.hpp"
#include "sonoryta/codec/Wav.hpp"

namespace sonoryta {
namespace {

constexpr u64 kMaxRiffBytes = 0xFFFF'FFFFull;

void put16(std::vector<u8>& b, u16 v) {
    b.push_back(static_cast<u8>(v));
    b.push_back(static_cast<u8>(v >> 8));
}
void put32(std::vector<u8>& b, u32 v) {
    for (int i = 0; i < 4; ++i) {
        b.push_back(static_cast<u8>(v >> (8 * i)));
    }
}
void tag(std::vector<u8>& b, const char* t) {
    b.insert(b.end(), t, t + 4);
}

bool encodable(SampleFormat f) noexcept {
    return f == SampleFormat::U8 || f == SampleFormat::S16 || f == SampleFormat::S24 || f == SampleFormat::S32 ||
           f == SampleFormat::F32 || f == SampleFormat::F64;
}

// RIFF 머리 + fmt + data 덩어리 머리 (dataBytes 는 나중에 고칠 수 있다)
std::vector<u8> header(u32 rate, ChannelLayout layout, SampleFormat sf, u32 dataBytes) {
    const u16 channels = layout.channels;
    const u16 bits = static_cast<u16>(bytesPerSample(sf) * 8);
    const u16 blockAlign = static_cast<u16>(bytesPerSample(sf) * channels);
    const bool standardLayout = !layout.hasPositions() || layout == ChannelLayout::mono() || layout == ChannelLayout::stereo();
    const bool extensible = channels > 2 || (bits > 16 && !isFloat(sf)) || !standardLayout;
    const u16 tagValue = isFloat(sf) ? 3 : 1;
    std::vector<u8> b;
    const u32 fmtSize = extensible ? 40 : 16;
    tag(b, "RIFF");
    put32(b, 4 + (8 + fmtSize) + 8 + dataBytes + (dataBytes & 1u));
    tag(b, "WAVE");
    tag(b, "fmt ");
    put32(b, fmtSize);
    put16(b, extensible ? 0xFFFE : tagValue);
    put16(b, channels);
    put32(b, rate);
    put32(b, rate * blockAlign);
    put16(b, blockAlign);
    put16(b, bits);
    if (extensible) {
        put16(b, 22);
        put16(b, bits); // valid bits
        put32(b, layout.hasPositions() ? layout.mask : 0);
        // KSDATAFORMAT_SUBTYPE_PCM / IEEE_FLOAT: {0000000X-0000-0010-8000-00AA00389B71}
        put16(b, tagValue);
        static constexpr u8 kGuidTail[14] = {0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80,
                                             0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};
        b.insert(b.end(), kGuidTail, kGuidTail + 14);
    }
    tag(b, "data");
    put32(b, dataBytes);
    return b;
}

Result<void> checkArgs(u32 rate, ChannelLayout layout, SampleFormat sf) {
    if (!encodable(sf)) {
        return makeError(ErrorCode::Unsupported, std::format("WAV: cannot encode {}", sampleFormatName(sf)), "wav");
    }
    AudioFormat f{rate, layout, sf};
    return f.validate();
}

class WavFileWriter final : public AudioEncoder {
public:
    WavFileWriter(std::FILE* file, AudioFormat fmt) : m_file(file), m_fmt(fmt) {}
    ~WavFileWriter() override { (void)finish(); }

    Result<void> write(const f32* interleaved, u64 frames) override {
        if (m_file == nullptr) {
            return makeError(ErrorCode::InvalidArgument, "WAV writer already finished", "wav");
        }
        const u64 bpf = m_fmt.bytesPerFrame();
        if (frames > (kMaxRiffBytes - 1024 - m_dataBytes) / bpf) {
            return makeError(ErrorCode::OutOfRange, "WAV: file would exceed 4 GiB (RF64 not supported yet)", "wav");
        }
        constexpr u64 kChunk = 2048;
        u64 done = 0;
        while (done < frames) {
            const u64 n = std::min(kChunk, frames - done);
            const usize samples = static_cast<usize>(n) * m_fmt.channels();
            m_scratch.resize(static_cast<usize>(n * bpf));
            convertFromF32(interleaved + done * m_fmt.channels(), m_fmt.sampleFormat, Endian::Little, m_scratch.data(),
                           samples);
            if (std::fwrite(m_scratch.data(), 1, m_scratch.size(), m_file) != m_scratch.size()) {
                return makeError(ErrorCode::IoError, "WAV: write failed", "wav");
            }
            done += n;
            m_dataBytes += n * bpf;
            m_frames += n;
        }
        return {};
    }

    Result<void> finish() override {
        if (m_file == nullptr) {
            return {};
        }
        bool ok = true;
        if ((m_dataBytes & 1u) != 0) {
            const u8 pad = 0;
            ok = std::fwrite(&pad, 1, 1, m_file) == 1;
        }
        const auto h = header(m_fmt.sampleRate, m_fmt.layout, m_fmt.sampleFormat, static_cast<u32>(m_dataBytes));
        ok = ok && std::fseek(m_file, 0, SEEK_SET) == 0 && std::fwrite(h.data(), 1, h.size(), m_file) == h.size();
        ok = (std::fclose(m_file) == 0) && ok;
        m_file = nullptr;
        if (!ok) {
            return makeError(ErrorCode::IoError, "WAV: finishing file failed", "wav");
        }
        return {};
    }

    u64 framesWritten() const noexcept override { return m_frames; }

private:
    std::FILE* m_file;
    AudioFormat m_fmt;
    u64 m_dataBytes = 0;
    u64 m_frames = 0;
    std::vector<u8> m_scratch;
};

} // namespace

Result<std::vector<u8>> encodeWav(InterleavedView<const f32> audio, u32 sampleRate, ChannelLayout layout,
                                  SampleFormat sampleFormat) {
    if (auto r = checkArgs(sampleRate, layout, sampleFormat); !r) {
        return std::unexpected(r.error());
    }
    if (audio.channels() != layout.channels) {
        return makeError(ErrorCode::InvalidArgument,
                         std::format("WAV: buffer has {} channels, layout {}", audio.channels(), layout.channels), "wav");
    }
    const u64 dataBytes = static_cast<u64>(audio.frames()) * bytesPerSample(sampleFormat) * layout.channels;
    if (dataBytes > kMaxRiffBytes - 1024) {
        return makeError(ErrorCode::OutOfRange, "WAV: data exceeds 4 GiB (RF64 not supported yet)", "wav");
    }
    std::vector<u8> out = header(sampleRate, layout, sampleFormat, static_cast<u32>(dataBytes));
    const usize headerSize = out.size();
    out.resize(headerSize + static_cast<usize>(dataBytes) + (dataBytes & 1u), 0);
    convertFromF32(audio.data(), sampleFormat, Endian::Little, out.data() + headerSize, audio.samples());
    return out;
}

Result<std::unique_ptr<AudioEncoder>> createWavFileWriter(const std::filesystem::path& path, const AudioFormat& format) {
    if (auto r = checkArgs(format.sampleRate, format.layout, format.sampleFormat); !r) {
        return std::unexpected(r.error());
    }
#if defined(_WIN32)
    std::FILE* f = _wfopen(path.c_str(), L"wb");
#else
    std::FILE* f = std::fopen(path.c_str(), "wb");
#endif
    if (f == nullptr) {
        return makeError(ErrorCode::IoError, "WAV: cannot create file", path.string());
    }
    const auto h = header(format.sampleRate, format.layout, format.sampleFormat, 0); // 크기는 finish 에서
    if (std::fwrite(h.data(), 1, h.size(), f) != h.size()) {
        std::fclose(f);
        return makeError(ErrorCode::IoError, "WAV: header write failed", path.string());
    }
    return std::unique_ptr<AudioEncoder>(std::make_unique<WavFileWriter>(f, format));
}

} // namespace sonoryta
