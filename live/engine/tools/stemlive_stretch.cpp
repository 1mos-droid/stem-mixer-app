// stemlive-stretch: makes a slowed practice version of a song.
//
// Every channel of every stem goes through ONE Rubber Band stretcher, so all
// stems get exactly the same time map and stay aligned with each other and
// with the click. Pitch is unchanged. The output is padded or trimmed to
// exactly round(frames / speed) frames, so the engine can map positions
// between versions with a plain ratio.
//
// usage: stemlive-stretch --speed 0.75 --rate 48000 --out DIR name=path.wav ...
//
// Prints "progress 0.42" lines while it works and a JSON summary at the end.
// It writes only into DIR; the caller moves DIR into place when it finishes.

#include <rubberband/RubberBandStretcher.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "audio_set.hpp"
#include "wav.hpp"

using RubberBand::RubberBandStretcher;

int main(int argc, char** argv) {
    double speed = 0.75;
    int rate = 48000;
    std::string out;
    std::vector<sl::TrackSource> sources;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--speed" && i + 1 < argc) speed = std::atof(argv[++i]);
        else if (a == "--rate" && i + 1 < argc) rate = std::atoi(argv[++i]);
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a.find('=') != std::string::npos) sources.push_back({a.substr(0, a.find('=')), a.substr(a.find('=') + 1)});
        else {
            std::fprintf(stderr, "unknown argument %s\n", a.c_str());
            return 2;
        }
    }
    if (out.empty() || sources.empty() || speed < 0.25 || speed > 2.0 || rate < 8000) {
        std::fprintf(stderr, "usage: stemlive-stretch --speed 0.75 --rate 48000 --out DIR name=path.wav ...\n");
        return 2;
    }

    std::string err;
    std::vector<std::string> warnings;
    std::unique_ptr<sl::AudioSet> in(sl::loadAudioSet(sources, rate, "input", 1.0, err, warnings));
    if (!in) {
        std::fprintf(stderr, "stemlive-stretch: %s\n", err.c_str());
        return 1;
    }
    for (const auto& w : warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());

    const size_t tracks = in->names.size();
    const size_t channels = tracks * 2;
    const int64_t inFrames = in->frames;
    const int64_t target = std::llround(double(inFrames) / speed);

    RubberBandStretcher rb(size_t(rate), channels,
                           RubberBandStretcher::OptionProcessRealTime | RubberBandStretcher::OptionEngineFiner |
                               RubberBandStretcher::OptionPitchHighConsistency,
                           1.0 / speed, 1.0);
    const size_t block = 1024;
    rb.setMaxProcessSize(block);

    std::vector<std::unique_ptr<sl::WavWriter>> writers;
    for (size_t t = 0; t < tracks; ++t) {
        writers.emplace_back(new sl::WavWriter());
        if (!writers.back()->open(out + "/" + in->names[t] + ".wav", rate, 2, err)) {
            std::fprintf(stderr, "stemlive-stretch: %s\n", err.c_str());
            return 1;
        }
    }

    std::vector<std::vector<float>> inBuf(channels, std::vector<float>(block)), outBuf(channels, std::vector<float>(block * 4));
    std::vector<const float*> inPtr(channels);
    std::vector<float*> outPtr(channels);
    std::vector<float> inter(block * 4 * 2);

    int64_t toSkip = int64_t(rb.getStartDelay());
    int64_t written = 0;
    bool writeOk = true;
    auto drain = [&]() {
        for (;;) {
            const int avail = rb.available();
            if (avail <= 0) return avail;
            const size_t n = std::min<size_t>(size_t(avail), block * 4);
            for (size_t c = 0; c < channels; ++c) outPtr[c] = outBuf[c].data();
            const size_t got = rb.retrieve(outPtr.data(), n);
            size_t from = 0;
            if (toSkip > 0) {
                from = size_t(std::min<int64_t>(toSkip, int64_t(got)));
                toSkip -= int64_t(from);
            }
            size_t count = got - from;
            if (written + int64_t(count) > target) count = size_t(target - written);
            if (count == 0) continue;
            for (size_t t = 0; t < tracks; ++t) {
                for (size_t i = 0; i < count; ++i) {
                    inter[i * 2] = outBuf[t * 2][from + i];
                    inter[i * 2 + 1] = outBuf[t * 2 + 1][from + i];
                }
                writeOk = writers[t]->write(inter.data(), count) && writeOk;
            }
            written += int64_t(count);
        }
    };

    // Lead-in padding the stretcher asks for, so the first output sample
    // lines up with the first input sample once the start delay is skipped.
    size_t pad = rb.getPreferredStartPad();
    while (pad > 0) {
        const size_t n = std::min(pad, block);
        for (size_t c = 0; c < channels; ++c) {
            std::fill(inBuf[c].begin(), inBuf[c].begin() + n, 0.0f);
            inPtr[c] = inBuf[c].data();
        }
        rb.process(inPtr.data(), n, false);
        drain();
        pad -= n;
    }

    int lastPct = -1;
    for (int64_t pos = 0; pos < inFrames; pos += int64_t(block)) {
        const size_t n = size_t(std::min<int64_t>(int64_t(block), inFrames - pos));
        for (size_t t = 0; t < tracks; ++t) {
            const float* src = in->data[t].data() + size_t(pos) * 2;
            for (size_t i = 0; i < n; ++i) {
                inBuf[t * 2][i] = src[i * 2];
                inBuf[t * 2 + 1][i] = src[i * 2 + 1];
            }
        }
        for (size_t c = 0; c < channels; ++c) inPtr[c] = inBuf[c].data();
        const bool last = pos + int64_t(n) >= inFrames;
        rb.process(inPtr.data(), n, last);
        drain();
        const int pct = int(100.0 * double(pos + int64_t(n)) / double(inFrames));
        if (pct / 2 != lastPct / 2) {
            lastPct = pct;
            std::printf("progress %.2f\n", pct / 100.0 * 0.98);
            std::fflush(stdout);
        }
    }
    while (drain() != -1 && written < target) {
        // Some versions need a nudge to flush the tail.
        if (rb.available() == 0) {
            for (size_t c = 0; c < channels; ++c) {
                std::fill(inBuf[c].begin(), inBuf[c].end(), 0.0f);
                inPtr[c] = inBuf[c].data();
            }
            break;
        }
    }
    // Pad with silence to the exact length.
    if (written < target) {
        std::fill(inter.begin(), inter.end(), 0.0f);
        while (written < target) {
            const size_t n = size_t(std::min<int64_t>(int64_t(block * 4), target - written));
            for (auto& w : writers) writeOk = w->write(inter.data(), n) && writeOk;
            written += int64_t(n);
        }
    }
    for (auto& w : writers) {
        writeOk = w->flushHeader() && writeOk;
        w->close();
    }
    if (!writeOk) {
        std::fprintf(stderr, "stemlive-stretch: writing the output failed (disk full?)\n");
        return 1;
    }
    std::printf("progress 1.00\n");
    std::printf("{\"tracks\":%zu,\"rate\":%d,\"speed\":%.4f,\"input_frames\":%lld,\"output_frames\":%lld}\n", tracks, rate,
                speed, (long long)inFrames, (long long)written);
    return 0;
}
