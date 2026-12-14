// Records the input of the audio interface to a WAV take.
//
// The audio callback copies input samples into a lock-free ring; this
// class's writer thread drains the ring to disk. The WAV header is rewritten
// every second, so the take is a valid file even if the engine is killed.
//
// Latency compensation: what the musician plays against output frame n
// reaches the input L frames later, where L is the *measured* round-trip
// latency (see --measure-latency). The writer drops the first L input frames
// and the callback keeps capturing L frames after stop, so take frame k lines
// up with song output frame k.
//
// Next to take.wav the writer keeps take.json: the latency used and a map
// from take frames to song positions (loops and seeks included).
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine.hpp"
#include "spsc.hpp"
#include "wav.hpp"

namespace sl {

struct RecorderStatus {
    bool active = false;    // capturing or still finishing
    bool finished = false;  // last take closed cleanly
    std::string path;
    int64_t frames = 0;     // written to the WAV
    uint64_t gapFrames = 0; // silence inserted because the writer fell behind
    std::string error;
};

class Recorder {
public:
    Recorder(Engine& engine, int rate) : engine_(engine), rate_(rate) {}
    ~Recorder();

    // latencySource describes where latencyFrames came from (e.g. the
    // measurement file) and is written into take.json.
    bool start(const std::string& path, int firstChannel, int channels, int64_t latencyFrames,
               const std::string& latencySource, const std::string& songName, std::string& err);
    void stop();  // asks the callback to stop; the writer finishes on its own
    bool waitFinished(int timeoutMs);
    RecorderStatus status();
    // Samples waiting in the ring (used by offline rendering to stay in step).
    size_t pending() const { return ring_ ? ring_->readable() : 0; }

private:
    void run();
    void writeFrames(const float* data, int64_t frames);
    void writeSidecar(bool final);

    Engine& engine_;
    const int rate_;

    std::unique_ptr<SampleRing> ring_;
    std::thread thread_;
    std::atomic<bool> running_{false};

    std::mutex mu_;
    RecorderStatus st_;

    // writer-thread state
    WavWriter wav_;
    int channels_ = 1;
    int64_t latency_ = 0;
    std::string latencySource_;
    std::string songName_;
    std::string jsonPath_;
    int64_t skipLeft_ = 0;
    int64_t startStream_ = -1;
    int64_t outputEndTake_ = -1;
    struct Segment {
        int64_t takeFrame;
        int64_t setFrame;
        double timeScale;
        int playing;
    };
    std::vector<Segment> segments_;
    uint64_t gapFrames_ = 0;
};

}  // namespace sl
