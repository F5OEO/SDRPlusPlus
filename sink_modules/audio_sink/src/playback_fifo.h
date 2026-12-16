#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

// Single DSP writer, single RtAudio reader. Only the producer can wait.
// A power-of-two capacity keeps the index valid across unsigned counter wrap.
template<class Frame>
class PlaybackFifo {
public:
    // Called with both sides stopped. Cover a 50 ms IIO refill plus scheduling jitter.
    void reset(unsigned rate, unsigned period) {
        threshold = (std::max)(rate / 12, 2 * period);
        unsigned size = 1;
        while (size < 2 * threshold) size *= 2;
        data.resize(size);
        mask = size - 1;
        head = tail = 0;
        underruns = 0;
        played = 0;
        primed = false;
        stopping = false;
    }

    void stop() { stopping = true; }

    void push(const Frame* src, unsigned count) {
        unsigned w = tail.load(std::memory_order_relaxed);
        while (count && !stopping) {
            unsigned room = data.size() - (w - head.load(std::memory_order_acquire));
            if (!room) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            unsigned n = (std::min)({count, room, mask + 1 - (w & mask)});
            std::memcpy(&data[w & mask], src, n * sizeof(Frame));
            src += n;
            count -= n;
            w += n;
            tail.store(w, std::memory_order_release);
        }
    }

    // Never block the audio callback. After starvation, accumulate a fresh
    // reserve instead of alternating partial sound and silence each period.
    void render(Frame* dst, unsigned count) {
        unsigned r = head.load(std::memory_order_relaxed);
        unsigned ready = tail.load(std::memory_order_acquire) - r;
        if (!primed && ready >= threshold) primed = true;
        unsigned n = primed ? (std::min)(ready, count) : 0;
        if (n) {
            unsigned first = (std::min)(n, mask + 1 - (r & mask));
            std::memcpy(dst, &data[r & mask], first * sizeof(Frame));
            if (first < n) std::memcpy(dst + first, data.data(), (n - first) * sizeof(Frame));
            head.store(r + n, std::memory_order_release);
            played.fetch_add(n, std::memory_order_relaxed);
        }
        if (n < count) {
            std::fill(dst + n, dst + count, Frame{});
            if (primed) ++underruns;
            primed = false;
        }
    }

    unsigned framesPlayed() const { return played.load(); }
    unsigned starvations() const { return underruns.load(); }

private:
    std::vector<Frame> data;
    unsigned threshold = 0, mask = 0;
    bool primed = false;
    std::atomic<bool> stopping{false};
    std::atomic<unsigned> head{0}, tail{0}, underruns{0}, played{0};
};
