#pragma once
#include <array>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <vector>

namespace pluto {
    // One IIO producer and one DSP consumer. Slots remain owned until publish
    // or release. Back pressure blocks the reader instead of losing samples.
    class RxQueue {
    public:
        struct Block {
            std::vector<uint8_t> data;
            size_t bytes = 0;
        };

        explicit RxQueue(size_t capacity) {
            for (auto& slot : slots) slot.data.resize(capacity);
        }

        Block* acquire() {
            std::unique_lock<std::mutex> lock(mutex);
            if (size == slots.size()) ++waits;
            changed.wait(lock, [&] { return closed || size < slots.size(); });
            return closed ? nullptr : &slots[write];
        }

        void publish(size_t bytes) {
            std::lock_guard<std::mutex> lock(mutex);
            slots[write].bytes = bytes;
            write = (write + 1) % slots.size();
            ++size;
            changed.notify_one();
        }

        const Block* read() {
            std::unique_lock<std::mutex> lock(mutex);
            changed.wait(lock, [&] { return closed || size; });
            return size ? &slots[head] : nullptr;
        }

        void release() {
            std::lock_guard<std::mutex> lock(mutex);
            head = (head + 1) % slots.size();
            --size;
            changed.notify_one();
        }

        void close() {
            std::lock_guard<std::mutex> lock(mutex);
            closed = true;
            changed.notify_all();
        }

        uint64_t waits = 0; // producer only

    private:
        std::array<Block, 3> slots;
        size_t head = 0, write = 0, size = 0;
        bool closed = false;
        std::mutex mutex;
        std::condition_variable changed;
    };
}
