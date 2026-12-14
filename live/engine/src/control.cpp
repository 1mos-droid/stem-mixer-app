#include "control.hpp"

#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sstream>
#include <algorithm>

#include "json_out.hpp"

namespace sl {
namespace {

std::vector<std::string> splitFields(const std::string& line) {
    std::vector<std::string> out;
    if (line.find('\t') != std::string::npos) {
        size_t start = 0;
        while (true) {
            const size_t t = line.find('\t', start);
            out.push_back(line.substr(start, t == std::string::npos ? std::string::npos : t - start));
            if (t == std::string::npos) break;
            start = t + 1;
        }
    } else {
        std::istringstream ss(line);
        std::string f;
        while (ss >> f) out.push_back(f);
    }
    return out;
}

bool toDouble(const std::string& s, double& v) {
    char* end = nullptr;
    v = std::strtod(s.c_str(), &end);
    return end && end != s.c_str() && *end == '\0';
}

std::string errorJson(const std::string& cmd, const std::string& msg) {
    JsonOut j;
    j.beginObject().key("type").str("error").key("cmd").str(cmd).key("message").str(msg).endObject();
    return j.str();
}

std::string ackJson(const std::string& cmd) {
    JsonOut j;
    j.beginObject().key("type").str("ack").key("cmd").str(cmd).endObject();
    return j.str();
}

}  // namespace

Controller::Controller(Engine& engine, DeviceStats& stats, bool synchronousLoads)
    : engine_(engine), stats_(stats), syncLoads_(synchronousLoads), recorder_(engine, engine.rate()) {
    for (int t = 0; t < kMaxTracks; ++t) {
        gain_[t] = 1.0f;
        mute_[t] = false;
        solo_[t] = false;
    }
}

Controller::~Controller() {
    if (loader_.joinable()) loader_.join();
    std::lock_guard<std::mutex> lk(loadMu_);
    delete loaded_.set;
}

void Controller::emit(const std::string& json) {
    if (broadcast_) broadcast_(json);
}

int Controller::trackIndex(const std::string& s) const {
    for (size_t i = 0; i < names_.size(); ++i)
        if (names_[i] == s) return int(i);
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (end && end != s.c_str() && *end == '\0' && v >= 0 && v < kMaxTracks) return int(v);
    return -1;
}

void Controller::handleLine(const std::string& rawLine, const std::function<void(const std::string&)>& reply) {
    std::string line = rawLine;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    const auto f = splitFields(line);
    if (f.empty() || f[0].empty() || f[0][0] == '#') return;
    const std::string& cmd = f[0];

    auto send = [&](const Cmd& c) {
        if (!engine_.send(c)) {
            reply(errorJson(cmd, "engine command queue full"));
            return false;
        }
        return true;
    };
    auto need = [&](size_t n) {
        if (f.size() < n) {
            reply(errorJson(cmd, "expected " + std::to_string(n - 1) + " argument(s)"));
            return false;
        }
        return true;
    };

    Cmd c;
    double a = 0, b = 0;
    if (cmd == "ping") {
        reply(ackJson(cmd));
    } else if (cmd == "status") {
        reply(statusJson());
    } else if (cmd == "play" || cmd == "pause") {
        c.op = cmd == "play" ? Cmd::Play : Cmd::Pause;
        if (send(c)) reply(ackJson(cmd));
    } else if (cmd == "toggle") {
        c.op = engine_.statPlaying.load() ? Cmd::Pause : Cmd::Play;
        if (send(c)) reply(ackJson(cmd));
    } else if (cmd == "seek") {
        if (!need(2)) return;
        if (!toDouble(f[1], a)) return reply(errorJson(cmd, "bad seconds"));
        c.op = Cmd::Seek;
        c.a = a < 0 ? 0 : a;
        if (send(c)) reply(ackJson(cmd));
    } else if (cmd == "gain" || cmd == "mute" || cmd == "solo") {
        if (!need(3)) return;
        const int t = trackIndex(f[1]);
        if (t < 0) return reply(errorJson(cmd, "unknown track " + f[1]));
        if (!toDouble(f[2], a)) return reply(errorJson(cmd, "bad value"));
        c.track = t;
        if (cmd == "gain") {
            c.op = Cmd::Gain;
            c.a = a;
            gain_[t] = float(a < 0 ? 0 : (a > 4 ? 4 : a));
        } else if (cmd == "mute") {
            c.op = Cmd::Mute;
            c.flag = a != 0;
            mute_[t] = a != 0;
        } else {
            c.op = Cmd::Solo;
            c.flag = a != 0;
            solo_[t] = a != 0;
        }
        if (send(c)) reply(ackJson(cmd));
    } else if (cmd == "master") {
        if (!need(2)) return;
        if (!toDouble(f[1], a)) return reply(errorJson(cmd, "bad value"));
        c.op = Cmd::Master;
        c.a = a;
        master_ = float(a < 0 ? 0 : (a > 2 ? 2 : a));
        if (send(c)) reply(ackJson(cmd));
    } else if (cmd == "loop") {
        if (!need(4)) return;
        double en = 0;
        if (!toDouble(f[1], a) || !toDouble(f[2], b) || !toDouble(f[3], en)) return reply(errorJson(cmd, "bad value"));
        c.op = Cmd::Loop;
        c.a = a;
        c.b = b;
        c.flag = en != 0;
        loopOn_ = en != 0 && b > a;
        loopStart_ = a;
        loopEnd_ = b;
        if (send(c)) reply(ackJson(cmd));
    } else if (cmd == "xfade") {
        if (!need(2)) return;
        if (!toDouble(f[1], a)) return reply(errorJson(cmd, "bad value"));
        c.op = Cmd::Xfade;
        c.a = a;
        xfadeMs_ = a;
        if (send(c)) reply(ackJson(cmd));
    } else if (cmd == "monitor") {
        if (!need(2)) return;
        if (!toDouble(f[1], a)) return reply(errorJson(cmd, "bad value"));
        c.op = Cmd::Monitor;
        c.a = a;
        monitor_ = a;
        if (send(c)) reply(ackJson(cmd));
    } else if (cmd == "load") {
        // load <song> <version> <timeScale> <name> <path> [<name> <path> ...]
        if (f.size() < 6 || (f.size() - 4) % 2 != 0) return reply(errorJson(cmd, "usage: load song version timeScale name path ..."));
        Pending p;
        p.song = f[1];
        p.version = f[2];
        if (!toDouble(f[3], p.timeScale) || p.timeScale <= 0) return reply(errorJson(cmd, "bad timeScale"));
        for (size_t i = 4; i + 1 < f.size(); i += 2) p.sources.push_back({f[i], f[i + 1]});
        {
            std::lock_guard<std::mutex> lk(loadMu_);
            if (loading_) return reply(errorJson(cmd, "a load is already running"));
            loading_ = true;
            loadingVersion_ = p.version;
        }
        reply(ackJson(cmd));
        startLoad(std::move(p));
    } else if (cmd == "rec_start") {
        // rec_start <path> <firstInputChannel> <channels> <latencyFrames> [latencySource]
        if (!need(5)) return;
        double ch0 = 0, nch = 0, lat = 0;
        if (!toDouble(f[2], ch0) || !toDouble(f[3], nch) || !toDouble(f[4], lat)) return reply(errorJson(cmd, "bad value"));
        if (stats_.inputChannels <= 0) return reply(errorJson(cmd, "engine was started without input channels (--input-channels)"));
        if (int(ch0) + int(nch) > stats_.inputChannels)
            return reply(errorJson(cmd, "input channels out of range; device has " + std::to_string(stats_.inputChannels)));
        std::string err;
        const std::string src = f.size() > 5 ? f[5] : "given on the command line";
        if (!recorder_.start(f[1], int(ch0), int(nch), int64_t(lat), src, song_, err)) return reply(errorJson(cmd, err));
        lastRecActive_ = true;
        reply(ackJson(cmd));
    } else if (cmd == "rec_stop") {
        recorder_.stop();
        reply(ackJson(cmd));
    } else if (cmd == "quit") {
        quit_.store(true);
        reply(ackJson(cmd));
    } else {
        reply(errorJson(cmd, "unknown command"));
    }
}

void Controller::startLoad(Pending p) {
    auto work = [this, p]() {
        Loaded l;
        l.song = p.song;
        l.set = loadAudioSet(p.sources, engine_.rate(), p.version, p.timeScale, l.error, l.warnings);
        l.done = true;
        std::lock_guard<std::mutex> lk(loadMu_);
        loaded_ = l;
    };
    if (syncLoads_) {
        work();
        tick();
        return;
    }
    if (loader_.joinable()) loader_.join();
    loader_ = std::thread(work);
}

void Controller::finishLoad(Loaded& l) {
    JsonOut j;
    j.beginObject().key("type").str("event");
    if (!l.set) {
        j.key("event").str("load_failed").key("song").str(l.song).key("message").str(l.error).endObject();
        emit(j.str());
        return;
    }
    const bool keep = !song_.empty() && l.song == song_ && l.set->names == names_;
    int click = -1;
    for (size_t i = 0; i < l.set->names.size(); ++i)
        if (l.set->names[i] == "click" || l.set->names[i] == "metronome") click = int(i);
    Cmd c;
    c.op = Cmd::ClickTrack;
    c.track = click;
    engine_.send(c);
    Cmd s;
    s.op = Cmd::Swap;
    s.ptr = l.set;
    s.flag = keep ? 1 : 0;
    const double dur = double(l.set->frames) / engine_.rate() / l.set->timeScale;
    const std::string version = l.set->version;
    if (!engine_.send(s)) {
        delete l.set;
        j.key("event").str("load_failed").key("song").str(l.song).key("message").str("engine command queue full").endObject();
        emit(j.str());
        return;
    }
    if (!keep) {
        loopOn_ = false;
        names_ = l.set->names;
    }
    song_ = l.song;
    version_ = version;
    j.key("event").str("loaded").key("song").str(song_).key("version").str(version_);
    j.key("kept_position").boolean(keep).key("duration").num(dur);
    j.key("warnings").beginArray();
    for (const auto& w : l.warnings) j.str(w);
    j.endArray().endObject();
    emit(j.str());
}

void Controller::tick() {
    AudioSet* old = nullptr;
    while (engine_.popRetired(old)) delete old;

    Loaded l;
    {
        std::lock_guard<std::mutex> lk(loadMu_);
        if (loaded_.done) {
            l = loaded_;
            loaded_ = Loaded{};
            loading_ = false;
        }
    }
    if (l.done) finishLoad(l);

    if (lastRecActive_) {
        const RecorderStatus rs = recorder_.status();
        if (!rs.active) {
            lastRecActive_ = false;
            JsonOut j;
            j.beginObject().key("type").str("event").key("event").str("record_finished");
            j.key("path").str(rs.path).key("frames").num(rs.frames).key("clean").boolean(rs.finished);
            j.key("gap_frames").num(int64_t(rs.gapFrames)).key("error").str(rs.error).endObject();
            emit(j.str());
        }
    }
}

std::string Controller::statusJson() {
    const int rate = engine_.rate();
    const double scale = engine_.statTimeScale.load();
    const int64_t pos = engine_.statPosFrames.load();
    const int64_t frames = engine_.statSetFrames.load();
    JsonOut j;
    j.beginObject();
    j.key("type").str("status");
    j.key("song").str(song_);
    j.key("version").str(version_);
    j.key("time_scale").num(scale);
    j.key("rate").num(rate);
    j.key("playing").boolean(engine_.statPlaying.load());
    j.key("position").num(double(pos) / rate / scale);
    j.key("duration").num(double(frames) / rate / scale);
    j.key("position_frames").num(pos);
    {
        std::lock_guard<std::mutex> lk(loadMu_);
        j.key("loading").boolean(loading_);
        j.key("loading_version").str(loading_ ? loadingVersion_ : "");
    }
    j.key("loop").beginObject().key("enabled").boolean(loopOn_).key("start").num(loopStart_).key("end").num(loopEnd_).endObject();
    j.key("master").num(double(master_));
    j.key("master_peak").num(double(engine_.statPeak[kMaxTracks].exchange(0.0f)));
    j.key("xfade_ms").num(xfadeMs_);
    j.key("monitor").num(monitor_);
    j.key("tracks").beginArray();
    for (size_t t = 0; t < names_.size(); ++t) {
        j.beginObject();
        j.key("name").str(names_[t]);
        j.key("gain").num(double(gain_[t]));
        j.key("mute").boolean(mute_[t]);
        j.key("solo").boolean(solo_[t]);
        j.key("peak").num(double(engine_.statPeak[t].exchange(0.0f)));
        j.endObject();
    }
    j.endArray();
    j.key("counters").beginObject();
    j.key("callbacks").num(int64_t(stats_.callbacks.load()));
    j.key("output_underflows").num(int64_t(stats_.outputUnderflows.load()));
    j.key("input_overflows").num(int64_t(stats_.inputOverflows.load()));
    j.key("output_overflows").num(int64_t(stats_.outputOverflows.load()));
    j.key("input_underflows").num(int64_t(stats_.inputUnderflows.load()));
    j.key("late_callbacks").num(int64_t(stats_.lateCallbacks.load()));
    j.key("max_callback_ms").num(double(stats_.maxCallbackNs.load()) / 1e6);
    j.key("cpu_load").num(stats_.cpuLoad.load());
    j.key("limiter_frames").num(int64_t(engine_.statLimiterFrames.load()));
    j.key("clipped_frames").num(int64_t(engine_.statClippedFrames.load()));
    j.key("loops").num(int64_t(engine_.statLoops.load()));
    j.key("rec_dropped_frames").num(int64_t(engine_.statRecDropped.load()));
    j.key("stream_frames").num(engine_.statStreamFrames.load());
    j.endObject();
    const RecorderStatus rs = recorder_.status();
    j.key("recording").beginObject();
    j.key("active").boolean(rs.active);
    j.key("capturing").boolean(engine_.statRecording.load());
    j.key("path").str(rs.path);
    j.key("seconds").num(double(rs.frames) / rate);
    j.key("gap_frames").num(int64_t(rs.gapFrames));
    j.endObject();
    j.key("device").beginObject();
    j.key("driver").str(stats_.driver);
    j.key("name").str(stats_.deviceName);
    j.key("host_api").str(stats_.hostApi);
    j.key("rate").num(stats_.rate);
    j.key("frames_per_buffer").num(stats_.framesPerBuffer);
    j.key("input_channels").num(stats_.inputChannels);
    j.key("output_channels").num(stats_.outputChannels);
    j.key("reported_input_latency_ms").num(stats_.inputLatency * 1000.0);
    j.key("reported_output_latency_ms").num(stats_.outputLatency * 1000.0);
    j.endObject();
    j.endObject();
    return j.str();
}

void Controller::logStatus(const char* label) {
    if (logPath_.empty()) return;
    std::FILE* f = std::fopen(logPath_.c_str(), "a");
    if (!f) return;
    char when[32];
    std::time_t t = std::time(nullptr);
    std::strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&t));
    std::fprintf(f, "%s %s %s\n", when, label, statusJson().c_str());
    std::fclose(f);
}

void Controller::shutdown() {
    if (recorder_.status().active) {
        recorder_.stop();
        recorder_.waitFinished(5000);
    }
}

int Controller::serve(const std::string& socketPath, std::atomic<bool>& stop) {
    const int lfd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (lfd < 0) {
        std::perror("socket");
        return 1;
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (socketPath.size() >= sizeof(addr.sun_path)) {
        std::fprintf(stderr, "socket path too long: %s\n", socketPath.c_str());
        return 1;
    }
    std::strncpy(addr.sun_path, socketPath.c_str(), sizeof(addr.sun_path) - 1);
    ::unlink(socketPath.c_str());
    if (::bind(lfd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 || ::listen(lfd, 8) < 0) {
        std::perror(("bind/listen " + socketPath).c_str());
        ::close(lfd);
        return 1;
    }
    ::chmod(socketPath.c_str(), 0600);  // only this user may drive the engine

    struct Client {
        int fd;
        std::string buf;
    };
    std::vector<Client> clients;
    auto sendTo = [](int fd, const std::string& s) {
        std::string line = s + "\n";
        // Never let a slow client stall the control thread; drop the line instead.
        ::send(fd, line.data(), line.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
    };
    setBroadcast([&](const std::string& s) {
        for (auto& c : clients) sendTo(c.fd, s);
    });

    auto lastStatus = std::chrono::steady_clock::now();
    auto lastLog = lastStatus;
    while (!stop.load() && !quit_.load()) {
        std::vector<pollfd> fds;
        fds.push_back({lfd, POLLIN, 0});
        for (auto& c : clients) fds.push_back({c.fd, POLLIN, 0});
        ::poll(fds.data(), fds.size(), 20);

        if (fds[0].revents & POLLIN) {
            const int cfd = ::accept(lfd, nullptr, nullptr);
            if (cfd >= 0) {
                if (clients.size() >= 16) {
                    ::close(cfd);
                } else {
                    clients.push_back({cfd, {}});
                    sendTo(cfd, statusJson());
                }
            }
        }
        for (size_t i = 1; i < fds.size(); ++i) {
            if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            Client& cl = clients[i - 1];
            char tmp[4096];
            const ssize_t n = ::recv(cl.fd, tmp, sizeof tmp, 0);
            if (n <= 0) {
                ::close(cl.fd);
                cl.fd = -1;
                continue;
            }
            cl.buf.append(tmp, size_t(n));
            size_t nl;
            while ((nl = cl.buf.find('\n')) != std::string::npos) {
                const std::string line = cl.buf.substr(0, nl);
                cl.buf.erase(0, nl + 1);
                const int fd = cl.fd;
                handleLine(line, [&](const std::string& r) { sendTo(fd, r); });
            }
            if (cl.buf.size() > 1 << 20) {  // runaway client
                ::close(cl.fd);
                cl.fd = -1;
            }
        }
        clients.erase(std::remove_if(clients.begin(), clients.end(), [](const Client& c) { return c.fd < 0; }),
                      clients.end());

        tick();
        const auto now = std::chrono::steady_clock::now();
        if (now - lastStatus >= std::chrono::milliseconds(100)) {
            lastStatus = now;
            if (!clients.empty()) {
                const std::string s = statusJson();
                for (auto& c : clients) sendTo(c.fd, s);
            }
        }
        if (now - lastLog >= std::chrono::seconds(60)) {
            lastLog = now;
            logStatus("periodic");
        }
    }
    for (auto& c : clients) ::close(c.fd);
    setBroadcast(nullptr);
    ::close(lfd);
    ::unlink(socketPath.c_str());
    return 0;
}

}  // namespace sl
