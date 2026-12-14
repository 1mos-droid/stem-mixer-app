// stemlive-tools: helpers for the acceptance tests.
//
//   gen-session DIR [--seconds S] [--rate R]
//       Writes vocals/drums/bass/piano/guitar/other/click WAVs for testing.
//       Each stem is a steady sine (so any discontinuity is easy to see) and
//       every stem carries the same one-sample marker at 0.25 s past each
//       second, so a misaligned stem shows up as a split marker in the mix.
//   check-loop RENDER.wav --start A --end B [--passes N] [--xfade-ms X]
//       RENDER must start playing at A with the loop A..B on (see the test
//       scripts). Compares every loop pass with the second one and measures
//       the jump at each seam.
//   check-take TAKE.wav --sidecar TAKE.json --click CLICK.wav
//       Finds clicks in a take recorded through a loopback cable and checks
//       that each lands where the click track says it should.
//   dropouts WAV [--min-ms 2]
//       Counts runs of exact digital silence inside a recording (what the
//       recorder writes when it had to fill a gap) and sudden level drops.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "wav.hpp"

using namespace sl;

namespace {

std::map<std::string, std::string> parseOpts(int argc, char** argv, int from, std::vector<std::string>& pos) {
    std::map<std::string, std::string> m;
    for (int i = from; i < argc; ++i) {
        std::string a = argv[i];
        if (a.rfind("--", 0) == 0 && i + 1 < argc) {
            m[a.substr(2)] = argv[++i];
        } else {
            pos.push_back(a);
        }
    }
    return m;
}

double optD(const std::map<std::string, std::string>& m, const char* k, double d) {
    auto it = m.find(k);
    return it == m.end() ? d : std::atof(it->second.c_str());
}

std::vector<float> mono(const WavData& w) {
    std::vector<float> m(size_t(w.frames));
    for (int64_t i = 0; i < w.frames; ++i) {
        double s = 0;
        for (int c = 0; c < w.channels; ++c) s += w.samples[size_t(i) * w.channels + c];
        m[size_t(i)] = float(s / w.channels);
    }
    return m;
}

bool load(const std::string& p, WavData& w) {
    std::string err;
    if (!readWav(p, w, err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return false;
    }
    return true;
}

int genSession(const std::string& dir, double seconds, int rate) {
    ::mkdir(dir.c_str(), 0755);
    const char* names[] = {"vocals", "drums", "bass", "piano", "guitar", "other"};
    const double freqs[] = {220.0, 277.18, 329.63, 392.0, 440.0, 523.25};
    const int64_t n = int64_t(seconds * rate);
    for (int s = 0; s < 6; ++s) {
        std::vector<float> d(size_t(n) * 2);
        for (int64_t i = 0; i < n; ++i) {
            float v = float(0.08 * std::sin(2 * M_PI * freqs[s] * double(i) / rate));
            if (i % rate == rate / 4) v += 0.1f;  // marker, identical frame in every stem
            d[size_t(i) * 2] = d[size_t(i) * 2 + 1] = v;
        }
        std::string err;
        if (!writeWav(dir + "/" + names[s] + ".wav", rate, 2, d, err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
    }
    // Click: 120 bpm, 20 ms decaying 1 kHz bursts (like librosa.clicks).
    std::vector<float> c(size_t(n) * 2, 0.0f);
    const int64_t beat = rate / 2;
    const int64_t len = rate / 50;
    for (int64_t b = 0; b < n; b += beat) {
        for (int64_t i = 0; i < len && b + i < n; ++i) {
            // 1 ms attack so the click itself has no kink; any kink near a
            // loop seam then comes from the seam.
            const double attack = std::min(1.0, double(i) / (rate / 1000.0));
            const float v = float(0.5 * attack * std::exp(-double(i) / (len / 5.0)) *
                                  std::sin(2 * M_PI * 1000.0 * double(i) / rate));
            c[size_t(b + i) * 2] = c[size_t(b + i) * 2 + 1] = v;
        }
    }
    std::string err;
    if (!writeWav(dir + "/click.wav", rate, 2, c, err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }
    std::printf("wrote 6 stems + click (%.1f s at %d Hz) to %s\n", seconds, rate, dir.c_str());
    return 0;
}

std::vector<int64_t> spikes(const std::vector<float>& x, int64_t from, int64_t to, float thresh) {
    std::vector<int64_t> out;
    for (int64_t i = std::max<int64_t>(from, 1); i + 1 < to && i + 1 < int64_t(x.size()); ++i) {
        const float d = x[size_t(i)] - 0.5f * (x[size_t(i - 1)] + x[size_t(i + 1)]);
        if (std::fabs(d) > thresh) {
            out.push_back(i - from);
            i += 8;
        }
    }
    return out;
}

int checkLoop(const std::string& path, const std::map<std::string, std::string>& o) {
    WavData w;
    if (!load(path, w)) return 1;
    const std::vector<float> x = mono(w);
    const double a = optD(o, "start", 0), b = optD(o, "end", 0);
    const int64_t len = std::llround((b - a) * w.rate);
    if (len <= 0) {
        std::fprintf(stderr, "need --start and --end\n");
        return 2;
    }
    const int64_t passes = std::min<int64_t>(int64_t(optD(o, "passes", 1e9)), int64_t(x.size()) / len);
    if (passes < 3) {
        std::fprintf(stderr, "render holds %lld loop passes; need at least 3\n", (long long)passes);
        return 2;
    }
    const int64_t guard = std::llround(optD(o, "xfade-ms", 10) / 1000.0 * w.rate) + 64;

    // Pass 0 has the play fade-in; compare everything with pass 1.
    double worstDiff = 0;
    int64_t worstPass = -1;
    for (int64_t p = 2; p < passes; ++p) {
        for (int64_t i = guard; i < len - guard; ++i) {
            const double d = std::fabs(double(x[size_t(p * len + i)]) - x[size_t(len + i)]);
            if (d > worstDiff) {
                worstDiff = d;
                worstPass = p;
            }
        }
    }
    const auto ref = spikes(x, len, 2 * len, 0.1f);
    int splitMarkers = 0, movedMarkers = 0;
    for (int64_t p = 1; p < passes; ++p) {
        const auto s = spikes(x, p * len, (p + 1) * len, 0.1f);
        if (s != ref) ++movedMarkers;
        for (size_t i = 1; i < s.size(); ++i)
            if (s[i] - s[i - 1] < w.rate / 10) ++splitMarkers;
    }
    // Largest second difference (a step or kink shows up here, smooth audio
    // does not) within the crossfade window around each seam, versus the
    // largest one anywhere else in a pass.
    auto kink = [&](int64_t i) { return double(std::fabs(x[size_t(i)] - 2 * x[size_t(i - 1)] + x[size_t(i - 2)])); };
    double seamJump = 0, bodyJump = 0;
    for (int64_t p = 1; p < passes; ++p) {
        const int64_t seam = p * len;
        for (int64_t i = seam - guard; i < seam + guard; ++i)
            seamJump = std::max(seamJump, kink(i));
    }
    for (int64_t i = len + guard; i < 2 * len - guard; ++i) {
        bool nearSpike = false;
        for (int64_t s : ref)
            if (std::llabs(i - (len + s)) < 4) nearSpike = true;
        if (!nearSpike) bodyJump = std::max(bodyJump, kink(i));
    }
    const bool aligned = worstDiff < 1e-3 && splitMarkers == 0 && movedMarkers == 0;
    const bool smooth = seamJump <= bodyJump * 3.0 + 1e-4;
    std::printf("{\"passes\":%lld,\"max_pass_difference\":%.6g,\"worst_pass\":%lld,\"markers_per_pass\":%zu,"
                "\"passes_with_moved_markers\":%d,\"split_markers\":%d,\"seam_max_jump\":%.6g,"
                "\"body_max_jump\":%.6g,\"aligned\":%s,\"seams_smooth\":%s}\n",
                (long long)passes, worstDiff, (long long)worstPass, ref.size(), movedMarkers, splitMarkers, seamJump,
                bodyJump, aligned ? "true" : "false", smooth ? "true" : "false");
    return aligned && smooth ? 0 : 1;
}

// Minimal reader for the recorder's take.json (flat numbers + segments array).
struct Segment {
    int64_t take, set;
    double scale;
    bool playing;
};
bool readSidecar(const std::string& path, std::vector<Segment>& segs, int64_t& latency) {
    std::ifstream in(path);
    if (!in) return false;
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string s = ss.str();
    auto numAfter = [&](const std::string& key, size_t from, size_t& at) -> double {
        at = s.find("\"" + key + "\":", from);
        if (at == std::string::npos) return NAN;
        at += key.size() + 3;
        return std::atof(s.c_str() + at);
    };
    size_t at = 0;
    latency = int64_t(numAfter("latency_frames", 0, at));
    size_t p = s.find("\"segments\"");
    while (p != std::string::npos) {
        size_t a1;
        const double t = numAfter("take_frame", p, a1);
        if (std::isnan(t)) break;
        size_t a2, a3;
        const double sf = numAfter("set_frame", a1, a2);
        const double sc = numAfter("time_scale", a2, a3);
        const size_t pl = s.find("\"playing\":", a3);
        const bool playing = pl != std::string::npos && s.compare(pl + 10, 4, "true") == 0;
        segs.push_back({int64_t(t), int64_t(sf), sc, playing});
        p = pl;
    }
    return !segs.empty();
}

std::vector<int64_t> onsets(const std::vector<float>& x, float rel, int64_t holdoff) {
    float peak = 0;
    for (float v : x) peak = std::max(peak, std::fabs(v));
    std::vector<int64_t> out;
    const float th = peak * rel;
    for (int64_t i = 0; i < int64_t(x.size()); ++i) {
        if (std::fabs(x[size_t(i)]) > th) {
            out.push_back(i);
            i += holdoff;
        }
    }
    return out;
}

int checkTake(const std::string& takePath, const std::map<std::string, std::string>& o) {
    WavData take, click;
    if (!load(takePath, take)) return 1;
    auto ci = o.find("click");
    auto si = o.find("sidecar");
    if (ci == o.end() || si == o.end()) {
        std::fprintf(stderr, "need --click and --sidecar\n");
        return 2;
    }
    if (!load(ci->second, click)) return 1;
    std::vector<Segment> segs;
    int64_t latency = 0;
    if (!readSidecar(si->second, segs, latency)) {
        std::fprintf(stderr, "cannot read segments from %s\n", si->second.c_str());
        return 1;
    }
    const int64_t hold = take.rate / 8;
    const auto takeOn = onsets(mono(take), 0.3f, hold);
    const auto clickOn = onsets(mono(click), 0.3f, hold);
    const double clickScale = double(click.rate) / take.rate;
    std::vector<double> errs;
    for (int64_t k : takeOn) {
        const Segment* sg = nullptr;
        for (const auto& s : segs)
            if (s.take <= k) sg = &s;
        if (!sg || !sg->playing) continue;
        const double songFrame = double(sg->set + (k - sg->take)) / sg->scale;  // in take-rate frames
        const double expect = songFrame * clickScale;
        // nearest click onset
        double best = 1e18;  // signed distance to the nearest click onset
        for (int64_t c : clickOn) {
            const double d = double(c) - expect;
            if (std::fabs(d) < std::fabs(best)) best = d;
        }
        // Positive error = the take's click arrives later than the click track's.
        if (std::fabs(best) < click.rate * 0.1) errs.push_back(-best / clickScale);
    }
    if (errs.empty()) {
        std::fprintf(stderr, "no clicks matched; was the click track audible in the loopback recording?\n");
        return 1;
    }
    double sum = 0, worst = 0;
    for (double e : errs) {
        sum += e;
        worst = std::max(worst, std::fabs(e));
    }
    const double mean = sum / double(errs.size());
    const double toMs = 1000.0 / take.rate;
    const bool ok = std::fabs(mean) * toMs <= 1.0 && worst * toMs <= 2.0;
    std::printf("{\"clicks_checked\":%zu,\"latency_frames_used\":%lld,\"mean_error_ms\":%.3f,\"worst_error_ms\":%.3f,"
                "\"within_1ms_mean_2ms_worst\":%s}\n",
                errs.size(), (long long)latency, mean * toMs, worst * toMs, ok ? "true" : "false");
    return ok ? 0 : 1;
}

// Writes each playing stretch of a take as its own WAV that starts at song
// time 0 (silence until the take begins), so it can be dropped into a DAW
// next to the stems and lines up. A take recorded straight through gives one
// file; each loop pass or seek starts a new one. Takes recorded on a slowed
// practice version line up with that version's stems.
int exportTake(const std::string& takePath, const std::map<std::string, std::string>& o) {
    WavData take;
    if (!load(takePath, take)) return 1;
    auto si = o.find("sidecar");
    auto oi = o.find("out-dir");
    if (si == o.end() || oi == o.end()) {
        std::fprintf(stderr, "need --sidecar and --out-dir\n");
        return 2;
    }
    std::vector<Segment> segs;
    int64_t latency = 0;
    if (!readSidecar(si->second, segs, latency)) {
        std::fprintf(stderr, "cannot read segments from %s\n", si->second.c_str());
        return 1;
    }
    const int64_t minFrames = int64_t(optD(o, "min-seconds", 0.5) * take.rate);
    int n = 0;
    std::printf("{\"files\":[");
    for (size_t i = 0; i < segs.size(); ++i) {
        const auto& sg = segs[i];
        const int64_t end = i + 1 < segs.size() ? segs[i + 1].take : take.frames;
        const int64_t len = std::min(end, take.frames) - sg.take;
        if (!sg.playing || len < minFrames) continue;
        char name[64];
        std::snprintf(name, sizeof name, "/pass-%02d.wav", ++n);
        const std::string path = oi->second + name;
        WavWriter w;
        std::string err;
        if (!w.open(path, take.rate, take.channels, err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        std::vector<float> zeros(size_t(4096) * take.channels, 0.0f);
        for (int64_t left = sg.set; left > 0; left -= 4096) w.write(zeros.data(), size_t(std::min<int64_t>(4096, left)));
        w.write(take.samples.data() + size_t(sg.take) * take.channels, size_t(len));
        w.flushHeader();
        w.close();
        std::printf("%s{\"path\":\"%s\",\"starts_at_s\":%.4f,\"seconds\":%.3f,\"time_scale\":%.6f}", n > 1 ? "," : "",
                    path.c_str(), double(sg.set) / take.rate, double(len) / take.rate, sg.scale);
    }
    std::printf("]}\n");
    return n > 0 ? 0 : 1;
}

int dropouts(const std::string& path, const std::map<std::string, std::string>& o) {
    WavData w;
    if (!load(path, w)) return 1;
    const int64_t minRun = std::max<int64_t>(2, std::llround(optD(o, "min-ms", 2) / 1000.0 * w.rate));
    int runs = 0;
    int64_t run = 0, longest = 0;
    bool started = false;
    std::vector<double> at;
    for (int64_t i = 0; i < w.frames; ++i) {
        bool zero = true;
        for (int c = 0; c < w.channels; ++c)
            if (w.samples[size_t(i) * w.channels + c] != 0.0f) zero = false;
        if (!zero) {
            if (started && run >= minRun) {
                ++runs;
                at.push_back(double(i - run) / w.rate);
                longest = std::max(longest, run);
            }
            started = true;
            run = 0;
        } else if (started) {
            ++run;
        }
    }
    bool nonFinite = false;
    for (float v : w.samples)
        if (!std::isfinite(v)) nonFinite = true;
    std::printf("{\"file\":\"%s\",\"seconds\":%.3f,\"silent_gaps\":%d,\"longest_gap_ms\":%.2f,\"non_finite_samples\":%s,"
                "\"first_gaps_at_s\":[",
                path.c_str(), double(w.frames) / w.rate, runs, 1000.0 * double(longest) / w.rate,
                nonFinite ? "true" : "false");
    for (size_t i = 0; i < at.size() && i < 10; ++i) std::printf("%s%.3f", i ? "," : "", at[i]);
    std::printf("]}\n");
    return runs == 0 && !nonFinite ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr,
                     "usage: stemlive-tools gen-session DIR [--seconds S] [--rate R]\n"
                     "       stemlive-tools check-loop RENDER.wav --start A --end B [--passes N] [--xfade-ms X]\n"
                     "       stemlive-tools check-take TAKE.wav --sidecar TAKE.json --click CLICK.wav\n"
                     "       stemlive-tools dropouts REC.wav [--min-ms 2]\n"
                     "       stemlive-tools export-take TAKE.wav --sidecar TAKE.json --out-dir DIR\n");
        return 2;
    }
    const std::string cmd = argv[1];
    std::vector<std::string> pos;
    const auto o = parseOpts(argc, argv, 2, pos);
    if (pos.empty()) {
        std::fprintf(stderr, "missing file argument\n");
        return 2;
    }
    if (cmd == "gen-session") return genSession(pos[0], optD(o, "seconds", 30), int(optD(o, "rate", 48000)));
    if (cmd == "check-loop") return checkLoop(pos[0], o);
    if (cmd == "check-take") return checkTake(pos[0], o);
    if (cmd == "dropouts") return dropouts(pos[0], o);
    if (cmd == "export-take") return exportTake(pos[0], o);
    std::fprintf(stderr, "unknown command %s\n", cmd.c_str());
    return 2;
}
