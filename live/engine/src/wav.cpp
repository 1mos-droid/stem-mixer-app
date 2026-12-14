#include "wav.hpp"

#include <cstring>
#include <memory>

namespace sl {
namespace {

uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

struct FileCloser {
    void operator()(std::FILE* f) const {
        if (f) std::fclose(f);
    }
};
using FilePtr = std::unique_ptr<std::FILE, FileCloser>;

void put16(std::FILE* f, uint16_t v) {
    uint8_t b[2] = {uint8_t(v), uint8_t(v >> 8)};
    std::fwrite(b, 1, 2, f);
}
void put32(std::FILE* f, uint32_t v) {
    uint8_t b[4] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
    std::fwrite(b, 1, 4, f);
}

constexpr uint16_t kFormatPcm = 1;
constexpr uint16_t kFormatFloat = 3;
constexpr uint16_t kFormatExtensible = 0xFFFE;

// Header layout written by WavWriter (all offsets in bytes):
//   0 RIFF size@4 WAVE | 12 fmt (18-byte body) | 38 fact (4-byte body) | 50 data size@54 | 58 samples
constexpr long kRiffSizeOffset = 4;
constexpr long kFactCountOffset = 46;
constexpr long kDataSizeOffset = 54;
constexpr long kHeaderBytes = 58;

}  // namespace

bool readWav(const std::string& path, WavData& out, std::string& err) {
    FilePtr f(std::fopen(path.c_str(), "rb"));
    if (!f) {
        err = "cannot open " + path;
        return false;
    }
    uint8_t hdr[12];
    if (std::fread(hdr, 1, 12, f.get()) != 12 || std::memcmp(hdr, "RIFF", 4) != 0 ||
        std::memcmp(hdr + 8, "WAVE", 4) != 0) {
        err = path + " is not a RIFF/WAVE file";
        return false;
    }

    uint16_t format = 0, channels = 0, bits = 0, blockAlign = 0;
    uint32_t rate = 0;
    bool haveFmt = false;
    std::vector<uint8_t> data;
    bool haveData = false;

    uint8_t ch[8];
    while (std::fread(ch, 1, 8, f.get()) == 8) {
        uint32_t size = le32(ch + 4);
        if (std::memcmp(ch, "fmt ", 4) == 0) {
            if (size < 16 || size > 1024) {
                err = path + ": bad fmt chunk";
                return false;
            }
            std::vector<uint8_t> fmt(size);
            if (std::fread(fmt.data(), 1, size, f.get()) != size) break;
            format = le16(&fmt[0]);
            channels = le16(&fmt[2]);
            rate = le32(&fmt[4]);
            blockAlign = le16(&fmt[12]);
            bits = le16(&fmt[14]);
            if (format == kFormatExtensible && size >= 26) format = le16(&fmt[24]);
            haveFmt = true;
        } else if (std::memcmp(ch, "data", 4) == 0) {
            // Files written by a crashed recorder can carry a stale size; read what is there.
            long here = std::ftell(f.get());
            std::fseek(f.get(), 0, SEEK_END);
            long end = std::ftell(f.get());
            std::fseek(f.get(), here, SEEK_SET);
            uint64_t avail = end > here ? uint64_t(end - here) : 0;
            uint64_t want = (size == 0 || size == 0xFFFFFFFFu || size > avail) ? avail : size;
            data.resize(want);
            if (want && std::fread(data.data(), 1, want, f.get()) != want) {
                err = path + ": short read";
                return false;
            }
            haveData = true;
            break;
        } else {
            std::fseek(f.get(), long(size + (size & 1)), SEEK_CUR);
        }
    }
    if (!haveFmt || !haveData) {
        err = path + ": missing fmt or data chunk";
        return false;
    }
    if (channels == 0 || rate == 0) {
        err = path + ": zero channels or sample rate";
        return false;
    }
    const int bytesPer = bits / 8;
    if (blockAlign == 0) blockAlign = uint16_t(bytesPer * channels);
    const bool okPcm = format == kFormatPcm && (bits == 16 || bits == 24 || bits == 32 || bits == 8);
    const bool okFloat = format == kFormatFloat && (bits == 32 || bits == 64);
    if (!okPcm && !okFloat) {
        err = path + ": unsupported WAV format " + std::to_string(format) + " / " + std::to_string(bits) + " bit";
        return false;
    }

    const int64_t frames = int64_t(data.size() / blockAlign);
    out.rate = int(rate);
    out.channels = channels;
    out.frames = frames;
    out.samples.assign(size_t(frames) * channels, 0.0f);

    for (int64_t i = 0; i < frames; ++i) {
        const uint8_t* frame = data.data() + size_t(i) * blockAlign;
        for (int c = 0; c < channels; ++c) {
            const uint8_t* p = frame + c * bytesPer;
            float v = 0.0f;
            if (okFloat && bits == 32) {
                uint32_t u = le32(p);
                std::memcpy(&v, &u, 4);
            } else if (okFloat && bits == 64) {
                uint64_t u = uint64_t(le32(p)) | (uint64_t(le32(p + 4)) << 32);
                double d;
                std::memcpy(&d, &u, 8);
                v = float(d);
            } else if (bits == 8) {
                v = (float(p[0]) - 128.0f) / 128.0f;
            } else if (bits == 16) {
                v = float(int16_t(le16(p))) / 32768.0f;
            } else if (bits == 24) {
                int32_t s = int32_t((uint32_t(p[0]) << 8) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 24)) >> 8;
                v = float(s) / 8388608.0f;
            } else {
                v = float(double(int32_t(le32(p))) / 2147483648.0);
            }
            out.samples[size_t(i) * channels + c] = v;
        }
    }
    return true;
}

WavWriter::~WavWriter() { close(); }

bool WavWriter::open(const std::string& path, int rate, int channels, std::string& err) {
    close();
    f_ = std::fopen(path.c_str(), "wb");
    if (!f_) {
        err = "cannot create " + path;
        return false;
    }
    rate_ = rate;
    channels_ = channels;
    frames_ = 0;

    const uint16_t blockAlign = uint16_t(channels * 4);
    std::fwrite("RIFF", 1, 4, f_);
    put32(f_, 0);  // patched
    std::fwrite("WAVE", 1, 4, f_);
    std::fwrite("fmt ", 1, 4, f_);
    put32(f_, 18);
    put16(f_, kFormatFloat);
    put16(f_, uint16_t(channels));
    put32(f_, uint32_t(rate));
    put32(f_, uint32_t(rate) * blockAlign);
    put16(f_, blockAlign);
    put16(f_, 32);
    put16(f_, 0);  // cbSize
    std::fwrite("fact", 1, 4, f_);
    put32(f_, 4);
    put32(f_, 0);  // patched
    std::fwrite("data", 1, 4, f_);
    put32(f_, 0);  // patched
    if (std::ftell(f_) != kHeaderBytes) {
        err = "header write failed for " + path;
        close();
        return false;
    }
    return flushHeader();
}

bool WavWriter::write(const float* interleaved, size_t frames) {
    if (!f_) return false;
    // x86 and ARM Linux are little-endian, so floats go out as-is.
    size_t n = frames * size_t(channels_);
    if (std::fwrite(interleaved, sizeof(float), n, f_) != n) return false;
    frames_ += int64_t(frames);
    return true;
}

bool WavWriter::flushHeader() {
    if (!f_) return false;
    const uint64_t dataBytes = uint64_t(frames_) * uint64_t(channels_) * 4u;
    const uint32_t data32 = dataBytes > 0xFFFFFFFFull - kHeaderBytes ? 0xFFFFFFFFu : uint32_t(dataBytes);
    const uint32_t riff32 = dataBytes > 0xFFFFFFFFull - kHeaderBytes ? 0xFFFFFFFFu : uint32_t(dataBytes + kHeaderBytes - 8);
    long end = std::ftell(f_);
    bool ok = std::fseek(f_, kRiffSizeOffset, SEEK_SET) == 0;
    put32(f_, riff32);
    ok = ok && std::fseek(f_, kFactCountOffset, SEEK_SET) == 0;
    put32(f_, uint32_t(frames_));
    ok = ok && std::fseek(f_, kDataSizeOffset, SEEK_SET) == 0;
    put32(f_, data32);
    ok = ok && std::fseek(f_, end, SEEK_SET) == 0;
    ok = ok && std::fflush(f_) == 0;
    return ok;
}

void WavWriter::close() {
    if (!f_) return;
    flushHeader();
    std::fclose(f_);
    f_ = nullptr;
}

bool writeWav(const std::string& path, int rate, int channels, const std::vector<float>& interleaved,
              std::string& err) {
    WavWriter w;
    if (!w.open(path, rate, channels, err)) return false;
    if (!w.write(interleaved.data(), interleaved.size() / size_t(channels))) {
        err = "write failed for " + path;
        return false;
    }
    w.close();
    return true;
}

}  // namespace sl
