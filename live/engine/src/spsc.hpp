// Lock-free single-producer / single-consumer queues.
//
// These are the only way data crosses into or out of the audio callback.
// Neither side ever blocks, allocates or takes a lock.
#pragma once

#include <atomic>
#include <cstddef>
#include <vector>

namespace sl {

// Fixed-capacity queue of trivially copyable items (commands, pointers).
template <typename T>
class SpscQueue {
public:
    explicit SpscQueue(size_t capacity) : buf_(capacity + 1) {}

    bool push(const T& v) {
        const size_t w = write_.load(std::memory_order_relaxed);
        const size_t next = (w + 1) % buf_.size();
        if (next == read_.load(std::memory_order_acquire)) return false;  // full
        buf_[w] = v;
        write_.store(next, std::memory_order_release);
        return true;
    }

    bool pop(T& out) {
        const size_t r = read_.load(std::memory_order_relaxed);
        if (r == write_.load(std::memory_order_acquire)) return false;  // empty
        out = buf_[r];
        read_.store((r + 1) % buf_.size(), std::memory_order_release);
        return true;
    }

private:
    std::vector<T> buf_;
    alignas(64) std::atomic<size_t> write_{0};
    alignas(64) std::atomic<size_t> read_{0};
};

// Sample ring buffer for streaming audio between the callback and a
// disk-writer thread. Capacity is in samples.
class SampleRing {
public:
    explicit SampleRing(size_t capacity) : buf_(capacity + 1) {}

    size_t writable() const {
        const size_t w = write_.load(std::memory_order_relaxed);
        const size_t r = read_.load(std::memory_order_acquire);
        return (r + buf_.size() - w - 1) % buf_.size();
    }
    size_t readable() const {
        const size_t w = write_.load(std::memory_order_acquire);
        const size_t r = read_.load(std::memory_order_relaxed);
        return (w + buf_.size() - r) % buf_.size();
    }

    // Writes all n samples or nothing; returns false when there is no room.
    bool write(const float* src, size_t n) {
        if (writable() < n) return false;
        size_t w = write_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < n; ++i) {
            buf_[w] = src[i];
            w = (w + 1 == buf_.size()) ? 0 : w + 1;
        }
        write_.store(w, std::memory_order_release);
        return true;
    }

    size_t read(float* dst, size_t max) {
        size_t n = readable();
        if (n > max) n = max;
        size_t r = read_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < n; ++i) {
            dst[i] = buf_[r];
            r = (r + 1 == buf_.size()) ? 0 : r + 1;
        }
        read_.store(r, std::memory_order_release);
        return n;
    }

private:
    std::vector<float> buf_;
    alignas(64) std::atomic<size_t> write_{0};
    alignas(64) std::atomic<size_t> read_{0};
};

}  // namespace sl
