#include "audio_set.hpp"

#include <samplerate.h>

#include <algorithm>
#include <memory>

#include "wav.hpp"

namespace sl {
namespace {

std::vector<float> toStereo(const WavData& w) {
    std::vector<float> out(size_t(w.frames) * 2);
    for (int64_t i = 0; i < w.frames; ++i) {
        const float* f = &w.samples[size_t(i) * w.channels];
        out[size_t(i) * 2] = f[0];
        out[size_t(i) * 2 + 1] = w.channels > 1 ? f[1] : f[0];
    }
    return out;
}

bool resample(std::vector<float>& stereo, int fromRate, int toRate, std::string& err) {
    const int64_t inFrames = int64_t(stereo.size() / 2);
    const double ratio = double(toRate) / double(fromRate);
    const int64_t outFrames = int64_t(double(inFrames) * ratio + 0.5);
    std::vector<float> out(size_t(outFrames + 16) * 2);
    SRC_DATA d{};
    d.data_in = stereo.data();
    d.input_frames = long(inFrames);
    d.data_out = out.data();
    d.output_frames = long(outFrames + 16);
    d.src_ratio = ratio;
    const int rc = src_simple(&d, SRC_SINC_MEDIUM_QUALITY, 2);
    if (rc != 0) {
        err = std::string("resampling failed: ") + src_strerror(rc);
        return false;
    }
    out.resize(size_t(d.output_frames_gen) * 2);
    stereo.swap(out);
    return true;
}

}  // namespace

AudioSet* loadAudioSet(const std::vector<TrackSource>& sources, int rate, const std::string& version,
                       double timeScale, std::string& err, std::vector<std::string>& warnings) {
    if (sources.empty()) {
        err = "no tracks given";
        return nullptr;
    }
    if (int(sources.size()) > kMaxTracks) {
        err = "too many tracks (max " + std::to_string(kMaxTracks) + ")";
        return nullptr;
    }
    auto set = std::make_unique<AudioSet>();
    set->version = version;
    set->timeScale = timeScale > 0 ? timeScale : 1.0;
    set->rate = rate;

    for (const auto& src : sources) {
        WavData w;
        if (!readWav(src.path, w, err)) return nullptr;
        std::vector<float> stereo = toStereo(w);
        if (w.rate != rate) {
            warnings.push_back(src.name + ": resampled " + std::to_string(w.rate) + " -> " + std::to_string(rate) + " Hz");
            if (!resample(stereo, w.rate, rate, err)) return nullptr;
        }
        set->names.push_back(src.name);
        set->data.push_back(std::move(stereo));
    }

    size_t longest = 0, shortest = SIZE_MAX;
    for (const auto& d : set->data) {
        longest = std::max(longest, d.size());
        shortest = std::min(shortest, d.size());
    }
    if (longest != shortest) {
        // Stems from one separation run are the same length; a click track made
        // elsewhere may be a few frames off. Pad at the end so starts stay aligned.
        warnings.push_back("tracks differed in length by " + std::to_string((longest - shortest) / 2) +
                           " frames; padded with silence at the end");
        for (auto& d : set->data) d.resize(longest, 0.0f);
    }
    set->frames = int64_t(longest / 2);
    return set.release();
}

}  // namespace sl
