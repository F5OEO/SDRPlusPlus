// Linux test double for the libiio 0.26 calls used by the Pluto source.
// No sockets or device handles. A wall clock paces a repeatable byte stream.
#include <iio.h>
#include <cassert>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

struct iio_scan_context {} scan;
struct iio_context_info {} info;
struct iio_context {} context;
struct iio_device {} device;
struct iio_channel { bool enabled; } channels[4]{};
struct iio_buffer {} buffer;
static std::vector<uint8_t> data;
static int rate, step, mask;
static uint64_t position;
using Clock = std::chrono::steady_clock;
static Clock::time_point epoch;

iio_scan_context* iio_create_scan_context(const char*, unsigned) { return &scan; }
void iio_scan_context_destroy(iio_scan_context*) {}
ssize_t iio_scan_context_get_info_list(iio_scan_context*, iio_context_info*** out) {
    static iio_context_info* list[] = {&info, nullptr};
    *out = list;
    return 1;
}
const char* iio_context_info_get_description(const iio_context_info*) { return "LibreSDR fixture"; }
const char* iio_context_info_get_uri(const iio_context_info*) { return "fixture:local"; }
void iio_context_info_list_free(iio_context_info**) {}
iio_context* iio_create_context_from_uri(const char* uri) {
    assert(!strcmp(uri, "fixture:local"));
    return &context;
}
void iio_context_destroy(iio_context*) {}
iio_device* iio_context_find_device(const iio_context*, const char*) { return &device; }
iio_channel* iio_device_find_channel(const iio_device*, const char* name, bool) {
    return channels + (name[0] == 'v' ? name[7] - '0' : 0);
}
int iio_device_debug_attr_read_longlong(const iio_device*, const char*, long long* value) { *value = 1; return 0; }
int iio_device_debug_attr_write_longlong(const iio_device*, const char*, long long) { return 0; }
static bool latched, injectLater, opened, checkedStartup;
static std::thread::id reader;
static std::atomic<unsigned> refills{0};
int iio_device_reg_read(iio_device*, uint32_t addr, uint32_t* value) {
    *value = 0;
    if (addr == 0x80000088) {
        if (opened && checkedStartup) {
            assert(std::this_thread::get_id() != reader);
            if (std::getenv("PLUTO_FIXTURE_SLOW_POLL")) {
                unsigned start = refills.load();
                std::this_thread::sleep_for(std::chrono::milliseconds(125));
                fprintf(stderr, "fixture concurrent_refills=%u\n", refills.load() - start);
            }
        }
        else if (opened) {
            assert(!refills.load());
            checkedStartup = true;
        }
        if (injectLater && Clock::now() - epoch >= std::chrono::milliseconds(1300)) {
            latched = true;
            injectLater = false;
        }
        *value = latched ? 4 : 0;
    }
    return 0;
}
int iio_device_reg_write(iio_device*, uint32_t addr, uint32_t value) {
    if (addr == 0x80000088) {
        assert(value == 4);
        if (std::getenv("PLUTO_FIXTURE_STUCK")) return -5;
        latched = false;
    }
    return 0;
}
static unsigned requested;
int iio_device_set_kernel_buffers_count(const iio_device*, unsigned count) {
    requested = count;
    latched = std::getenv("PLUTO_FIXTURE_STALE") != nullptr;
    fprintf(stderr, "fixture requested=%u\n", count);
    return count == 16 && std::getenv("PLUTO_FIXTURE_REJECT16") ? -1 : 0;
}
ssize_t iio_channel_attr_write(const iio_channel*, const char*, const char*) { return 0; }
int iio_channel_attr_write_bool(const iio_channel*, const char*, bool) { return 0; }
int iio_channel_attr_write_double(const iio_channel*, const char*, double) { return 0; }
int iio_channel_attr_write_longlong(const iio_channel*, const char* attr, long long value) {
    if (!strcmp(attr, "sampling_frequency")) rate = value;
    return 0;
}
void iio_channel_enable(iio_channel* c) { c->enabled = true; }
void iio_channel_disable(iio_channel* c) { c->enabled = false; }

iio_buffer* iio_device_create_buffer(const iio_device*, size_t words, bool) {
    if (requested == 16 && std::getenv("PLUTO_FIXTURE_FAIL16")) return nullptr;
    reader = std::this_thread::get_id();
    refills = 0;
    opened = true;
    checkedStartup = false;
    latched = latched || std::getenv("PLUTO_FIXTURE_STARTUP") != nullptr;
    injectLater = std::getenv("PLUTO_FIXTURE_LATER") != nullptr;
    mask = 0;
    for (int i = 0; i < 4; ++i) if (channels[i].enabled) mask |= 1 << i;
    fprintf(stderr, "fixture mask=%d rate=%d\n", mask, rate);
    if (mask >= 4) mask >>= 2;
    assert(mask >= 1 && mask <= 3 && rate > 0);
    step = mask == 3 ? 4 : 2;
    data.resize(words * step);
    for (size_t i = 0; i < data.size(); ++i) data[i] = uint8_t(i * 31 + 17);
    position = 0;
    epoch = Clock::now();
    return &buffer;
}
ptrdiff_t iio_buffer_step(const iio_buffer*) { return step; }
void* iio_buffer_start(const iio_buffer*) { return data.data(); }
void iio_buffer_cancel(iio_buffer*) {}
void iio_buffer_destroy(iio_buffer*) { opened = injectLater = false; }

ssize_t iio_buffer_refill(iio_buffer*) {
    assert(checkedStartup && reader == std::this_thread::get_id());
    ++refills;
    // A real source can return fewer bytes than requested or fail outright.
    // In fault mode exercise one half block, then terminate after two reports.
    if (std::getenv("PLUTO_FIXTURE_FAULT")) {
        if (position == 0) {
            position = data.size() / 2;
            return position;
        }
        if (Clock::now() - epoch > std::chrono::milliseconds(2400)) return -5;
    }
    if (!position && std::getenv("PLUTO_FIXTURE_DELAY"))
        std::this_thread::sleep_for(std::chrono::milliseconds(125));
    double bytesPerSample = step;
    if (mask == 2) {
        constexpr unsigned period = 262144 * 3 + 24;
        bytesPerSample = double(period) / 262144;
        // Restore old marker positions before inserting the next set.
        std::memset(data.data(), 0x31, data.size());
        for (auto k = position / period; k * period < position + data.size(); ++k) {
            uint8_t marker[24] = {0xa1,0x5c,0x1e,0xab,0xd2,0xc5,0xef,0x12,0x37,0x9a,
                0x4d,0x6b,0xe1,0xf0,0x8a,0x3c,0x56,0x7d,0x91,0x25};
            for (int j = 0; j < 4; ++j) marker[20+j] = k >> (8*j);
            for (int j = 0; j < 24; ++j) {
                size_t offset = k * period + j - position;
                if (offset < data.size()) data[offset] = marker[j];
            }
        }
    }
    position += data.size();
    std::this_thread::sleep_until(epoch + std::chrono::duration<double>(position / (rate * bytesPerSample)));
    return data.size();
}
