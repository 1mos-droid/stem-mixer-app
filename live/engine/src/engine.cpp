#include "engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sl {
namespace {
constexpr float kHalfPi = 1.57079632679f;

int64_t clampFrame(int64_t v, int64_t hi) { return v < 0 ? 0 : (v > hi ? hi : v); }
}  // namespace

Engine::Engine(int rate, int maxBlock) : rate_(rate), maxBlock_(maxBlock) {
    xfadeFrames_ = int64_t(rate * 0.010);  // 10 ms
    transportStep_ = 1.0f / float(rate * 0.005);  // 5 ms fade on play/pause
    smooth_ = std::exp(-1.0f / float(rate * 0.005));  // ~5 ms gain smoothing
    limRelease_ = 1.0f - std::exp(-1.0f / float(rate * 0.050));
    for (int t = 0; t < kMaxTracks; ++t) {
        gain_[t] = 1.0f;
        mute_[t] = false;
        solo_[t] = false;
        cur_[t] = 1.0f;
    }
    for (auto& p : statPeak) p.store(0.0f);
    recScratch_.resize(size_t(maxBlock) * 2);
}

Engine::~Engine() {
    AudioSet* s = nullptr;
    while (retired_.pop(s)) delete s;
    if (tail_.set && tail_.set != main_.set) delete tail_.set;
    delete main_.set;
}

void Engine::dropSet(AudioSet* s) {
    if (!s || s == main_.set || s == tail_.set) return;
    retired_.push(s);  // freed by the control thread; never in the callback
}

void Engine::updateLoopFrames() {
    if (!main_.set) return;
    const double k = double(rate_) * main_.set->timeScale;
    loopStart_ = clampFrame(std::llround(loopStartSec_ * k), main_.set->frames);
    loopEnd_ = clampFrame(std::llround(loopEndSec_ * k), main_.set->frames);
}

void Engine::emitTimeline(int64_t streamFrame, int kind) {
    if (!recActive_ && kind == 0) return;
    TimelineEvent e;
    e.streamFrame = streamFrame;
    e.setFrame = main_.pos;
    e.timeScale = main_.set ? main_.set->timeScale : 1.0;
    e.playing = running_ ? 1 : 0;
    e.kind = kind;
    timeline_.push(e);
}

void Engine::jumpTo(AudioSet* set, int64_t pos, bool crossfade) {
    AudioSet* prev = main_.set;
    if (crossfade && running_ && main_.set && xfadeFrames_ > 0) {
        if (xfadeLeft_ > 0 && tail_.set) {
            AudioSet* old = tail_.set;  // a second jump during a fade cuts the older tail
            tail_.set = nullptr;
            dropSet(old);
        }
        tail_ = main_;
        xfadeLen_ = xfadeLeft_ = xfadeFrames_;
    } else if (tail_.set) {
        AudioSet* old = tail_.set;
        tail_.set = nullptr;
        xfadeLeft_ = 0;
        dropSet(old);
    }
    main_.set = set;
    main_.pos = pos;
    if (prev != set) dropSet(prev);
}

void Engine::apply(const Cmd& c) {
    const bool validTrack = c.track >= 0 && c.track < kMaxTracks;
    switch (c.op) {
        case Cmd::Play:
            if (!main_.set) break;
            if (!loopOn_ && main_.pos >= main_.set->frames) main_.pos = 0;
            playing_ = true;
            if (!running_) {
                running_ = true;
                emitTimeline(streamFrame_, 0);
            }
            break;
        case Cmd::Pause:
            playing_ = false;  // running_ drops once the fade-out finishes
            break;
        case Cmd::Seek: {
            if (!main_.set) break;
            const double k = double(rate_) * main_.set->timeScale;
            jumpTo(main_.set, clampFrame(std::llround(c.a * k), main_.set->frames), true);
            emitTimeline(streamFrame_, 0);
            break;
        }
        case Cmd::Gain:
            if (validTrack) gain_[c.track] = std::clamp(float(c.a), 0.0f, 4.0f);
            break;
        case Cmd::Mute:
            if (validTrack) mute_[c.track] = c.flag != 0;
            break;
        case Cmd::Solo:
            if (validTrack) solo_[c.track] = c.flag != 0;
            break;
        case Cmd::Master:
            master_ = std::clamp(float(c.a), 0.0f, 2.0f);
            break;
        case Cmd::Loop:
            loopOn_ = c.flag != 0 && c.b > c.a;
            loopStartSec_ = c.a;
            loopEndSec_ = c.b;
            updateLoopFrames();
            break;
        case Cmd::Swap: {
            auto* ns = static_cast<AudioSet*>(c.ptr);
            if (!ns) break;
            if (c.flag && main_.set) {
                // Same song, other version (e.g. the 75% practice render): keep the
                // musical position by scaling through song time.
                const double songFrames = double(main_.pos) / main_.set->timeScale;
                const int64_t pos = clampFrame(std::llround(songFrames * ns->timeScale), ns->frames);
                jumpTo(ns, pos, true);
            } else {
                // A different song starts stopped at the top with no loop.
                playing_ = running_ = false;
                transportGain_ = 0.0f;
                loopOn_ = false;
                jumpTo(ns, 0, false);
            }
            updateLoopFrames();
            statHasSet.store(true);
            emitTimeline(streamFrame_, 0);
            break;
        }
        case Cmd::Xfade:
            xfadeFrames_ = std::clamp<int64_t>(std::llround(c.a * rate_ / 1000.0), 0, rate_ / 5);
            break;
        case Cmd::RecStart:
            if (recActive_ || recTailLeft_ >= 0) break;  // one take at a time
            recRing_ = static_cast<SampleRing*>(c.ptr);
            recFirstChannel_ = std::max(0, c.track);
            recChannels_ = std::clamp(c.flag, 1, 2);
            recLatency_ = std::max<int64_t>(0, std::llround(c.a));
            recActive_ = recRing_ != nullptr;
            statRecording.store(recActive_);
            if (recActive_) emitTimeline(streamFrame_, 1);
            break;
        case Cmd::RecStop:
            if (!recActive_) break;
            emitTimeline(streamFrame_, 3);  // song output ends here
            recActive_ = false;
            // Keep capturing for one round trip: the last notes played against
            // the final output frames arrive that much later at the input.
            recTailLeft_ = recLatency_;
            break;
        case Cmd::Monitor:
            monitorGain_ = std::clamp(float(c.a), 0.0f, 2.0f);
            break;
        case Cmd::ClickTrack:
            clickTrack_ = c.track;
            break;
    }
}

void Engine::process(const float* in, int inChannels, float* out, int outChannels, int frames) {
    int done = 0;
    while (done < frames) {
        const int n = std::min(maxBlock_, frames - done);
        processChunk(in ? in + size_t(done) * inChannels : nullptr, inChannels, out + size_t(done) * outChannels,
                     outChannels, n);
        done += n;
    }
}

void Engine::processChunk(const float* in, int inChannels, float* out, int outChannels, int frames) {
    Cmd c;
    while (cmds_.pop(c)) apply(c);

    // ---- capture input for the take (before mixing; it does not depend on the mix)
    if (recRing_ && (recActive_ || recTailLeft_ >= 0)) {
        int n = frames;
        if (!recActive_) n = int(std::min<int64_t>(frames, recTailLeft_));
        if (n > 0) {
            for (int i = 0; i < n; ++i) {
                for (int ch = 0; ch < recChannels_; ++ch) {
                    const int src = recFirstChannel_ + ch;
                    recScratch_[size_t(i) * recChannels_ + ch] =
                        (in && src < inChannels) ? in[size_t(i) * inChannels + src] : 0.0f;
                }
            }
            if (!recRing_->write(recScratch_.data(), size_t(n) * recChannels_)) {
                // Never block. Tell the writer how many frames are missing so it
                // can insert silence and keep the take aligned.
                statRecDropped.fetch_add(uint64_t(n));
                TimelineEvent gap;
                gap.streamFrame = streamFrame_;
                gap.setFrame = n;
                gap.kind = 4;
                timeline_.push(gap);
            }
        }
        if (!recActive_) {
            recTailLeft_ -= n;
            if (recTailLeft_ <= 0) {
                emitTimeline(streamFrame_ + n, 2);
                recTailLeft_ = -1;
                recRing_ = nullptr;
                statRecording.store(false);
            }
        }
    }

    // ---- per-track targets
    bool anySolo = false;
    const int nTracks = main_.set ? int(main_.set->names.size()) : 0;
    for (int t = 0; t < nTracks; ++t) anySolo = anySolo || (solo_[t] && t != clickTrack_);
    float target[kMaxTracks];
    for (int t = 0; t < kMaxTracks; ++t) {
        const bool soloedOut = anySolo && !solo_[t] && t != clickTrack_;
        target[t] = (mute_[t] || soloedOut) ? 0.0f : gain_[t];
        blockPeak_[t] = 0.0f;
    }
    blockPeak_[kMaxTracks] = 0.0f;

    uint64_t limited = 0, clipped = 0, loops = 0;
    const float* inFrame = in;

    for (int i = 0; i < frames; ++i) {
        for (int t = 0; t < nTracks; ++t) cur_[t] = target[t] + smooth_ * (cur_[t] - target[t]);
        masterCur_ = master_ + smooth_ * (masterCur_ - master_);

        if (playing_) {
            transportGain_ = std::min(1.0f, transportGain_ + transportStep_);
        } else if (running_) {
            transportGain_ -= transportStep_;
            if (transportGain_ <= 0.0f) {
                transportGain_ = 0.0f;
                running_ = false;
                emitTimeline(streamFrame_ + i, 0);
            }
        }

        float l = 0.0f, r = 0.0f;
        if (running_ && main_.set) {
            float wMain = 1.0f, wTail = 0.0f;
            if (xfadeLeft_ > 0) {
                const float x = 1.0f - float(xfadeLeft_) / float(xfadeLen_);
                wMain = std::sin(x * kHalfPi);  // equal-power crossfade
                wTail = std::cos(x * kHalfPi);
            }
            for (const Playhead* p : {&main_, &tail_}) {
                const float w = (p == &main_) ? wMain : wTail;
                if (!p->set || w == 0.0f || p->pos < 0 || p->pos >= p->set->frames) continue;
                const size_t idx = size_t(p->pos) * 2;
                const int nt = std::min(nTracks, int(p->set->names.size()));
                for (int t = 0; t < nt; ++t) {
                    const float g = cur_[t] * w;
                    const float a = p->set->data[t][idx] * g;
                    const float b = p->set->data[t][idx + 1] * g;
                    l += a;
                    r += b;
                    const float pk = std::max(std::fabs(a), std::fabs(b));
                    if (pk > blockPeak_[t]) blockPeak_[t] = pk;
                }
            }

            ++main_.pos;
            if (xfadeLeft_ > 0) {
                ++tail_.pos;
                if (--xfadeLeft_ == 0) {
                    AudioSet* old = tail_.set;
                    tail_.set = nullptr;
                    dropSet(old);
                }
            }

            if (loopOn_ && loopEnd_ > loopStart_) {
                // Crossfade *before* the seam: the tail plays [end-X, end) while the
                // new head plays [start-X, start). When the fade ends we are exactly
                // at `start`, so the loop length stays end - start.
                const int64_t x =
                    std::min({xfadeFrames_, (loopEnd_ - loopStart_) / 4, loopStart_});
                if (main_.pos >= loopEnd_ - x) {
                    jumpTo(main_.set, loopStart_ - x, x > 0);
                    if (x > 0) xfadeLen_ = xfadeLeft_ = x;
                    ++loops;
                    emitTimeline(streamFrame_ + i + 1, 0);
                }
            } else if (main_.pos >= main_.set->frames) {
                main_.pos = main_.set->frames;
                playing_ = running_ = false;
                transportGain_ = 0.0f;
                emitTimeline(streamFrame_ + i + 1, 0);
            }
        }

        const float g = masterCur_ * transportGain_;
        l *= g;
        r *= g;

        if (monitorGain_ > 0.0f && inFrame && recChannels_ > 0) {
            const int c0 = recFirstChannel_;
            const float a = c0 < inChannels ? inFrame[c0] : 0.0f;
            const float b = (recChannels_ > 1 && c0 + 1 < inChannels) ? inFrame[c0 + 1] : a;
            l += a * monitorGain_;
            r += b * monitorGain_;
        }

        // Safety limiter: instant attack, 50 ms release, never lets the sum clip.
        const float pk = std::max(std::fabs(l), std::fabs(r));
        if (pk > 1.0f) ++clipped;
        if (pk * limGain_ > kCeiling) limGain_ = kCeiling / pk;
        l *= limGain_;
        r *= limGain_;
        if (limGain_ < 0.9999f) ++limited;
        limGain_ += (1.0f - limGain_) * limRelease_;

        const float mp = std::max(std::fabs(l), std::fabs(r));
        if (mp > blockPeak_[kMaxTracks]) blockPeak_[kMaxTracks] = mp;

        float* o = out + size_t(i) * outChannels;
        if (outChannels >= 1) o[0] = l;
        if (outChannels >= 2) o[1] = r;
        for (int ch = 2; ch < outChannels; ++ch) o[ch] = 0.0f;
        if (inFrame) inFrame += inChannels;
    }

    streamFrame_ += frames;
    statStreamFrames.store(streamFrame_, std::memory_order_relaxed);
    statPosFrames.store(main_.pos, std::memory_order_relaxed);
    statSetFrames.store(main_.set ? main_.set->frames : 0, std::memory_order_relaxed);
    statTimeScale.store(main_.set ? main_.set->timeScale : 1.0, std::memory_order_relaxed);
    statPlaying.store(playing_, std::memory_order_relaxed);
    if (limited) statLimiterFrames.fetch_add(limited, std::memory_order_relaxed);
    if (clipped) statClippedFrames.fetch_add(clipped, std::memory_order_relaxed);
    if (loops) statLoops.fetch_add(loops, std::memory_order_relaxed);
    for (int t = 0; t <= kMaxTracks; ++t) {
        if (blockPeak_[t] > statPeak[t].load(std::memory_order_relaxed))
            statPeak[t].store(blockPeak_[t], std::memory_order_relaxed);
    }
}

}  // namespace sl
