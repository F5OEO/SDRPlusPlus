#include "../src/packed_iq.h"
#include "../src/rx_queue.h"
#include <cassert>
#include <cstdio>
#include <thread>
#include <random>
#include <vector>

struct IQ { float i, q; };

int main() {
    // Hand-packed sample pairs, including extrema and sign transitions.
    uint8_t burst[24] = {
        0x80,0x07,0x7f,0xf8,0xff,0xff,0x00,0x00,0xf0,0x01,0x1f,0xff,
        0x00,0x01,0x00,0x02,0x23,0x45,0x34,0x56,0x67,0x89,0x78,0x9a
    };
    int expected[][2] = {{-2048,2047},{2047,-2048},{-1,1},{1,-1},
        {0,0},{0x123,0x234},{0x456,0x567},{0x789,0x89a-4096}};
    uint8_t marker[24] = {0xa1,0x5c,0x1e,0xab,0xd2,0xc5,0xef,0x12,0x37,0x9a,
        0x4d,0x6b,0xe1,0xf0,0x8a,0x3c,0x56,0x7d,0x91,0x25,0xff,0xff,0xff,0xff};
    for (size_t split = 1; split <= 72; ++split) {
        pluto::Cs12 decoder;
        std::vector<uint8_t> bytes(31, 0x42);
        bytes.insert(bytes.end(), marker, marker + 24);
        bytes.insert(bytes.end(), burst, burst + 24);
        IQ out[32]{};
        size_t count = 0;
        for (size_t j = 0; j < bytes.size(); j += split) {
            count += decoder.decode(bytes.data() + j, std::min(split, bytes.size() - j), out + count);
        }
        assert(count == 8 && decoder.locked && decoder.markers == 1);
        for (size_t j = 0; j < count; ++j) {
            assert(out[j].i * 2048 == expected[j][0] && out[j].q * 2048 == expected[j][1]);
        }
    }

    for (bool legacy : {false, true}) {
        pluto::Cs12 decoder;
        IQ out[8]{};
        marker[19] = legacy ? 0x24 : 0x25;
        std::memset(marker + 20, 0xff, 4);
        assert(decoder.decode(marker, 24, out) == (legacy ? 8 : 0));
        for (int j = legacy ? 1 : 0; j < 32768; ++j) assert(decoder.decode(burst, 24, out) == 8);
        std::memset(marker + 20, 0, 4);
        assert(decoder.decode(marker, 24, out) == (legacy ? 8 : 0));
        assert(decoder.discontinuities == 0 && decoder.markers == 2);
        if (legacy) for (auto v : out) assert(v.i * 2048 == 0x789 && v.q * 2048 == 0x89a-4096);
        marker[20] = 2;
        decoder.decode(marker, 24, out);
        assert(decoder.discontinuities == 1);
        for (int j = legacy ? 1 : 0; j < 32768; ++j) decoder.decode(burst, 24, out);
        decoder.decode(burst, 24, out);
        assert(!decoder.locked && decoder.discontinuities == 2);
        decoder.decode(marker, 24, out);
        assert(decoder.locked && decoder.markers == 4);
    }

    // Compare dispatch and portable decoding through long runs, split markers,
    // a counter jump, and a missing byte that forces byte-wise reacquisition.
    std::mt19937 rng(1701);
    for (bool legacy : {false, true}) {
        std::vector<uint8_t> input;
        marker[19] = legacy ? 0x24 : 0x25;
        for (int frame = 0; frame < 5; ++frame) {
            marker[20] = frame + (frame >= 2);
            input.insert(input.end(), marker, marker + 24);
            for (int k = legacy ? 24 : 0; k < 3 * 262144; ++k)
                input.push_back(static_cast<uint8_t>(rng()));
            if (frame == 2) input.pop_back();
        }
        pluto::Cs12 scalar(false), dispatched;
        std::vector<IQ> a(65544), b(65544);
        for (size_t pos = 0; pos < input.size();) {
            size_t len = std::min<size_t>(1 + rng() % 196608, input.size() - pos);
            size_t n = scalar.decode(input.data() + pos, len, a.data());
            size_t m = dispatched.decode(input.data() + pos, len, b.data());
            assert(n == m && !std::memcmp(a.data(), b.data(), n * sizeof(IQ)));
            assert(scalar.markers == dispatched.markers && scalar.locked == dispatched.locked);
            assert(scalar.discontinuities == dispatched.discontinuities);
            pos += len;
        }
        assert(dispatched.locked && dispatched.discontinuities > 0);
    }

    // Repeated wrap, ordered delivery, draining, and closure with all slots full.
    pluto::RxQueue queue(8);
    std::thread writer([&] {
        for (uint64_t k = 0; k < 10000; ++k) {
            auto slot = queue.acquire();
            assert(slot);
            std::memcpy(slot->data.data(), &k, 8);
            queue.publish(8);
        }
        queue.close();
    });
    for (uint64_t k = 0; k < 10000; ++k) {
        auto slot = queue.read();
        assert(slot && slot->bytes == 8 && !std::memcmp(slot->data.data(), &k, 8));
        queue.release();
    }
    assert(!queue.read());
    writer.join();
    pluto::RxQueue full(1);
    for (int i = 0; i < 3; ++i) { assert(full.acquire()); full.publish(1); }
    std::thread blocked([&] { assert(!full.acquire()); });
    full.close();
    blocked.join();
    puts("PASS: framed CS12 and RX queue");
}
