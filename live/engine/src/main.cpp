// stemlive-engine: the audio process of Stem Studio Live.
//
//   stemlive-engine --list-devices
//   stemlive-engine [device options] --socket PATH [--log FILE]       run for the Go service
//   stemlive-engine --null [--socket PATH]                            same, without audio hardware
//   stemlive-engine --offline SCRIPT --render OUT.wav [...]           render a test script to a file
//   stemlive-engine [device options] --measure-latency [--input-channel N] [--latency-out FILE]
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "control.hpp"
#include "device.hpp"
#include "engine.hpp"
#include "wav.hpp"

using namespace sl;

namespace {

std::atomic<bool> gStop{false};
void onSignal(int) { gStop.store(true); }

std::string envOr(const char* name, const std::string& fallback) {
    const char* v = std::getenv(name);
    return (v && *v) ? v : fallback;
}

std::string defaultSocketPath() {
    const std::string dir = envOr("XDG_RUNTIME_DIR", "/tmp") + "/stemlive";
    ::mkdir(dir.c_str(), 0700);
    return dir + "/engine.sock";
}

std::string defaultLatencyPath() {
    const std::string home = envOr("HOME", "/tmp");
    const std::string dir = envOr("XDG_CONFIG_HOME", home + "/.config") + "/stemlive";
    ::mkdir((envOr("XDG_CONFIG_HOME", home + "/.config")).c_str(), 0755);
    ::mkdir(dir.c_str(), 0755);
    return dir + "/latency.json";
}

void usage() {
    std::puts(
        "stemlive-engine - Stem Studio Live audio engine\n"
        "\n"
        "Device options:\n"
        "  --device NAME          part of the device name (see --list-devices); default: system default\n"
        "  --host-api NAME        ALSA, JACK or PulseAudio (part of the name)\n"
        "  --rate HZ              sample rate (default 48000)\n"
        "  --frames N             frames per buffer (default 256)\n"
        "  --latency SEC          suggested latency (default: device low-latency default)\n"
        "  --input-channels N     open N input channels for recording (default 0)\n"
        "  --output-channels N    default 2\n"
        "\n"
        "Modes:\n"
        "  --list-devices\n"
        "  --socket PATH          control socket (default $XDG_RUNTIME_DIR/stemlive/engine.sock)\n"
        "  --log FILE             append device settings and counters (every minute) to FILE\n"
        "  --null                 no hardware: run in real time against a silent device\n"
        "  --sim-loopback N       with --null/--offline: input = output delayed by N frames\n"
        "  --offline SCRIPT       run a timed command script as fast as possible\n"
        "  --render OUT.wav       with --offline: write the mix here\n"
        "  --input-wav IN.wav     with --offline: use this as the input signal\n"
        "  --measure-latency      measure round-trip latency through a loopback cable\n"
        "  --input-channel N      with --measure-latency: 1-based input that the cable goes into (default 1)\n"
        "  --latency-out FILE     where to save it (default ~/.config/stemlive/latency.json)\n");
}

// Script lines: "<seconds> <command ...>", commands as on the socket. Lines are
// tab- or space-separated; "end" stops the render.
int runOffline(const DeviceOptions& o, const std::string& script, const std::string& renderPath,
               const std::string& inputWav) {
    struct Line {
        double t;
        std::string cmd;
    };
    std::vector<Line> lines;
    {
        std::ifstream in(script);
        if (!in) {
            std::fprintf(stderr, "cannot read %s\n", script.c_str());
            return 1;
        }
        std::string l;
        while (std::getline(in, l)) {
            if (l.empty() || l[0] == '#') continue;
            const size_t sp = l.find_first_of(" \t");
            if (sp == std::string::npos) continue;
            lines.push_back({std::atof(l.substr(0, sp).c_str()), l.substr(l.find_first_not_of(" \t", sp))});
        }
    }

    Engine engine(o.rate, 8192);
    DeviceStats stats;
    stats.driver = "offline";
    stats.deviceName = "offline render";
    stats.rate = o.rate;
    stats.framesPerBuffer = o.framesPerBuffer;
    stats.inputChannels = o.inputChannels;
    stats.outputChannels = 2;
    Controller ctl(engine, stats, /*synchronousLoads=*/true);
    auto print = [](const std::string& s) { std::printf("%s\n", s.c_str()); };
    ctl.setBroadcast([](const std::string& s) {
        if (s.find("\"type\":\"status\"") == std::string::npos) std::printf("%s\n", s.c_str());
    });

    WavData input;
    if (!inputWav.empty()) {
        std::string err;
        if (!readWav(inputWav, input, err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        if (input.rate != o.rate) std::fprintf(stderr, "warning: input WAV is %d Hz, engine runs at %d Hz\n", input.rate, o.rate);
    }

    int block = o.framesPerBuffer > 0 ? o.framesPerBuffer : 256;
    if (o.simLoopbackFrames > 0) block = std::min(block, o.simLoopbackFrames);
    const int inCh = o.inputChannels;
    std::vector<float> in(size_t(block) * std::max(1, inCh), 0.0f), out(size_t(block) * 2);
    std::vector<float> render;
    const size_t cap = size_t(std::max(0, o.simLoopbackFrames) + block + 1);
    std::vector<float> hist(cap * 2, 0.0f);
    size_t w = 0;

    int64_t frame = 0;
    size_t next = 0;
    bool ended = false;
    int64_t endFrame = -1;
    while (true) {
        const double now = double(frame) / o.rate;
        while (next < lines.size() && lines[next].t <= now + 1e-9) {
            const std::string& c = lines[next].cmd;
            if (c == "end" || c.rfind("end", 0) == 0) {
                ended = true;
                endFrame = frame;
            } else {
                ctl.handleLine(c, [&](const std::string& r) {
                    if (r.find("\"type\":\"error\"") != std::string::npos) print(r);
                });
                if (c.rfind("status", 0) == 0) print(ctl.statusJson());
            }
            ++next;
        }
        if (ended && !ctl.recorder().status().active) break;
        if (ended && frame - endFrame > int64_t(o.rate) * 10) break;  // safety
        if (!ended && next >= lines.size()) {
            ended = true;  // no explicit end: stop after the last command
            endFrame = frame;
        }

        if (inCh > 0) {
            for (int t = 0; t < block; ++t) {
                const int64_t f = frame + t;
                for (int c = 0; c < inCh; ++c) {
                    float v = 0.0f;
                    if (!input.samples.empty()) {
                        if (f < input.frames) v = input.samples[size_t(f) * input.channels + (c % input.channels)];
                    } else if (o.simLoopbackFrames >= 0) {
                        const size_t r = (w + cap - size_t(o.simLoopbackFrames) + size_t(t)) % cap;
                        v = hist[r * 2 + (c % 2)];
                    }
                    in[size_t(t) * inCh + c] = v;
                }
            }
        }
        engine.process(inCh > 0 ? in.data() : nullptr, inCh, out.data(), 2, block);
        for (int t = 0; t < block; ++t) {
            hist[w * 2] = out[size_t(t) * 2];
            hist[w * 2 + 1] = out[size_t(t) * 2 + 1];
            w = (w + 1) % cap;
        }
        if (!ended) render.insert(render.end(), out.begin(), out.end());
        frame += block;
        ctl.tick();
        // The recorder's disk thread runs in real time; don't outrun it.
        while (ctl.recorder().pending() > size_t(o.rate) * 4) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ctl.tick();
    print(ctl.statusJson());
    if (!renderPath.empty()) {
        std::string err;
        if (!writeWav(renderPath, o.rate, 2, render, err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    DeviceOptions o;
    std::string socketPath, logPath, offlineScript, renderPath, inputWav, latencyOut;
    bool list = false, null = false, measure = false;
    int measureInput = 1;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%s needs a value\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--help" || a == "-h") {
            usage();
            return 0;
        } else if (a == "--list-devices") list = true;
        else if (a == "--device") o.device = next();
        else if (a == "--host-api") o.hostApi = next();
        else if (a == "--rate") o.rate = std::atoi(next().c_str());
        else if (a == "--frames") o.framesPerBuffer = std::atoi(next().c_str());
        else if (a == "--latency") o.suggestedLatency = std::atof(next().c_str());
        else if (a == "--input-channels") o.inputChannels = std::atoi(next().c_str());
        else if (a == "--output-channels") o.outputChannels = std::atoi(next().c_str());
        else if (a == "--socket") socketPath = next();
        else if (a == "--log") logPath = next();
        else if (a == "--null") null = true;
        else if (a == "--sim-loopback") o.simLoopbackFrames = std::atoi(next().c_str());
        else if (a == "--offline") offlineScript = next();
        else if (a == "--render") renderPath = next();
        else if (a == "--input-wav") inputWav = next();
        else if (a == "--measure-latency") measure = true;
        else if (a == "--input-channel") measureInput = std::atoi(next().c_str());
        else if (a == "--latency-out") latencyOut = next();
        else {
            std::fprintf(stderr, "unknown option %s (see --help)\n", a.c_str());
            return 2;
        }
    }
    if (o.rate < 8000 || o.rate > 192000 || o.framesPerBuffer < 0 || o.outputChannels < 2) {
        std::fprintf(stderr, "bad --rate, --frames or --output-channels\n");
        return 2;
    }

    if (list) return listDevices();
    if (measure) return measureLatency(o, measureInput - 1, latencyOut.empty() ? defaultLatencyPath() : latencyOut, null);
    if (!offlineScript.empty()) return runOffline(o, offlineScript, renderPath, inputWav);

    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);
    signal(SIGPIPE, SIG_IGN);

    Engine engine(o.rate, 8192);
    DeviceStats stats;
    std::string err;
    std::unique_ptr<Driver> driver(null ? makeNullDriver(o, engine, stats)
                                        : makePortAudioDriver(o, engine, stats, err));
    if (!driver) {
        std::fprintf(stderr, "audio device: %s\n", err.c_str());
        return 1;
    }
    Controller ctl(engine, stats, false);
    if (!logPath.empty()) ctl.setLogPath(logPath);
    if (!driver->start(err)) {
        std::fprintf(stderr, "audio device: %s\n", err.c_str());
        return 1;
    }
    std::fprintf(stderr, "stemlive-engine: %s \"%s\" (%s) %d Hz, %d frames/buffer, in %d ch, out %d ch, "
                         "reported latency in %.1f ms / out %.1f ms\n",
                 stats.driver.c_str(), stats.deviceName.c_str(), stats.hostApi.c_str(), stats.rate,
                 stats.framesPerBuffer, stats.inputChannels, stats.outputChannels, stats.inputLatency * 1000,
                 stats.outputLatency * 1000);
    ctl.logStatus("start");

    std::atomic<bool> pollRun{true};
    std::thread poller([&] {
        while (pollRun.load()) {
            driver->pollStats();
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    });

    const std::string path = socketPath.empty() ? defaultSocketPath() : socketPath;
    std::fprintf(stderr, "stemlive-engine: listening on %s\n", path.c_str());
    const int rc = ctl.serve(path, gStop);

    ctl.shutdown();  // close a take that is still recording
    ctl.logStatus("stop");
    pollRun.store(false);
    poller.join();
    driver->stop();
    ctl.tick();
    return rc;
}
