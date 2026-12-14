#include "recorder.hpp"

#include <chrono>
#include <cstdio>
#include <deque>

#include "json_out.hpp"

namespace sl {

Recorder::~Recorder() {
    if (thread_.joinable()) {
        stop();
        waitFinished(3000);
        running_.store(false);
        thread_.join();
    }
}

bool Recorder::start(const std::string& path, int firstChannel, int channels, int64_t latencyFrames,
                     const std::string& latencySource, const std::string& songName, std::string& err) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (st_.active) {
            err = "already recording";
            return false;
        }
    }
    if (thread_.joinable()) thread_.join();  // previous take has finished

    channels_ = channels < 1 ? 1 : (channels > 2 ? 2 : channels);
    if (!wav_.open(path, rate_, channels_, err)) return false;
    ring_ = std::make_unique<SampleRing>(size_t(rate_) * channels_ * 30);  // 30 s of slack
    latency_ = latencyFrames < 0 ? 0 : latencyFrames;
    latencySource_ = latencySource;
    songName_ = songName;
    jsonPath_ = path.size() > 4 && path.compare(path.size() - 4, 4, ".wav") == 0
                    ? path.substr(0, path.size() - 4) + ".json"
                    : path + ".json";
    skipLeft_ = latency_;
    startStream_ = -1;
    outputEndTake_ = -1;
    segments_.clear();
    gapFrames_ = 0;

    Cmd c;
    c.op = Cmd::RecStart;
    c.ptr = ring_.get();
    c.track = firstChannel;
    c.flag = channels_;
    c.a = double(latency_);
    if (!engine_.send(c)) {
        wav_.close();
        err = "engine command queue full";
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        st_ = RecorderStatus{};
        st_.active = true;
        st_.path = path;
    }
    running_.store(true);
    thread_ = std::thread([this] { run(); });
    return true;
}

void Recorder::stop() {
    Cmd c;
    c.op = Cmd::RecStop;
    engine_.send(c);
}

bool Recorder::waitFinished(int timeoutMs) {
    for (int waited = 0; waited < timeoutMs; waited += 10) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!st_.active) return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

RecorderStatus Recorder::status() {
    std::lock_guard<std::mutex> lk(mu_);
    return st_;
}

void Recorder::writeFrames(const float* data, int64_t frames) {
    static const std::vector<float> zeros(4096 * 2, 0.0f);
    if (skipLeft_ > 0) {
        const int64_t s = frames < skipLeft_ ? frames : skipLeft_;
        skipLeft_ -= s;
        frames -= s;
        if (data) data += s * channels_;
    }
    while (frames > 0) {
        if (data) {
            wav_.write(data, size_t(frames));
            frames = 0;
        } else {
            const int64_t n = frames < 4096 ? frames : 4096;
            wav_.write(zeros.data(), size_t(n));
            frames -= n;
        }
    }
}

void Recorder::writeSidecar(bool final) {
    JsonOut j;
    j.beginObject();
    j.key("take").str(st_.path);
    j.key("song").str(songName_);
    j.key("rate").num(rate_);
    j.key("channels").num(channels_);
    j.key("frames").num(wav_.frames());
    j.key("complete").boolean(final);
    j.key("latency_frames").num(latency_);
    j.key("latency_ms").num(1000.0 * double(latency_) / rate_);
    j.key("latency_source").str(latencySource_);
    j.key("output_end_take_frame").num(outputEndTake_);
    j.key("gap_frames").num(int64_t(gapFrames_));
    j.key("note").str(
        "take frame k lines up with song output frame k; segments map take frames to positions in the "
        "playing version (set_frame / rate / time_scale = song seconds)");
    j.key("segments").beginArray();
    for (const auto& s : segments_) {
        j.beginObject();
        j.key("take_frame").num(s.takeFrame);
        j.key("set_frame").num(s.setFrame);
        j.key("time_scale").num(s.timeScale);
        j.key("playing").boolean(s.playing != 0);
        j.endObject();
    }
    j.endArray();
    j.endObject();
    const std::string tmp = jsonPath_ + ".tmp";
    if (std::FILE* f = std::fopen(tmp.c_str(), "wb")) {
        const std::string& s = j.str();
        std::fwrite(s.data(), 1, s.size(), f);
        std::fputc('\n', f);
        std::fclose(f);
        std::rename(tmp.c_str(), jsonPath_.c_str());
    }
}

void Recorder::run() {
    std::vector<float> buf(size_t(8192) * channels_);
    std::deque<std::pair<int64_t, int64_t>> gaps;  // (stream frame, missing frames)
    int64_t cursor = -1;                           // stream frame of the next sample in the ring
    int64_t endStream = -1;
    auto lastFlush = std::chrono::steady_clock::now();
    std::string error;

    while (true) {
        // Read samples first, then events: an event that describes these
        // samples was always pushed before them.
        const size_t got = ring_->read(buf.data(), buf.size());
        const int64_t frames = int64_t(got) / channels_;

        TimelineEvent e;
        while (engine_.popTimeline(e)) {
            switch (e.kind) {
                case 1:
                    startStream_ = e.streamFrame;
                    cursor = e.streamFrame;
                    segments_.push_back({0, e.setFrame, e.timeScale, e.playing});
                    break;
                case 0:
                    if (startStream_ >= 0)
                        segments_.push_back({e.streamFrame - startStream_, e.setFrame, e.timeScale, e.playing});
                    break;
                case 2:
                    endStream = e.streamFrame;
                    break;
                case 3:
                    if (startStream_ >= 0) outputEndTake_ = e.streamFrame - startStream_;
                    break;
                case 4:
                    gaps.emplace_back(e.streamFrame, e.setFrame);
                    break;
            }
        }

        int64_t off = 0;
        if (cursor < 0 && frames > 0) {
            error = "recorder lost its start marker";
            cursor = 0;
        }
        while (off < frames) {
            if (!gaps.empty() && gaps.front().first <= cursor) {
                writeFrames(nullptr, gaps.front().second);
                gapFrames_ += uint64_t(gaps.front().second);
                cursor += gaps.front().second;
                gaps.pop_front();
                continue;
            }
            int64_t n = frames - off;
            if (!gaps.empty()) n = std::min(n, gaps.front().first - cursor);
            writeFrames(buf.data() + off * channels_, n);
            off += n;
            cursor += n;
        }
        while (!gaps.empty() && cursor >= 0 && gaps.front().first <= cursor) {
            writeFrames(nullptr, gaps.front().second);
            gapFrames_ += uint64_t(gaps.front().second);
            cursor += gaps.front().second;
            gaps.pop_front();
        }

        {
            std::lock_guard<std::mutex> lk(mu_);
            st_.frames = wav_.frames();
            st_.gapFrames = gapFrames_;
            if (!error.empty()) st_.error = error;
        }

        const bool done = endStream >= 0 && cursor >= endStream;
        const auto now = std::chrono::steady_clock::now();
        if (done || now - lastFlush > std::chrono::seconds(1)) {
            wav_.flushHeader();
            writeSidecar(done);
            lastFlush = now;
        }
        if (done) break;
        if (!running_.load() && got == 0) break;  // shutting down without a clean stop
        if (got == 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    const bool clean = endStream >= 0;
    wav_.close();
    writeSidecar(clean);
    std::lock_guard<std::mutex> lk(mu_);
    st_.active = false;
    st_.finished = clean;
    st_.frames = wav_.frames();
}

}  // namespace sl
