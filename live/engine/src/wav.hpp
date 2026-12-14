// WAV reading and streaming WAV writing.
//
// The reader accepts the formats stems usually come in: 16/24/32-bit PCM,
// 32/64-bit float and WAVE_FORMAT_EXTENSIBLE wrappers of those. Everything
// is converted to interleaved float.
//
// The writer always writes 32-bit float. It can rewrite the header while the
// file is still open (flushHeader), so a take that is being recorded is a
// valid, playable file up to the last flush even if the process is killed.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace sl {

struct WavData {
    int rate = 0;
    int channels = 0;
    int64_t frames = 0;
    std::vector<float> samples;  // interleaved, frames * channels
};

bool readWav(const std::string& path, WavData& out, std::string& err);

class WavWriter {
public:
    WavWriter() = default;
    WavWriter(const WavWriter&) = delete;
    WavWriter& operator=(const WavWriter&) = delete;
    ~WavWriter();

    bool open(const std::string& path, int rate, int channels, std::string& err);
    bool write(const float* interleaved, size_t frames);
    // Rewrites the sizes in the header and flushes to the OS.
    bool flushHeader();
    void close();

    bool isOpen() const { return f_ != nullptr; }
    int64_t frames() const { return frames_; }
    int channels() const { return channels_; }

private:
    std::FILE* f_ = nullptr;
    int rate_ = 0;
    int channels_ = 0;
    int64_t frames_ = 0;
};

// Convenience for tests and tools.
bool writeWav(const std::string& path, int rate, int channels, const std::vector<float>& interleaved,
              std::string& err);

}  // namespace sl
