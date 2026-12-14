// The control side of the engine: parses commands (from the Go service over
// a Unix socket, or from a test script), mirrors mixer state for status
// reports, loads songs on a background thread and frees retired audio.
//
// Protocol: one command per line, fields separated by tabs (or spaces when a
// line has no tab). The engine answers with one JSON object per line:
// {"type":"ack"...}, {"type":"error"...}, {"type":"event"...} and, every
// 100 ms, {"type":"status"...} to every connected client.
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio_set.hpp"
#include "device.hpp"
#include "engine.hpp"
#include "recorder.hpp"

namespace sl {

class Controller {
public:
    Controller(Engine& engine, DeviceStats& stats, bool synchronousLoads);
    ~Controller();

    // Handles one command line. Replies (ack/error) go to `reply`; events and
    // status go to the broadcast sink.
    void handleLine(const std::string& line, const std::function<void(const std::string&)>& reply);

    // Housekeeping: frees retired sets, finishes loads, reports recorder
    // changes. Call every few milliseconds from the control thread.
    void tick();

    std::string statusJson();

    void setBroadcast(std::function<void(const std::string&)> fn) { broadcast_ = std::move(fn); }
    bool quitRequested() const { return quit_.load(); }
    void shutdown();  // stops a take cleanly if one is running

    // Runs a Unix-socket server until quit is requested or `stop` is set.
    int serve(const std::string& socketPath, std::atomic<bool>& stop);

    Recorder& recorder() { return recorder_; }
    // When set, a status line is appended to this file every minute.
    void setLogPath(const std::string& p) { logPath_ = p; }
    void logStatus(const char* label);

private:
    struct Pending {
        std::string song;
        std::string version;
        double timeScale = 1.0;
        std::vector<TrackSource> sources;
    };
    struct Loaded {
        AudioSet* set = nullptr;
        std::string song;
        std::string error;
        std::vector<std::string> warnings;
        bool done = false;
    };

    int trackIndex(const std::string& s) const;
    void startLoad(Pending p);
    void finishLoad(Loaded& l);
    void emit(const std::string& json);

    Engine& engine_;
    DeviceStats& stats_;
    const bool syncLoads_;
    Recorder recorder_;
    std::function<void(const std::string&)> broadcast_;
    std::atomic<bool> quit_{false};

    // mirrored state (what we told the engine)
    std::string song_;
    std::string version_ = "none";
    std::vector<std::string> names_;
    float gain_[kMaxTracks];
    bool mute_[kMaxTracks];
    bool solo_[kMaxTracks];
    float master_ = 0.708f;
    bool loopOn_ = false;
    double loopStart_ = 0.0, loopEnd_ = 0.0;
    double xfadeMs_ = 10.0;
    double monitor_ = 0.0;
    bool lastRecActive_ = false;
    std::string logPath_;

    std::mutex loadMu_;
    std::thread loader_;
    Loaded loaded_;
    bool loading_ = false;
    std::string loadingVersion_;
};

}  // namespace sl
