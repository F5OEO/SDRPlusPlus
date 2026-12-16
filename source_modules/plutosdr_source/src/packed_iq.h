#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>

namespace pluto {
    // Tezuka cs12_8mux sends alternating 16-bit I and Q words. Every 24 bytes
    // represent eight complex samples, except for the periodic sync burst.
    class Cs12 {
    public:
        static constexpr unsigned period = 262144;
        uint64_t markers = 0, discontinuities = 0;
        bool locked = false;

        // Reserve eight outputs per full burst including any bytes carried from
        // the previous call. Search byte-wise only until a valid marker arrives.
        template<class Complex>
        size_t decode(const uint8_t* src, size_t bytes, Complex* out) {
            size_t count = 0;
            while (bytes || used == sizeof(carry)) {
                const uint8_t* b = src;
                if (used || bytes < sizeof(carry)) {
                    size_t n = std::min(bytes, sizeof(carry) - used);
                    std::memcpy(carry + used, src, n);
                    used += n;
                    src += n;
                    bytes -= n;
                    if (used < sizeof(carry)) break;
                    b = carry;
                }
                bool marker = b[0] == 0xa1 && (b[19] == 0x24 || b[19] == 0x25)
                    && std::memcmp(b, magic, sizeof(magic)) == 0;
                if (marker) {
                    uint32_t next = b[20] | (uint32_t(b[21]) << 8) | (uint32_t(b[22]) << 16) | (uint32_t(b[23]) << 24);
                    if (locked && (next != counter + 1U || samples != period || version != b[19])) ++discontinuities;
                    counter = next;
                    version = b[19];
                    ++markers;
                    locked = true;
                    samples = 0;
                    // Legacy framing replaces eight samples. Additive framing
                    // inserts metadata between bursts and needs no padding.
                    if (version == 0x24) {
                        for (int i = 0; i < 8; ++i) out[count++] = {lastI, lastQ};
                        samples = 8;
                    }
                }
                else if (locked && samples < period) {
                    for (int half = 0; half < 24; half += 12) {
                        const auto* p = b + half;
                        out[count++] = {even(p[0], p[1]), even(p[2], p[3])};
                        out[count++] = {odd(p[1], p[4]), odd(p[3], p[6])};
                        out[count++] = {even(p[5], p[8]), even(p[7], p[10])};
                        lastI = odd(p[8], p[9]);
                        lastQ = odd(p[10], p[11]);
                        out[count++] = {lastI, lastQ};
                    }
                    samples += 8;
                }
                else {
                    if (locked) {
                        ++discontinuities;
                        locked = false;
                    }
                    if (used) {
                        std::memmove(carry, carry + 1, --used);
                    }
                    else {
                        ++src;
                        --bytes;
                    }
                    continue;
                }
                if (used) used = 0;
                else {
                    src += sizeof(carry);
                    bytes -= sizeof(carry);
                }
            }
            return count;
        }

    private:
        static float normalize(int x) { return (x >= 2048 ? x - 4096 : x) / 2048.0f; }
        static float even(int a, int b) { return normalize((a << 4) | (b >> 4)); }
        static float odd(int b, int c) { return normalize(((b & 15) << 8) | c); }
        static constexpr uint8_t magic[] = {
            0xa1, 0x5c, 0x1e, 0xab, 0xd2, 0xc5, 0xef, 0x12, 0x37, 0x9a,
            0x4d, 0x6b, 0xe1, 0xf0, 0x8a, 0x3c, 0x56, 0x7d, 0x91
        };
        uint8_t carry[24], version = 0;
        size_t used = 0;
        uint32_t samples = 0, counter = 0;
        float lastI = 0, lastQ = 0;
    };
}
