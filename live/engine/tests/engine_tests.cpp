// Unit tests for the engine core. No audio hardware needed: they drive
// Engine::process() directly, the way the audio callback does.
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "audio_set.hpp"
#include "engine.hpp"
#include "recorder.hpp"
#include "wav.hpp"

using namespace sl;

static int gFailures = 0;
#define CHECK(cond)                                                                 \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++gFailures;                                                            \
        }                                                                           \
    } while (0)
#define CHECK_NEAR(a, b, tol) CHECK(std::fabs(double(a) - double(b)) <= (tol))

constexpr int kRate = 48000;

static AudioSet* makeSet(const std::vector<std::string>& names, int64_t frames,
                         const std::function<float(int, int64_t)>& fn, double scale = 1.0) {
    auto* s = new AudioSet;
    s->rate = kRate;
    s->frames = frames;
    s->timeScale = scale;
    s->names = names;
    for (size_t t = 0; t < names.size(); ++t) {
        std::vector<float> d(size_t(frames) * 2);
        for (int64_t i = 0; i < frames; ++i) d[size_t(i) * 2] = d[size_t(i) * 2 + 1] = fn(int(t), i);
        s->data.push_back(std::move(d));
    }
    return s;
}

static Cmd cmd(Cmd::Op op, int track = -1, double a = 0, double b = 0, int flag = 0, void* ptr = nullptr) {
    Cmd c;
    c.op = op;
    c.track = track;
    c.a = a;
    c.b = b;
    c.flag = flag;
    c.ptr = ptr;
    return c;
}

// Renders `frames` frames, returns the left channel.
static std::vector<float> run(Engine& e, int64_t frames, int block = 256) {
    std::vector<float> out(size_t(block) * 2), left;
    for (int64_t done = 0; done < frames; done += block) {
        e.process(nullptr, 0, out.data(), 2, block);
        for (int i = 0; i < block; ++i) left.push_back(out[size_t(i) * 2]);
    }
    return left;
}

static void freeRetired(Engine& e) {
    AudioSet* s;
    while (e.popRetired(s)) delete s;
}

static double maxStep(const std::vector<float>& x, size_t from, size_t to) {
    double m = 0;
    for (size_t i = std::max<size_t>(from, 1); i < to && i < x.size(); ++i) m = std::max(m, double(std::fabs(x[i] - x[i - 1])));
    return m;
}

static void testWav() {
    std::puts("wav round trip");
    const std::string p = "/tmp/stemlive_test.wav";
    std::vector<float> d = {0.0f, 0.5f, -0.25f, 1.0f, -1.0f, 0.125f};
    std::string err;
    CHECK(writeWav(p, kRate, 2, d, err));
    WavData w;
    CHECK(readWav(p, w, err));
    CHECK(w.rate == kRate && w.channels == 2 && w.frames == 3);
    for (size_t i = 0; i < d.size(); ++i) CHECK(w.samples[i] == d[i]);

    // Hand-made 16-bit and 24-bit PCM files.
    auto pcm = [&](int bits, const std::vector<int32_t>& vals) {
        std::vector<uint8_t> b;
        auto u32 = [&](uint32_t v) { for (int k = 0; k < 4; ++k) b.push_back(uint8_t(v >> (8 * k))); };
        auto u16 = [&](uint16_t v) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); };
        const uint32_t bytes = uint32_t(vals.size() * size_t(bits / 8));
        b.insert(b.end(), {'R', 'I', 'F', 'F'});
        u32(36 + bytes);
        b.insert(b.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
        u32(16); u16(1); u16(1); u32(kRate); u32(kRate * bits / 8); u16(uint16_t(bits / 8)); u16(uint16_t(bits));
        b.insert(b.end(), {'d', 'a', 't', 'a'});
        u32(bytes);
        for (int32_t v : vals)
            for (int k = 0; k < bits / 8; ++k) b.push_back(uint8_t(uint32_t(v) >> (8 * k)));
        FILE* f = std::fopen(p.c_str(), "wb");
        std::fwrite(b.data(), 1, b.size(), f);
        std::fclose(f);
    };
    pcm(16, {16384, -32768});
    CHECK(readWav(p, w, err));
    CHECK_NEAR(w.samples[0], 0.5, 1e-6);
    CHECK_NEAR(w.samples[1], -1.0, 1e-6);
    pcm(24, {4194304, -8388608});
    CHECK(readWav(p, w, err));
    CHECK_NEAR(w.samples[0], 0.5, 1e-6);
    CHECK_NEAR(w.samples[1], -1.0, 1e-6);
    ::unlink(p.c_str());
}

static void testMixGainMuteSolo() {
    std::puts("mix, gain ramps, mute, solo, click exempt from solo");
    Engine e(kRate, 8192);
    const float lv[] = {0.1f, 0.2f, 0.05f};
    AudioSet* s = makeSet({"vocals", "piano", "click"}, kRate * 4, [&](int t, int64_t) { return lv[t]; });
    e.send(cmd(Cmd::ClickTrack, 2));
    e.send(cmd(Cmd::Swap, -1, 0, 0, 0, s));
    e.send(cmd(Cmd::Master, -1, 1.0));
    e.send(cmd(Cmd::Play));
    auto x = run(e, 4800);
    CHECK_NEAR(x.back(), 0.35, 1e-4);

    e.send(cmd(Cmd::Gain, 1, 0.5));
    x = run(e, 4800);
    CHECK_NEAR(x.back(), 0.25, 1e-4);
    CHECK(maxStep(x, 0, x.size()) < 0.002);  // smoothed, no step

    e.send(cmd(Cmd::Mute, 0, 0, 0, 1));
    x = run(e, 4800);
    CHECK_NEAR(x.back(), 0.15, 1e-4);
    CHECK(maxStep(x, 0, x.size()) < 0.002);

    e.send(cmd(Cmd::Mute, 0, 0, 0, 0));
    e.send(cmd(Cmd::Solo, 0, 0, 0, 1));  // vocals + click only
    x = run(e, 4800);
    CHECK_NEAR(x.back(), 0.15, 1e-4);

    e.send(cmd(Cmd::Pause));
    x = run(e, 4800);
    CHECK_NEAR(x.back(), 0.0, 1e-9);
    CHECK(maxStep(x, 0, x.size()) < 0.002);  // faded, no click
    CHECK(!e.statPlaying.load());
}

static void testHeadroom() {
    std::puts("headroom and safety limiter");
    Engine e(kRate, 8192);
    // Six stems the way separation leaves them: together they rebuild a mix near 0 dBFS.
    AudioSet* s = makeSet({"vocals", "drums", "bass", "piano", "guitar", "other", "click"}, kRate * 2,
                          [](int t, int64_t i) { return t == 6 ? 0.0f : float(0.16 * std::sin(2 * M_PI * 100 * i / kRate)); });
    e.send(cmd(Cmd::Swap, -1, 0, 0, 0, s));
    e.send(cmd(Cmd::Play));
    auto x = run(e, kRate);
    float peak = 0;
    for (float v : x) peak = std::max(peak, std::fabs(v));
    CHECK(peak < 0.70f);  // 0.96 summed, -3 dB master headroom
    CHECK(e.statLimiterFrames.load() == 0);

    for (int t = 0; t < 6; ++t) e.send(cmd(Cmd::Gain, t, 4.0));  // everything pushed +12 dB
    x = run(e, kRate);
    peak = 0;
    for (float v : x) peak = std::max(peak, std::fabs(v));
    CHECK(peak <= 0.8911f);
    CHECK(e.statClippedFrames.load() > 0);
    CHECK(e.statLimiterFrames.load() > 0);
}

static void testLoop() {
    std::puts("loop passes identical, loop length exact, seams crossfaded");
    for (int xfadeMs : {10, 0}) {
        Engine e(kRate, 8192);
        AudioSet* s = makeSet({"vocals", "bass", "click"}, kRate * 10, [](int t, int64_t i) {
            return float(0.2 * std::sin(2 * M_PI * (220.0 + 110 * t) * double(i) / kRate));
        });
        e.send(cmd(Cmd::Swap, -1, 0, 0, 0, s));
        e.send(cmd(Cmd::Master, -1, 1.0));
        e.send(cmd(Cmd::Xfade, -1, xfadeMs));
        const double a = 1.0, b = 2.3013;  // not a whole number of periods of any sine
        e.send(cmd(Cmd::Loop, -1, a, b, 1));
        e.send(cmd(Cmd::Seek, -1, a));
        e.send(cmd(Cmd::Play));
        const int64_t len = std::llround((b - a) * kRate);
        auto x = run(e, len * 6);
        CHECK(e.statLoops.load() >= 5);
        double diff = 0;
        for (int64_t p = 2; p < 5; ++p)
            for (int64_t i = 0; i < len; ++i) diff = std::max(diff, double(std::fabs(x[size_t(p * len + i)] - x[size_t(len + i)])));
        CHECK(diff < 1e-5);  // every pass is the same audio: stems stayed aligned
        double seam = 0;
        for (int64_t p = 1; p < 5; ++p) seam = std::max(seam, maxStep(x, size_t(p * len - 600), size_t(p * len + 600)));
        const double body = maxStep(x, size_t(len + 1000), size_t(2 * len - 1000));
        if (xfadeMs > 0) {
            CHECK(seam < body * 3.0);
        } else {
            CHECK(seam > body * 3.0);  // a hard cut does jump; proves the check can see it
        }
        freeRetired(e);
    }
}

static void testSeekCrossfade() {
    std::puts("seek while playing crossfades");
    Engine e(kRate, 8192);
    AudioSet* s = makeSet({"vocals"}, kRate * 10, [](int, int64_t i) {
        return float(0.5 * std::sin(2 * M_PI * 300 * double(i) / kRate));
    });
    e.send(cmd(Cmd::Swap, -1, 0, 0, 0, s));
    e.send(cmd(Cmd::Master, -1, 1.0));
    e.send(cmd(Cmd::Play));
    auto x = run(e, 4800);
    e.send(cmd(Cmd::Seek, -1, 5.00123));
    auto y = run(e, 4800);
    x.insert(x.end(), y.begin(), y.end());
    const double body = maxStep(x, 1000, 4700);
    CHECK(maxStep(x, 4700, 5600) < body * 1.5);
    CHECK_NEAR(double(e.statPosFrames.load()) / kRate, 5.00123 + 0.1, 0.01);
}

static void testVersionSwap() {
    std::puts("switching to the 75% version keeps the musical position");
    Engine e(kRate, 8192);
    AudioSet* normal = makeSet({"vocals"}, kRate * 4, [](int, int64_t) { return 0.1f; });
    AudioSet* slow = makeSet({"vocals"}, int64_t(kRate * 4 / 0.75), [](int, int64_t) { return 0.1f; }, 1.0 / 0.75);
    e.send(cmd(Cmd::Swap, -1, 0, 0, 0, normal));
    e.send(cmd(Cmd::Loop, -1, 1.0, 3.0, 1));
    e.send(cmd(Cmd::Seek, -1, 2.0));
    e.send(cmd(Cmd::Play));
    run(e, 256);
    e.send(cmd(Cmd::Swap, -1, 0, 0, 1, slow));
    run(e, 256);
    const double songSec = double(e.statPosFrames.load()) / kRate / e.statTimeScale.load();
    CHECK_NEAR(songSec, 2.0 + 512.0 / kRate, 0.003);  // 256 frames at normal speed + 256 at 0.75
    CHECK_NEAR(e.statTimeScale.load(), 1.0 / 0.75, 1e-9);
    // Loop is kept in song time: running past 3.0 s of song time wraps to 1.0 s.
    run(e, int64_t(kRate * 1.4));
    const double after = double(e.statPosFrames.load()) / kRate / e.statTimeScale.load();
    CHECK(after >= 1.0 && after < 3.0);
    CHECK(e.statLoops.load() >= 1);
    freeRetired(e);
}

static void testRecordingAlignment() {
    std::puts("recording drops the measured round trip so the take lines up");
    const int L = 300;     // simulated round trip
    const int block = 128; // smaller than L, like a real interface
    Engine e(kRate, 8192);
    AudioSet* s = makeSet({"vocals", "click"}, kRate * 6, [](int t, int64_t i) {
        // deterministic, non-periodic content
        uint32_t h = uint32_t(i) * 2654435761u + uint32_t(t) * 97u;
        return float(int(h >> 9) % 2001 - 1000) / 4000.0f;
    });
    e.send(cmd(Cmd::Swap, -1, 0, 0, 0, s));
    e.send(cmd(Cmd::Master, -1, 1.0));
    e.send(cmd(Cmd::Play));

    Recorder rec(e, kRate);
    std::vector<float> outAll;  // left channel of everything played
    std::vector<float> hist(size_t(L + block) * 2, 0.0f), in(size_t(block) * 2), out(size_t(block) * 2);
    size_t w = 0;
    const size_t cap = hist.size() / 2;
    auto step = [&]() {
        for (int t = 0; t < block; ++t) {
            const size_t r = (w + cap - L + size_t(t)) % cap;
            in[size_t(t) * 2] = hist[r * 2];
            in[size_t(t) * 2 + 1] = hist[r * 2 + 1];
        }
        e.process(in.data(), 2, out.data(), 2, block);
        for (int t = 0; t < block; ++t) {
            hist[w * 2] = out[size_t(t) * 2];
            hist[w * 2 + 1] = out[size_t(t) * 2 + 1];
            w = (w + 1) % cap;
            outAll.push_back(out[size_t(t) * 2]);
        }
    };
    for (int i = 0; i < 40; ++i) step();
    const std::string path = "/tmp/stemlive_take_test.wav";
    std::string err;
    CHECK(rec.start(path, 0, 1, L, "test", "unit", err));
    const size_t startFrame = outAll.size();
    for (int i = 0; i < 300; ++i) step();
    rec.stop();
    const size_t stopFrame = outAll.size();  // applied at the start of the next block
    for (int i = 0; i < 200 && rec.status().active; ++i) {
        step();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(!rec.status().active);
    CHECK(rec.status().finished);
    WavData take;
    CHECK(readWav(path, take, err));
    CHECK(int64_t(take.frames) == int64_t(stopFrame - startFrame));
    double worst = 0;
    for (int64_t k = 0; k < take.frames; ++k) worst = std::max(worst, double(std::fabs(take.samples[size_t(k)] - outAll[startFrame + size_t(k)])));
    CHECK(worst < 1e-6);
    ::unlink(path.c_str());
    ::unlink("/tmp/stemlive_take_test.json");
}

int main() {
    testWav();
    testMixGainMuteSolo();
    testHeadroom();
    testLoop();
    testSeekCrossfade();
    testVersionSwap();
    testRecordingAlignment();
    if (gFailures) {
        std::fprintf(stderr, "%d check(s) failed\n", gFailures);
        return 1;
    }
    std::puts("all engine tests passed");
    return 0;
}
