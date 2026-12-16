#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <type_traits>
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__)) && !defined(_MSC_VER)
#include <immintrin.h>
#define PLUTO_AVX2_DISPATCH
#endif

namespace pluto {
    // Tezuka cs12_8mux sends alternating 16-bit I and Q words. Every 24 bytes
    // represent eight complex samples, except for the periodic sync burst.
    class Cs12 {
    public:
        static bool supportsAvx2() {
#ifdef PLUTO_AVX2_DISPATCH
            return __builtin_cpu_supports("avx2");
#else
            return false;
#endif
        }

        explicit Cs12(bool accelerate = true) : vectorized(accelerate && supportsAvx2()) {}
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
                    size_t n = (std::min)(bytes, sizeof(carry) - used);
                    std::memcpy(carry + used, src, n);
                    used += n;
                    src += n;
                    bytes -= n;
                    if (used < sizeof(carry)) break;
                    b = carry;
                }
#ifdef PLUTO_AVX2_DISPATCH
                if (vectorized && !used && locked && samples < period) {
                    const size_t limit = std::min<size_t>(bytes / 24, (period - samples) / 8);
                    size_t bursts = unpackAvx2(b, limit, out + count);
                    if (bursts) {
                        count += bursts * 8;
                        samples += bursts * 8;
                        src += bursts * 24;
                        bytes -= bursts * 24;
                        lastI = odd(src[-4], src[-3]);
                        lastQ = odd(src[-2], src[-1]);
                        continue;
                    }
                }
#endif
                if (isMarker(b)) {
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
        const bool vectorized;
        static bool isMarker(const uint8_t* b) {
            return b[0] == 0xa1 && (b[19] == 0x24 || b[19] == 0x25)
                && std::memcmp(b, magic, sizeof(magic)) == 0;
        }

#ifdef PLUTO_AVX2_DISPATCH
        // Two overlapping loads cover exactly 24 bytes, even at the last burst.
        // Shuffle each 12-byte half into alternating left/right-aligned IQ pairs.
        template<class Complex>
        __attribute__((target("avx2")))
        static size_t unpackAvx2(const uint8_t* p, size_t limit, Complex* dst) {
            static_assert(sizeof(Complex) == 2 * sizeof(float) && std::is_trivially_copyable_v<Complex>);
            const auto select = _mm256_setr_epi8(
                1,0,3,2,4,1,6,3,8,5,10,7,9,8,11,10,
                5,4,7,6,8,5,10,7,12,9,14,11,13,12,15,14);
            const auto scale = _mm256_set1_ps(1.0f / 2048);
            size_t n = 0;
            for (; n < limit && !isMarker(p); ++n, p += 24, dst += 8) {
                auto lo = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
                auto hi = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 8));
                auto raw = _mm256_inserti128_si256(_mm256_castsi128_si256(lo), hi, 1);
                auto words = _mm256_shuffle_epi8(raw, select);
                auto aligned = _mm256_blend_epi16(words, _mm256_slli_epi16(words, 4), 0xcc);
                auto iq = _mm256_srai_epi16(aligned, 4);
                auto a = _mm256_cvtepi32_ps(_mm256_cvtepi16_epi32(_mm256_castsi256_si128(iq)));
                auto b = _mm256_cvtepi32_ps(_mm256_cvtepi16_epi32(_mm256_extracti128_si256(iq, 1)));
                a = _mm256_mul_ps(a, scale);
                b = _mm256_mul_ps(b, scale);
                std::memcpy(dst, &a, sizeof(a));
                std::memcpy(dst + 4, &b, sizeof(b));
            }
            return n;
        }
#endif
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

#ifdef PLUTO_AVX2_DISPATCH
#undef PLUTO_AVX2_DISPATCH
#endif
