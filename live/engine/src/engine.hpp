// The real-time mixer.
//
// Engine::process() runs inside the audio callback. It never allocates,
// never touches the disk or the network and never takes a lock. Everything
// it needs arrives through lock-free queues:
//
//   control thread --Cmd--> process()        (applied at the start of a block,
//                                              i.e. on an audio-frame boundary)
//   process() --retired AudioSet*--> control thread (freed there)
//   process() --input samples--> recorder ring --> disk writer thread
//
// All tracks of a song are read with ONE frame index, so stems and click
// share a single sample clock and cannot drift apart.
#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "audio_set.hpp"
#include "spsc.hpp"

namespace sl {

struct Cmd {
    enum Op : uint8_t {
        Play,
        Pause,
        Seek,      // a = song seconds
        Gain,      // track, a = linear gain
        Mute,      // track, flag
        Solo,      // track, flag
        Master,    // a = linear gain
        Loop,      // a = start, b = end (song seconds), flag = enabled
        Swap,      // ptr = AudioSet*, flag = keep position (switch version of the same song)
        Xfade,     // a = crossfade milliseconds
        RecStart,  // ptr = SampleRing*, track = first input channel, flag = channel count, a = latency frames
        RecStop,
        Monitor,   // a = software monitor gain (0 = off)
        ClickTrack // track = index of the click track or -1
    };
    Op op = Play;
    int track = -1;
    int flag = 0;
    double a = 0.0;
    double b = 0.0;
    void* ptr = nullptr;
};

// A change in what the song timeline is doing while a take is recorded.
// streamFrame counts frames since the stream started.
struct TimelineEvent {
    int64_t streamFrame = 0;
    int64_t setFrame = 0;
    double timeScale = 1.0;
    int playing = 0;
    // 0 = mapping change, 1 = recording started, 2 = input tail captured (take complete),
    // 3 = song output for the take ended, 4 = gap: setFrame input frames were lost here
    int kind = 0;
};

class Engine {
public:
    Engine(int rate, int maxBlock);
    ~Engine();

    int rate() const { return rate_; }

    // ---- control side (any one non-real-time thread)
    bool send(const Cmd& c) { return cmds_.push(c); }
    bool popRetired(AudioSet*& s) { return retired_.pop(s); }
    bool popTimeline(TimelineEvent& e) { return timeline_.pop(e); }

    // ---- real-time side
    // in: interleaved, inChannels wide (may be null when inChannels == 0)
    // out: interleaved, outChannels wide; the mix goes to the first two channels
    void process(const float* in, int inChannels, float* out, int outChannels, int frames);

    // ---- published state (written by process(), read by the control thread)
    std::atomic<int64_t> statPosFrames{0};  // in frames of the current set
    std::atomic<int64_t> statSetFrames{0};
    std::atomic<double> statTimeScale{1.0};
    std::atomic<bool> statPlaying{false};
    std::atomic<bool> statHasSet{false};
    std::atomic<uint64_t> statLoops{0};          // loop seams crossed
    std::atomic<uint64_t> statLimiterFrames{0};  // frames where the safety limiter reduced gain
    std::atomic<uint64_t> statClippedFrames{0};  // frames that would have clipped without it
    std::atomic<uint64_t> statRecDropped{0};     // input frames lost because the recorder fell behind
    std::atomic<bool> statRecording{false};
    std::atomic<int64_t> statStreamFrames{0};
    std::atomic<float> statPeak[kMaxTracks + 1];  // last slot = master; reader resets with exchange(0)

private:
    struct Playhead {
        AudioSet* set = nullptr;
        int64_t pos = 0;
    };

    void apply(const Cmd& c);
    void jumpTo(AudioSet* set, int64_t pos, bool crossfade);
    void dropSet(AudioSet* s);
    void updateLoopFrames();
    void emitTimeline(int64_t streamFrame, int kind);
    void processChunk(const float* in, int inChannels, float* out, int outChannels, int frames);

    const int rate_;
    const int maxBlock_;

    SpscQueue<Cmd> cmds_{512};
    SpscQueue<AudioSet*> retired_{64};
    SpscQueue<TimelineEvent> timeline_{4096};

    Playhead main_;
    Playhead tail_;          // previous position, fading out during a crossfade
    int64_t xfadeLeft_ = 0;  // frames left in the current crossfade
    int64_t xfadeLen_ = 0;
    int64_t xfadeFrames_;    // configured crossfade length

    // transport
    bool playing_ = false;   // what the user asked for
    bool running_ = false;   // still producing sound (includes the fade-out after pause)
    float transportGain_ = 0.0f;
    float transportStep_;

    // mixer
    float gain_[kMaxTracks];
    bool mute_[kMaxTracks];
    bool solo_[kMaxTracks];
    float cur_[kMaxTracks];  // smoothed effective gain
    float master_ = 0.708f;  // -3 dB of headroom by default
    float masterCur_ = 0.708f;
    float smooth_;           // one-pole coefficient for gain changes
    int clickTrack_ = -1;    // the click is not silenced by soloing a stem

    // safety limiter on the master bus
    float limGain_ = 1.0f;
    float limRelease_;
    static constexpr float kCeiling = 0.891f;  // -1 dBFS

    // loop, stored in song seconds so it survives switching versions
    bool loopOn_ = false;
    double loopStartSec_ = 0.0, loopEndSec_ = 0.0;
    int64_t loopStart_ = 0, loopEnd_ = 0;  // in frames of main_.set

    // recording
    SampleRing* recRing_ = nullptr;
    bool recActive_ = false;
    int recFirstChannel_ = 0;
    int recChannels_ = 0;
    int64_t recLatency_ = 0;
    int64_t recTailLeft_ = -1;  // after stop: input frames still to capture (round-trip latency)
    float monitorGain_ = 0.0f;
    std::vector<float> recScratch_;

    int64_t streamFrame_ = 0;
    float blockPeak_[kMaxTracks + 1];
};

}  // namespace sl
