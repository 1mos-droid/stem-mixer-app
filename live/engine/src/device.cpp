#include "device.hpp"

#include <portaudio.h>
#if __has_include(<pa_linux_alsa.h>)
#include <pa_linux_alsa.h>
#define SL_HAVE_PA_ALSA 1
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <memory>
#include <thread>

#include "json_out.hpp"

namespace sl {

uint64_t monotonicNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}

CallbackTimer::CallbackTimer(DeviceStats& s, int rate, int frames)
    : s_(s), budgetNs_(uint64_t(0.8 * 1e9 * double(frames > 0 ? frames : 256) / double(rate))) {}

void CallbackTimer::begin() { t0_ = monotonicNs(); }

void CallbackTimer::end() {
    const uint64_t dt = monotonicNs() - t0_;
    s_.callbacks.fetch_add(1, std::memory_order_relaxed);
    if (dt > budgetNs_) s_.lateCallbacks.fetch_add(1, std::memory_order_relaxed);
    if (dt > s_.maxCallbackNs.load(std::memory_order_relaxed)) s_.maxCallbackNs.store(dt, std::memory_order_relaxed);
}

namespace {

std::string lower(std::string s) {
    for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
bool contains(const std::string& hay, const std::string& needle) {
    return needle.empty() || lower(hay).find(lower(needle)) != std::string::npos;
}

struct PaSession {
    bool ok = false;
    PaSession() { ok = Pa_Initialize() == paNoError; }
    ~PaSession() {
        if (ok) Pa_Terminate();
    }
};

// Picks the device both directions use. One device for input and output
// means one clock for playback and recording.
PaDeviceIndex findDevice(const DeviceOptions& o, std::string& err) {
    const int n = Pa_GetDeviceCount();
    if (o.device.empty()) {
        PaDeviceIndex idx = Pa_GetDefaultOutputDevice();
        if (!o.hostApi.empty()) {
            for (PaHostApiIndex h = 0; h < Pa_GetHostApiCount(); ++h) {
                const PaHostApiInfo* hi = Pa_GetHostApiInfo(h);
                if (hi && contains(hi->name, o.hostApi)) {
                    idx = hi->defaultOutputDevice;
                    break;
                }
            }
        }
        if (idx == paNoDevice) err = "no default output device";
        return idx;
    }
    for (PaDeviceIndex i = 0; i < n; ++i) {
        const PaDeviceInfo* d = Pa_GetDeviceInfo(i);
        if (!d) continue;
        const PaHostApiInfo* h = Pa_GetHostApiInfo(d->hostApi);
        if (!contains(d->name, o.device)) continue;
        if (h && !contains(h->name, o.hostApi)) continue;
        if (d->maxOutputChannels < o.outputChannels) continue;
        if (d->maxInputChannels < o.inputChannels) continue;
        return i;
    }
    err = "no device matches \"" + o.device + "\"" + (o.hostApi.empty() ? "" : " on " + o.hostApi) + " with " +
          std::to_string(o.outputChannels) + " outputs and " + std::to_string(o.inputChannels) +
          " inputs (try --list-devices)";
    return paNoDevice;
}

bool openStream(const DeviceOptions& o, PaDeviceIndex dev, PaStreamCallback* cb, void* user, PaStream** stream,
                std::string& err) {
    const PaDeviceInfo* info = Pa_GetDeviceInfo(dev);
    if (info->maxInputChannels < o.inputChannels) {
        err = std::string(info->name) + " has only " + std::to_string(info->maxInputChannels) + " input channel(s)";
        return false;
    }
    PaStreamParameters out{};
    out.device = dev;
    out.channelCount = o.outputChannels;
    out.sampleFormat = paFloat32;
    out.suggestedLatency = o.suggestedLatency > 0 ? o.suggestedLatency : info->defaultLowOutputLatency;
    PaStreamParameters in{};
    in.device = dev;
    in.channelCount = o.inputChannels;
    in.sampleFormat = paFloat32;
    in.suggestedLatency = o.suggestedLatency > 0 ? o.suggestedLatency : info->defaultLowInputLatency;
    PaStreamParameters* inP = o.inputChannels > 0 ? &in : nullptr;

    PaError e = Pa_IsFormatSupported(inP, &out, o.rate);
    if (e != paFormatIsSupported) {
        err = std::string(info->name) + " does not support " + std::to_string(o.rate) + " Hz with these channels: " +
              Pa_GetErrorText(e);
        return false;
    }
    e = Pa_OpenStream(stream, inP, &out, o.rate, unsigned(o.framesPerBuffer), paClipOff, cb, user);
    if (e != paNoError) {
        err = std::string("Pa_OpenStream: ") + Pa_GetErrorText(e);
        return false;
    }
    return true;
}

void fillStats(DeviceStats& s, const DeviceOptions& o, PaDeviceIndex dev, PaStream* stream) {
    const PaDeviceInfo* info = Pa_GetDeviceInfo(dev);
    const PaHostApiInfo* h = Pa_GetHostApiInfo(info->hostApi);
    const PaStreamInfo* si = Pa_GetStreamInfo(stream);
    s.driver = "portaudio";
    s.deviceName = info->name;
    s.hostApi = h ? h->name : "";
    s.rate = si ? int(si->sampleRate) : o.rate;
    s.framesPerBuffer = o.framesPerBuffer;
    s.inputChannels = o.inputChannels;
    s.outputChannels = o.outputChannels;
    s.inputLatency = si ? si->inputLatency : 0.0;
    s.outputLatency = si ? si->outputLatency : 0.0;
}

class PaDriver : public Driver {
public:
    PaDriver(const DeviceOptions& o, Engine& e, DeviceStats& s)
        : o_(o), e_(e), s_(s), timer_(s, o.rate, o.framesPerBuffer) {}
    ~PaDriver() override { stop(); }

    bool open(std::string& err) {
        if (!pa_.ok) {
            err = "PortAudio failed to initialise";
            return false;
        }
        const PaDeviceIndex dev = findDevice(o_, err);
        if (dev == paNoDevice) return false;
        if (!openStream(o_, dev, &PaDriver::callback, this, &stream_, err)) return false;
        fillStats(s_, o_, dev, stream_);
#ifdef SL_HAVE_PA_ALSA
        // With the raw ALSA host API PortAudio only runs its thread with
        // SCHED_FIFO when asked. (JACK and PipeWire schedule their own threads.)
        if (lower(s_.hostApi).find("alsa") != std::string::npos) PaAlsa_EnableRealtimeScheduling(stream_, 1);
#endif
        return true;
    }
    bool start(std::string& err) override {
        const PaError e = Pa_StartStream(stream_);
        if (e != paNoError) {
            err = std::string("Pa_StartStream: ") + Pa_GetErrorText(e);
            return false;
        }
        return true;
    }
    void stop() override {
        if (!stream_) return;
        Pa_StopStream(stream_);
        Pa_CloseStream(stream_);
        stream_ = nullptr;
    }
    void pollStats() override {
        if (stream_) s_.cpuLoad.store(Pa_GetStreamCpuLoad(stream_));
    }

private:
    static int callback(const void* in, void* out, unsigned long frames, const PaStreamCallbackTimeInfo*,
                        PaStreamCallbackFlags flags, void* user) {
        auto* d = static_cast<PaDriver*>(user);
        d->timer_.begin();
        if (flags & paOutputUnderflow) d->s_.outputUnderflows.fetch_add(1, std::memory_order_relaxed);
        if (flags & paInputOverflow) d->s_.inputOverflows.fetch_add(1, std::memory_order_relaxed);
        if (flags & paOutputOverflow) d->s_.outputOverflows.fetch_add(1, std::memory_order_relaxed);
        if (flags & paInputUnderflow) d->s_.inputUnderflows.fetch_add(1, std::memory_order_relaxed);
        d->e_.process(static_cast<const float*>(in), d->o_.inputChannels, static_cast<float*>(out),
                      d->o_.outputChannels, int(frames));
        d->timer_.end();
        return paContinue;
    }

    PaSession pa_;
    DeviceOptions o_;
    Engine& e_;
    DeviceStats& s_;
    CallbackTimer timer_;
    PaStream* stream_ = nullptr;
};

// Real-time paced driver without hardware. Useful to run the whole stack
// (engine, service, phone) on a machine with no audio device.
class NullDriver : public Driver {
public:
    NullDriver(const DeviceOptions& o, Engine& e, DeviceStats& s)
        : o_(o), e_(e), s_(s), timer_(s, o.rate, o.framesPerBuffer) {
        s_.driver = "null";
        s_.deviceName = "none (null driver)";
        s_.rate = o.rate;
        s_.framesPerBuffer = o.framesPerBuffer;
        s_.inputChannels = o.inputChannels;
        s_.outputChannels = o.outputChannels;
    }
    ~NullDriver() override { stop(); }

    bool start(std::string&) override {
        run_.store(true);
        th_ = std::thread([this] { loop(); });
        return true;
    }
    void stop() override {
        run_.store(false);
        if (th_.joinable()) th_.join();
    }

private:
    void loop() {
        int block = o_.framesPerBuffer > 0 ? o_.framesPerBuffer : 256;
        if (o_.simLoopbackFrames > 0) block = std::min(block, o_.simLoopbackFrames);
        const int inCh = o_.inputChannels, outCh = o_.outputChannels;
        std::vector<float> in(size_t(block) * std::max(1, inCh), 0.0f), out(size_t(block) * outCh);
        const size_t cap = size_t(std::max(0, o_.simLoopbackFrames) + block + 1);
        std::vector<float> hist(cap * outCh, 0.0f);
        size_t w = 0;
        const auto period = std::chrono::nanoseconds(int64_t(1e9 * block / o_.rate));
        auto next = std::chrono::steady_clock::now();
        while (run_.load()) {
            if (o_.simLoopbackFrames >= 0 && inCh > 0) {
                for (int t = 0; t < block; ++t) {
                    const size_t r = (w + cap - size_t(o_.simLoopbackFrames) + size_t(t)) % cap;
                    for (int c = 0; c < inCh; ++c) in[size_t(t) * inCh + c] = hist[r * outCh + (c % outCh)];
                }
            }
            timer_.begin();
            e_.process(inCh > 0 ? in.data() : nullptr, inCh, out.data(), outCh, block);
            timer_.end();
            for (int t = 0; t < block; ++t) {
                for (int c = 0; c < outCh; ++c) hist[w * outCh + c] = out[size_t(t) * outCh + c];
                w = (w + 1) % cap;
            }
            next += period;
            std::this_thread::sleep_until(next);
        }
    }

    DeviceOptions o_;
    Engine& e_;
    DeviceStats& s_;
    CallbackTimer timer_;
    std::atomic<bool> run_{false};
    std::thread th_;
};

}  // namespace

int listDevices() {
    PaSession pa;
    if (!pa.ok) {
        std::fprintf(stderr, "PortAudio failed to initialise\n");
        return 1;
    }
    std::printf("PortAudio %s\n", Pa_GetVersionText());
    const PaDeviceIndex defOut = Pa_GetDefaultOutputDevice();
    for (PaDeviceIndex i = 0; i < Pa_GetDeviceCount(); ++i) {
        const PaDeviceInfo* d = Pa_GetDeviceInfo(i);
        const PaHostApiInfo* h = Pa_GetHostApiInfo(d->hostApi);
        std::printf("%c [%2d] %-40s  %-10s in:%2d out:%2d  default %.0f Hz  low latency in %.1f ms / out %.1f ms\n",
                    i == defOut ? '*' : ' ', i, d->name, h ? h->name : "?", d->maxInputChannels,
                    d->maxOutputChannels, d->defaultSampleRate, d->defaultLowInputLatency * 1000.0,
                    d->defaultLowOutputLatency * 1000.0);
    }
    return 0;
}

Driver* makePortAudioDriver(const DeviceOptions& opts, Engine& engine, DeviceStats& stats, std::string& err) {
    auto d = std::make_unique<PaDriver>(opts, engine, stats);
    if (!d->open(err)) return nullptr;
    return d.release();
}

Driver* makeNullDriver(const DeviceOptions& opts, Engine& engine, DeviceStats& stats) {
    return new NullDriver(opts, engine, stats);
}

// ------------------------------------------------------------------ latency

namespace {

struct LatencyRun {
    std::vector<float> signal;  // mono, played on outputs 1 and 2
    std::vector<float> capture; // the chosen input channel
    int inChannels = 0;
    int outChannels = 2;
    int inputChannel = 0;
    std::atomic<int64_t> pos{0};
    std::atomic<uint64_t> xruns{0};

    static int cb(const void* in, void* out, unsigned long frames, const PaStreamCallbackTimeInfo*,
                  PaStreamCallbackFlags flags, void* user) {
        auto* r = static_cast<LatencyRun*>(user);
        if (flags & (paOutputUnderflow | paInputOverflow)) r->xruns.fetch_add(1);
        const auto* i = static_cast<const float*>(in);
        auto* o = static_cast<float*>(out);
        int64_t p = r->pos.load(std::memory_order_relaxed);
        for (unsigned long t = 0; t < frames; ++t, ++p) {
            const bool inside = p < int64_t(r->signal.size());
            const float s = inside ? r->signal[size_t(p)] : 0.0f;
            for (int c = 0; c < r->outChannels; ++c) o[t * r->outChannels + c] = c < 2 ? s : 0.0f;
            if (inside && i) r->capture[size_t(p)] = i[t * r->inChannels + r->inputChannel];
        }
        r->pos.store(p, std::memory_order_relaxed);
        return p >= int64_t(r->signal.size()) ? paComplete : paContinue;
    }
};

std::string isoNow() {
    char b[32];
    std::time_t t = std::time(nullptr);
    std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&t));
    return b;
}

}  // namespace

int measureLatency(const DeviceOptions& opts, int inputChannel, const std::string& outPath, bool simulate) {
    DeviceOptions o = opts;
    o.inputChannels = std::max(o.inputChannels, inputChannel + 1);
    std::string err;

    // 12 pulses, 0.5 s apart, after 1 s of silence. Each pulse is a 1 ms,
    // Hann-windowed 3 kHz burst: short enough to locate, band-limited so the
    // interface's filters do not smear it beyond recognition.
    const int rate = o.rate;
    const int pulseLen = std::max(16, rate / 1000);
    std::vector<float> pulse(static_cast<size_t>(pulseLen));
    for (int i = 0; i < pulseLen; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2 * M_PI * i / (pulseLen - 1));
        pulse[size_t(i)] = float(0.5 * w * std::sin(2 * M_PI * 3000.0 * i / rate));
    }
    const int pulses = 12;
    const int64_t gap = rate / 2;
    const int64_t lead = rate;
    LatencyRun run;
    run.signal.assign(size_t(lead + gap * pulses + rate), 0.0f);
    run.capture.assign(run.signal.size(), 0.0f);
    std::vector<int64_t> emitted;
    for (int k = 0; k < pulses; ++k) {
        const int64_t at = lead + gap * k;
        emitted.push_back(at);
        for (int i = 0; i < pulseLen; ++i) run.signal[size_t(at + i)] = pulse[size_t(i)];
    }
    run.inChannels = o.inputChannels;
    run.outChannels = o.outputChannels;
    run.inputChannel = inputChannel;

    DeviceStats st;
    if (simulate) {
        // The null driver with --sim-loopback: input is output delayed by
        // that many frames. Lets the measuring and the scripts that use it
        // be tested without hardware.
        st.deviceName = "none (null driver)";
        st.hostApi = "";
        st.rate = rate;
        st.framesPerBuffer = o.framesPerBuffer;
        const int fpb = o.framesPerBuffer > 0 ? o.framesPerBuffer : 256;
        const int64_t delay = std::max(0, o.simLoopbackFrames);
        std::printf("Simulated round trip of %lld frames (null driver), %d Hz, %d frames per buffer.\n",
                    (long long)delay, rate, fpb);
        std::vector<float> played, in(size_t(fpb) * size_t(o.inputChannels)), out(size_t(fpb) * size_t(o.outputChannels));
        int ret = paContinue;
        while (ret == paContinue) {
            const int64_t base = int64_t(played.size());
            for (int t = 0; t < fpb; ++t) {
                const int64_t src = base + t - delay;
                const float v = src >= 0 && src < base ? played[size_t(src)] : 0.0f;
                for (int c = 0; c < o.inputChannels; ++c) in[size_t(t * o.inputChannels + c)] = c == inputChannel ? v : 0.0f;
            }
            // Samples of this block that the delay already makes due.
            ret = LatencyRun::cb(in.data(), out.data(), unsigned(fpb), nullptr, 0, &run);
            for (int t = 0; t < fpb; ++t) played.push_back(out[size_t(t * o.outputChannels)]);
            if (delay < fpb) {
                // Short delays reach into the current block: fill them in.
                int64_t p = base;
                for (int t = 0; t < fpb; ++t, ++p) {
                    const int64_t src = p - delay;
                    if (src >= base && p < int64_t(run.capture.size())) run.capture[size_t(p)] = played[size_t(src)];
                }
            }
        }
    } else {
        PaSession pa;
        if (!pa.ok) {
            std::fprintf(stderr, "PortAudio failed to initialise\n");
            return 1;
        }
        const PaDeviceIndex dev = findDevice(o, err);
        if (dev == paNoDevice) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        PaStream* stream = nullptr;
        if (!openStream(o, dev, &LatencyRun::cb, &run, &stream, err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        fillStats(st, o, dev, stream);
        std::printf("Measuring round trip on \"%s\" (%s), %d Hz, %d frames per buffer.\n", st.deviceName.c_str(),
                    st.hostApi.c_str(), st.rate, o.framesPerBuffer);
        std::printf("Output 1 must be cabled to input %d. Turn direct monitoring off.\n", inputChannel + 1);
        Pa_StartStream(stream);
        while (Pa_IsStreamActive(stream) == 1) Pa_Sleep(50);
        Pa_StopStream(stream);
        Pa_CloseStream(stream);
    }

    // Matched filter around each pulse; the peak of |correlation| is where the
    // pulse came back. abs() because some interfaces invert polarity.
    std::vector<int64_t> lags;
    const int64_t window = int64_t(rate * 0.45);
    for (int64_t at : emitted) {
        double best = 0, sum = 0;
        int64_t bestAt = -1, count = 0;
        for (int64_t p = at; p < at + window && p + pulseLen < int64_t(run.capture.size()); ++p) {
            double c = 0;
            for (int i = 0; i < pulseLen; ++i) c += double(run.capture[size_t(p + i)]) * pulse[size_t(i)];
            c = std::fabs(c);
            sum += c;
            ++count;
            if (c > best) {
                best = c;
                bestAt = p;
            }
        }
        const double mean = count ? sum / double(count) : 0;
        if (bestAt >= 0 && best > 20 * mean && best > 1e-4) lags.push_back(bestAt - at);
    }
    if (lags.size() < size_t(pulses) * 2 / 3) {
        std::fprintf(stderr,
                     "Only %zu of %d pulses came back clearly. Check the loopback cable, the input gain and that "
                     "the right input channel is selected.\n",
                     lags.size(), pulses);
        return 2;
    }
    std::vector<int64_t> sorted = lags;
    std::sort(sorted.begin(), sorted.end());
    const int64_t median = sorted[sorted.size() / 2];
    const int64_t spread = sorted.back() - sorted.front();

    JsonOut j;
    j.beginObject();
    j.key("round_trip_frames").num(median);
    j.key("round_trip_ms").num(1000.0 * double(median) / rate);
    j.key("spread_frames").num(spread);
    j.key("pulses_detected").num(int64_t(lags.size()));
    j.key("pulses_sent").num(pulses);
    j.key("xruns_during_measurement").num(int64_t(run.xruns.load()));
    j.key("rate").num(rate);
    j.key("frames_per_buffer").num(o.framesPerBuffer);
    j.key("suggested_latency").num(o.suggestedLatency);
    j.key("device").str(st.deviceName);
    j.key("host_api").str(st.hostApi);
    j.key("input_channel").num(inputChannel);
    j.key("reported_input_latency_ms").num(st.inputLatency * 1000.0);
    j.key("reported_output_latency_ms").num(st.outputLatency * 1000.0);
    j.key("measured_at").str(isoNow());
    j.endObject();

    std::printf("Round trip: %lld frames = %.2f ms (spread %lld frames over %zu pulses)\n", (long long)median,
                1000.0 * double(median) / rate, (long long)spread, lags.size());
    std::printf("PortAudio reports in %.2f ms + out %.2f ms = %.2f ms; the measured value is what recording uses.\n",
                st.inputLatency * 1000, st.outputLatency * 1000, (st.inputLatency + st.outputLatency) * 1000);
    if (spread > 2)
        std::printf("Warning: the round trip moved by %lld frames between pulses. Re-run, and check for xruns.\n",
                    (long long)spread);

    std::FILE* f = std::fopen(outPath.c_str(), "wb");
    if (!f) {
        std::fprintf(stderr, "cannot write %s\n", outPath.c_str());
        return 1;
    }
    std::fprintf(f, "%s\n", j.str().c_str());
    std::fclose(f);
    std::printf("Saved %s\n", outPath.c_str());
    return 0;
}

}  // namespace sl
