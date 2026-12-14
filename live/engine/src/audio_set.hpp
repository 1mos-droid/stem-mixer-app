// One song's worth of audio held in memory: the stems plus the click track,
// all stereo, all at the engine's sample rate and all the same length, so a
// single frame index addresses the same moment in every track.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sl {

constexpr int kMaxTracks = 8;

struct AudioSet {
    std::string version = "normal";  // "normal" or a practice version such as "practice75"
    // Frames of this set per frame of the original song. A version slowed to
    // 75% speed is 1/0.75 = 1.333 times longer, so its timeScale is 1.333.
    double timeScale = 1.0;
    int rate = 0;
    int64_t frames = 0;
    std::vector<std::string> names;          // track names, e.g. vocals ... click
    std::vector<std::vector<float>> data;    // per track, interleaved stereo, frames * 2
};

struct TrackSource {
    std::string name;
    std::string path;
};

// Reads WAVs, converts each to stereo, resamples to `rate` when needed and
// pads every track to the longest one. Runs on a background thread, never
// in the audio callback. Returns nullptr and sets err on failure.
AudioSet* loadAudioSet(const std::vector<TrackSource>& sources, int rate, const std::string& version,
                       double timeScale, std::string& err, std::vector<std::string>& warnings);

}  // namespace sl
