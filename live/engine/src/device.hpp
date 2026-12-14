// Audio drivers: PortAudio (real hardware), a real-time paced null device
// (no hardware, for trying the stack on any machine) and offline rendering
// (as fast as possible, for tests).
#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "engine.hpp"

namespace sl {

struct DeviceOptions {
    std::string device;         // substring of the device name; empty = default
    std::string hostApi;        // substring of the host API name (ALSA, JACK, PulseAudio); empty = any
    int rate = 48000;
    int framesPerBuffer = 256;
    double suggestedLatency = 0.0;  // seconds; 0 = device's low-latency default
    int inputChannels = 0;      // 0 = playback only
    int outputChannels = 2;
    int simLoopbackFrames = -1; // null/offline only: feed output back to input after N frames
};

struct DeviceStats {
    std::atomic<uint64_t> callbacks{0};
    std::atomic<uint64_t> outputUnderflows{0};
    std::atomic<uint64_t> inputOverflows{0};
    std::atomic<uint64_t> outputOverflows{0};
    std::atomic<uint64_t> inputUnderflows{0};
    std::atomic<uint64_t> lateCallbacks{0};  // took more than 80% of the buffer period
    std::atomic<uint64_t> maxCallbackNs{0};
    std::atomic<double> cpuLoad{0.0};
    // Filled in before the stream starts; read-only afterwards.
    std::string driver;  // "portaudio", "null" or "offline"
    std::string deviceName;
    std::string hostApi;
    int rate = 0;
    int framesPerBuffer = 0;
    int inputChannels = 0;
    int outputChannels = 0;
    double inputLatency = 0.0;   // as reported by PortAudio (not a measurement)
    double outputLatency = 0.0;
};

class Driver {
public:
    virtual ~Driver() = default;
    virtual bool start(std::string& err) = 0;
    virtual void stop() = 0;
    virtual void pollStats() {}
};

// Lists PortAudio devices to stdout.
int listDevices();

Driver* makePortAudioDriver(const DeviceOptions& opts, Engine& engine, DeviceStats& stats, std::string& err);
Driver* makeNullDriver(const DeviceOptions& opts, Engine& engine, DeviceStats& stats);

// Plays short pulses out of output channel 1 and listens on input channel
// `inputChannel` (0-based), which must be cabled to that output. Writes the
// measured round trip to `outPath` as JSON. Returns a process exit code.
// With `simulate` it runs against the null driver's simulated loopback.
int measureLatency(const DeviceOptions& opts, int inputChannel, const std::string& outPath, bool simulate = false);

// Shared by the real-time drivers: counts callbacks and how long they took.
class CallbackTimer {
public:
    CallbackTimer(DeviceStats& s, int rate, int frames);
    void begin();
    void end();

private:
    DeviceStats& s_;
    uint64_t budgetNs_;
    uint64_t t0_ = 0;
};

uint64_t monotonicNs();

}  // namespace sl
