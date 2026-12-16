#include <utils/flog.h>
#include <module.h>
#include <gui/gui.h>
#include <signal_path/signal_path.h>
#include <core.h>
#include <gui/style.h>
#include <gui/smgui.h>
#include <iio.h>
#include <ad9361.h>
#include <utils/optionlist.h>
#include <algorithm>
#include <regex>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include "packed_iq.h"
#include "rx_queue.h"

#define CONCAT(a, b) ((std::string(a) + b).c_str())

SDRPP_MOD_INFO{
    /* Name:            */ "plutosdr_source",
    /* Description:     */ "PlutoSDR Tezuka source module for SDR++",
    /* Author:          */ "Ryzerth/F5OEO",
    /* Version:         */ 0, 3, 0,
    /* Max instances    */ 1
};

ConfigManager config;

const std::vector<const char*> deviceWhiteList = {
    "PLUTO",
    "ANTSDR",
    "LIBRESDR",
    "AD9361",
    "FISH"
};

class PlutoSDRSourceModule : public ModuleManager::Instance {
public:
    PlutoSDRSourceModule(std::string name) {
        this->name = name;

        // Define valid samplerates
        for (int sr = 2500000; sr <= 61440000; sr += 500000) {
            if (sr == 39500000) samplerates.define(39300000, "39.3MHz", 39300000.0);
            samplerates.define(sr, getBandwdithScaled(sr), sr);
        }
        samplerates.define(61440000, getBandwdithScaled(61440000.0), 61440000.0);

        // Define valid bandwidths
        bandwidths.define(0, "Auto", 0);
        for (int bw = 1000000.0; bw <= 52000000; bw += 500000) {
            bandwidths.define(bw, getBandwdithScaled(bw), bw);
        }

        // Define gain modes
        gainModes.define("manual", "Manual", "manual");
        gainModes.define("fast_attack", "Fast Attack", "fast_attack");
        gainModes.define("slow_attack", "Slow Attack", "slow_attack");
        gainModes.define("hybrid", "Hybrid", "hybrid");


        rfinputselect.define("rx1", "Rx1", "rx1");
        rfinputselect.define("rx2", "Rx2", "rx2");

        iqmodeselect.define("cs16", "CS16", "cs16");
        iqmodeselect.define("cs8", "CS8", "cs8");
        iqmodeselect.define("cs12", "CS12 (framed)", "cs12");

        // Enumerate devices
        refresh();

        // Select device
        config.acquire();
        devDesc = config.conf["device"];
        config.release();
        select(devDesc);

        // Register source
        handler.ctx = this;
        handler.selectHandler = menuSelected;
        handler.deselectHandler = menuDeselected;
        handler.menuHandler = menuHandler;
        handler.startHandler = start;
        handler.stopHandler = stop;
        handler.tuneHandler = tune;
        handler.stream = &stream;
        sigpath::sourceManager.registerSource("PlutoSDR", &handler);
    }

    ~PlutoSDRSourceModule() {
        stop(this);
        sigpath::sourceManager.unregisterSource("PlutoSDR");
    }

    void postInit() {}

    void enable() {
        enabled = true;
    }

    void disable() {
        enabled = true;
    }

    bool isEnabled() {
        return enabled;
    }

private:
    std::string getBandwdithScaled(double bw) {
        char buf[1024];
        if (bw >= 1000000.0) {
            sprintf(buf, "%.1lfMHz", bw / 1000000.0);
        }
        else if (bw >= 1000.0) {
            sprintf(buf, "%.1lfKHz", bw / 1000.0);
        }
        else {
            sprintf(buf, "%.1lfHz", bw);
        }
        return std::string(buf);
    }

    void refresh() {
        // Clear device list
        devices.clear();

        // Create scan context
        iio_scan_context* sctx = iio_create_scan_context("usb:ip", 0);
        if (!sctx) {
            flog::error("Failed get scan context");
            return;
        }

        // Create parsing regexes
        std::regex backendRgx(".+(?=:)", std::regex::ECMAScript);
        std::regex modelRgx("\\(.+(?=\\),)", std::regex::ECMAScript);
        std::regex serialRgx("serial=[^ ]+", std::regex::ECMAScript);

        // Enumerate devices
        iio_context_info** ctxInfoList;
        ssize_t count = iio_scan_context_get_info_list(sctx, &ctxInfoList);
        if (count < 0) {
            iio_scan_context_destroy(sctx);
            flog::error("Failed to enumerate contexts");
            return;
        }
        for (ssize_t i = 0; i < count; i++) {
            iio_context_info* info = ctxInfoList[i];
            std::string desc = iio_context_info_get_description(info);
            std::string duri = iio_context_info_get_uri(info);

            // Compute an upper case version of the desc for device detection
            std::string upperDesc;
            upperDesc.reserve(desc.size());
            for (char c : desc) { upperDesc += std::toupper(static_cast<unsigned char>(c)); }

            // If the device is not a plutosdr, don't include it
            bool isPluto = false;
            for (const auto type : deviceWhiteList) {
                if (upperDesc.find(type) != std::string::npos) {
                    isPluto = true;
                    break;
                }
            }
            if (!isPluto) {
                flog::warn("Ignored IIO device: [{}] {}", duri, desc);
                continue;
            }

            // Extract the backend
            std::string backend = "unknown";
            std::smatch backendMatch;
            if (std::regex_search(duri, backendMatch, backendRgx)) {
                backend = backendMatch[0];
            }

            // Extract the model
            std::string model = "Unknown";
            std::smatch modelMatch;
            if (std::regex_search(desc, modelMatch, modelRgx)) {
                model = modelMatch[0];
                int parenthPos = model.find('(');
                if (parenthPos != std::string::npos) {
                    model = model.substr(parenthPos + 1);
                }
            }

            // Extract the serial
            std::string serial = "unknown";
            std::smatch serialMatch;
            if (std::regex_search(desc, serialMatch, serialRgx)) {
                serial = serialMatch[0].str().substr(7);
            }

            // Construct the device name
            // std::string devName = '(' + backend + ") " + model + " [" + serial + ']';
            std::string devName = desc;
            if (devices.keyExists(desc) || devices.nameExists(devName) || devices.valueExists(duri)) { continue; }
            // Save device
            devices.define(desc, devName, duri);
        }
        iio_context_info_list_free(ctxInfoList);

        // Destroy scan context
        iio_scan_context_destroy(sctx);

#ifdef __ANDROID__
        // On Android, a default IP entry must be made (TODO: This is not ideal since the IP cannot be changed)
        const char* androidURI = "ip:192.168.2.1";
        const char* androidName = "Default (192.168.2.1)";
        devices.define(androidName, androidName, androidURI);
#endif
    }

    void select(const std::string& desc) {
        // If no device is available, give up
        if (devices.empty()) {
            devId = 0;
            uri.clear();
            devDesc.clear();
            return;
        }

        // If the device is not available, select the first one
        if (!devices.keyExists(desc)) {
            return select(devices.key(0));
        }
        devId = devices.keyId(desc);

        // Update URI
        devDesc = desc;
        uri = devices.value(devices.keyId(desc));

        // TODO: Enumerate capabilities

        // Load defaults
        samplerate = 4000000;
        bandwidth = 0;
        gmId = 0;
        gain = -1.0f;
        rfId = 0;
        iqmodeId = 0;
        deepBuffers = true;

        // Load device config
        config.acquire();
        if (config.conf["devices"][devDesc].contains("samplerate")) {
            samplerate = config.conf["devices"][devDesc]["samplerate"];
        }
        if (config.conf["devices"][devDesc].contains("bandwidth")) {
            bandwidth = config.conf["devices"][devDesc]["bandwidth"];
        }
        if (config.conf["devices"][devDesc].contains("gainMode")) {
            // Select given gain mode or default if invalid
            std::string gm = config.conf["devices"][devDesc]["gainMode"];
            if (gainModes.keyExists(gm)) {
                gmId = gainModes.keyId(gm);
            }
            else {
                gmId = 0;
            }
        }
        if (config.conf["devices"][devDesc].contains("gain")) {
            gain = config.conf["devices"][devDesc]["gain"];
            gain = std::clamp<int>(gain, -1.0f, 73.0f);
        }

        auto& saved = config.conf["devices"][devDesc];
        if (saved.is_object()) {
            auto rf = saved.value("rfinput", saved.value("rfselect", std::string("rx1")));
            deepBuffers = saved.value("kernelBuffers", 16) != 8;
            auto iq = saved.value("iqmode", std::string("cs16"));
            if (rfinputselect.keyExists(rf)) rfId = rfinputselect.keyId(rf);
            if (iqmodeselect.keyExists(iq)) iqmodeId = iqmodeselect.keyId(iq);
        }
        config.release();

        // Update samplerate ID
        if (samplerates.keyExists(samplerate)) {
            srId = samplerates.keyId(samplerate);
        }
        else {
            srId = 0;
            samplerate = samplerates.value(srId);
        }

        // Update bandwidth ID
        if (bandwidths.keyExists(bandwidth)) {
            bwId = bandwidths.keyId(bandwidth);
        }
        else {
            bwId = 0;
            bandwidth = bandwidths.value(bwId);
        }
    }

    static void menuSelected(void* ctx) {
        PlutoSDRSourceModule* _this = (PlutoSDRSourceModule*)ctx;
        core::setInputSampleRate(_this->samplerate);
        flog::info("PlutoSDRSourceModule '{0}': Menu Select!", _this->name);
    }

    static void menuDeselected(void* ctx) {
        PlutoSDRSourceModule* _this = (PlutoSDRSourceModule*)ctx;
        flog::info("PlutoSDRSourceModule '{0}': Menu Deselect!", _this->name);
    }

    static void start(void* ctx) {
        PlutoSDRSourceModule* _this = (PlutoSDRSourceModule*)ctx;
        if (_this->running) { return; }

        // If no device is selected, give up
        if (_this->devDesc.empty() || _this->uri.empty()) { return; }

        // Open context
        _this->ctx = iio_create_context_from_uri(_this->uri.c_str());
        if (_this->ctx == NULL) {
            flog::error("Could not open pluto ({})", _this->uri);
            return;
        }

        // Get phy and device handle
        _this->phy = iio_context_find_device(_this->ctx, "ad9361-phy");
        if (_this->phy == NULL) {
            flog::error("Could not connect to pluto phy");
            iio_context_destroy(_this->ctx);
            return;
        }
        _this->dev = iio_context_find_device(_this->ctx, "cf-ad9361-lpc");
        if (_this->dev == NULL) {
            flog::error("Could not connect to pluto dev");
            iio_context_destroy(_this->ctx);
            return;
        }

        // In single-channel mode the selected RF port still feeds DMA lanes 0/1.
        long long mode = 0;
        iio_device_debug_attr_read_longlong(_this->phy, "adi,2rx-2tx-mode-enable", &mode);
        _this->secondChannel = mode == 1 && _this->rfId == 1;
        if (mode == 0) {
            uint32_t val = 0;
            if (iio_device_reg_read(_this->phy, 0x03, &val) == 0) {
                val = (val & 0x3F) | ((_this->rfId + 1) << 6);
                iio_device_reg_write(_this->phy, 0x03, val);
                iio_device_debug_attr_write_longlong(_this->phy, "adi,1rx-1tx-mode-use-rx-num", _this->rfId + 1);
            }
        }
        _this->rxChan = iio_device_find_channel(_this->phy, _this->secondChannel ? "voltage1" : "voltage0", false);
        _this->rxLO = iio_device_find_channel(_this->phy, "altvoltage0", true);

        if (!_this->rxChan || !_this->rxLO) {
            flog::error("PlutoSDR: missing RF input or LO");
            iio_context_destroy(_this->ctx);
            _this->ctx = nullptr;
            return;
        }

        // Enable RX LO and disable TX
        iio_channel_attr_write_bool(iio_device_find_channel(_this->phy, "altvoltage1", true), "powerdown", true);
        iio_channel_attr_write_bool(_this->rxLO, "powerdown", false);

        // Configure RX channel
        iio_channel_attr_write(_this->rxChan, "rf_port_select", "A_BALANCED");
        iio_channel_attr_write_longlong(_this->rxLO, "frequency", round(_this->freq));                              // Freq
        if (iio_channel_attr_write_longlong(_this->rxChan, "sampling_frequency", _this->samplerate) < 0) {
            flog::error("PlutoSDR: rejected sample rate {}", _this->samplerate);
            iio_context_destroy(_this->ctx);
            _this->ctx = nullptr;
            return;
        }
        iio_channel_attr_write(_this->rxChan, "gain_control_mode", _this->gainModes.value(_this->gmId).c_str());    // Gain mode
        iio_channel_attr_write_double(_this->rxChan, "hardwaregain", _this->gain);                                  // Gain
        _this->setBandwidth(_this->bandwidth);

        // Start worker thread
        _this->kernelBuffers = -1;
        _this->peakRefillMs = 0;
        _this->failed = false;
        _this->locked = false;
        _this->rate = 0;
        _this->delivered = 0;
        _this->markers = _this->gaps = _this->overflows = 0;
        _this->beforeOpen = _this->baseline = _this->startupOverflow = _this->overflow = _this->overgain = -1;
        _this->running = true;
        _this->workerThread = std::thread(&PlutoSDRSourceModule::worker, _this);
        flog::info("PlutoSDRSourceModule '{0}': Start!", _this->name);
    }

    static void stop(void* ctx) {
        PlutoSDRSourceModule* _this = (PlutoSDRSourceModule*)ctx;
        if (!_this->running) { return; }

        // Stop worker thread
        _this->running = false;
        _this->stream.stopWriter();
        {
            std::lock_guard<std::mutex> guard(_this->bufferMutex);
            if (_this->activeBuffer) iio_buffer_cancel(_this->activeBuffer);
        }
        _this->workerThread.join();
        _this->stream.clearWriteStop();

        // Close device
        if (_this->ctx != NULL) {
            iio_context_destroy(_this->ctx);
            _this->ctx = NULL;
        }

        flog::info("PlutoSDRSourceModule '{0}': Stop!", _this->name);
    }

    static void tune(double freq, void* ctx) {
        PlutoSDRSourceModule* _this = (PlutoSDRSourceModule*)ctx;
        _this->freq = freq;
        if (_this->running) {
            // Tune device
            iio_channel_attr_write_longlong(_this->rxLO, "frequency", round(freq));
        }
        flog::info("PlutoSDRSourceModule '{0}': Tune: {1}!", _this->name, freq);
    }

    static void menuHandler(void* ctx) {
        PlutoSDRSourceModule* _this = (PlutoSDRSourceModule*)ctx;

        if (_this->running) { SmGui::BeginDisabled(); }
        SmGui::FillWidth();
        SmGui::ForceSync();
        if (SmGui::Combo("##plutosdr_dev_sel", &_this->devId, _this->devices.txt)) {
            _this->select(_this->devices.key(_this->devId));
            core::setInputSampleRate(_this->samplerate);
            config.acquire();
            config.conf["device"] = _this->devices.key(_this->devId);
            config.release(true);
        }

        if (SmGui::Combo(CONCAT("##_pluto_sr_", _this->name), &_this->srId, _this->samplerates.txt)) {
            _this->samplerate = _this->samplerates.value(_this->srId);
            core::setInputSampleRate(_this->samplerate);
            if (!_this->devDesc.empty()) {
                config.acquire();
                config.conf["devices"][_this->devDesc]["samplerate"] = _this->samplerate;
                config.release(true);
            }
        }

        // Refresh button
        SmGui::SameLine();
        SmGui::FillWidth();
        SmGui::ForceSync();
        if (SmGui::Button(CONCAT("Refresh##_pluto_refr_", _this->name))) {
            _this->refresh();
            _this->select(_this->devDesc);
            core::setInputSampleRate(_this->samplerate);
        }
        if (_this->running) { SmGui::EndDisabled(); }

        SmGui::LeftLabel("Bandwidth");
        SmGui::FillWidth();
        if (SmGui::Combo(CONCAT("##_pluto_bw_", _this->name), &_this->bwId, _this->bandwidths.txt)) {
            _this->bandwidth = _this->bandwidths.value(_this->bwId);
            if (_this->running) {
                _this->setBandwidth(_this->bandwidth);
            }
            if (!_this->devDesc.empty()) {
                config.acquire();
                config.conf["devices"][_this->devDesc]["bandwidth"] = _this->bandwidth;
                config.release(true);
            }
        }


        SmGui::LeftLabel("Gain Mode");
        SmGui::FillWidth();
        SmGui::ForceSync();
        if (SmGui::Combo(CONCAT("##_pluto_gainmode_select_", _this->name), &_this->gmId, _this->gainModes.txt)) {
            if (_this->running) {
                 
                iio_channel_attr_write(_this->rxChan, "gain_control_mode", _this->gainModes.value(_this->gmId).c_str());
            }
            if (!_this->devDesc.empty()) {
                config.acquire();
                config.conf["devices"][_this->devDesc]["gainMode"] = _this->gainModes.key(_this->gmId);
                config.release(true);
            }
        }

        SmGui::LeftLabel("Gain");
        if (_this->gmId) { SmGui::BeginDisabled(); }
        SmGui::FillWidth();
        if (SmGui::SliderFloatWithSteps(CONCAT("##_pluto_gain__", _this->name), &_this->gain, -1.0f, 73.0f, 1.0f, SmGui::FMT_STR_FLOAT_DB_NO_DECIMAL)) {
            if (_this->running) {

                iio_channel_attr_write_double(_this->rxChan, "hardwaregain", _this->gain);
            }
            if (!_this->devDesc.empty()) {
                config.acquire();
                config.conf["devices"][_this->devDesc]["gain"] = _this->gain;
                config.release(true);
            }
        }
        if (_this->gmId) { SmGui::EndDisabled(); }
        if (_this->running) {   SmGui::BeginDisabled(); }
        SmGui::LeftLabel("RF input");
        
        SmGui::FillWidth();
        SmGui::ForceSync();
        if (SmGui::Combo(CONCAT("##_pluto_rfinput_select_", _this->name), &_this->rfId, _this->rfinputselect.txt)) {
            
            if (!_this->devDesc.empty()) {
                config.acquire();
                config.conf["devices"][_this->devDesc]["rfinput"] = _this->rfinputselect.key(_this->rfId);
                // config.conf["devices"][_this->devDesc]["rfinputselect"] = _this->rfinputselect.key(_this->gmId);
                config.release(true);
            }
            
        }
        if (_this->running) { SmGui::EndDisabled(); }
        if (_this->running) { SmGui::BeginDisabled(); }
        SmGui::LeftLabel("IQ Mode");
        SmGui::FillWidth();
        SmGui::ForceSync();
        if (SmGui::Combo(CONCAT("##_pluto_iqmode_select_", _this->name), &_this->iqmodeId, _this->iqmodeselect.txt)) {
            if (!_this->devDesc.empty()) {
                config.acquire();
                config.conf["devices"][_this->devDesc]["iqmode"] = _this->iqmodeselect.key(_this->iqmodeId);

                config.release(true);
            }
        }
        if (SmGui::Checkbox(CONCAT("Request 16 IIO buffers##_pluto_deep_", _this->name), &_this->deepBuffers)
                && !_this->devDesc.empty()) {
            config.acquire();
            config.conf["devices"][_this->devDesc]["kernelBuffers"] = _this->deepBuffers ? 16 : 8;
            config.release(true);
        }
        if (_this->running) { SmGui::EndDisabled(); }
        if (!_this->running) return;
        if (_this->failed) {
            SmGui::Text("RX failed - stop and check the log");
            return;
        }
        char text[128];
        snprintf(text, sizeof(text), "Delivered %.2f MS/s | Stream overflows %u", _this->rate.load(), _this->overflows.load());
        SmGui::Text(text);
        if (_this->iqmodeId == 2) {
            snprintf(text, sizeof(text), "CS12 %s | Sync %u | Gaps %u", _this->locked ? "locked" : "waiting for sync",
                _this->markers.load(), _this->gaps.load());
            SmGui::Text(text);
        }
        const int buffers = _this->kernelBuffers;
        if (buffers >= 0) {
            snprintf(text, sizeof(text), "IIO buffers %s | Peak refill %.1f ms",
                buffers == 16 ? "16" : buffers == 8 ? "8" : "default", _this->peakRefillMs.load());
            SmGui::Text(text);
        }
        auto flag = [](int v) { return v < 0 ? "?" : v ? "1" : "0"; };
        snprintf(text, sizeof(text), "Overflow before open %s | After clear %s | After open %s",
            flag(_this->beforeOpen), flag(_this->baseline), flag(_this->startupOverflow));
        SmGui::Text(text);
        int status = _this->overflow, gain = _this->overgain;
        if (status < 0) SmGui::Text("Buffer: unknown");
        else SmGui::TextColored(status ? ImVec4(1,0,0,1) : ImVec4(0,1,0,1), status ? "Buffer: overflow" : "Buffer: nominal");
        if (gain < 0) SmGui::Text("Gain: unknown");
        else SmGui::TextColored(gain ? ImVec4(1,0,0,1) : ImVec4(0,1,0,1), gain ? "Gain: overdrive" : "Gain: OK");
    }

    void setBandwidth(int bw) {
        if (bw > 0) {
            iio_channel_attr_write_longlong(rxChan, "rf_bandwidth", bw);
        }
        else {
            iio_channel_attr_write_longlong(rxChan, "rf_bandwidth", std::min<int>(samplerate, 52000000));
        }
    }

    // Keep conversion and downstream DSP waits off the network refill thread.
    void consume(pluto::RxQueue& queue) {
        pluto::Cs12 decoder;
        const size_t width = iqmodeId == 0 ? 4 : iqmodeId == 1 ? 2 : 3;
        static_assert(STREAM_BUFFER_SIZE >= 65544);
        while (running) {
            const auto* block = queue.read();
            if (!block) break;
            for (size_t pos = 0; pos < block->bytes && running;) {
                size_t bytes = std::min(block->bytes - pos, width * 65536);
                const auto* src = block->data.data() + pos;
                size_t count = bytes / width;
                if (iqmodeId == 0) {
                    volk_16i_s32f_convert_32f((float*)stream.writeBuf, (const int16_t*)src, 2048.0f, count * 2);
                }
                else if (iqmodeId == 1) {
                    volk_8i_s32f_convert_32f((float*)stream.writeBuf, (const int8_t*)src, 128.0f, count * 2);
                }
                else {
                    count = decoder.decode(src, bytes, stream.writeBuf);
                    locked = decoder.locked;
                    markers = decoder.markers;
                    gaps = decoder.discontinuities;
                }
                pos += bytes;
                if (count && !stream.swap((int)count)) {
                    queue.close();
                    return;
                }
                delivered += count;
            }
            queue.release();
        }
        queue.close(); // wake a producer blocked on a full queue during Stop
    }

    static constexpr uint32_t dmaStatus = 0x80000088;
    static constexpr uint32_t overflowBit = 4;

    int readOverflow() {
        uint32_t value = 0;
        if (iio_device_reg_read(dev, dmaStatus, &value) != 0) return -1;
        return (value & overflowBit) != 0;
    }

    iio_buffer* openRxBuffer(size_t words) {
        // Establish a fresh baseline for every attempt, including the 8-slot retry.
        int before = readOverflow();
        int cleared = before;
        if (before != 0) {
            cleared = iio_device_reg_write(dev, dmaStatus, overflowBit) == 0 ? readOverflow() : -1;
        }
        beforeOpen = before;
        baseline = cleared;
        clearPending = cleared != 0;
        auto* buffer = iio_device_create_buffer(dev, words, false);
        if (buffer) sampleOverflow(true);
        return buffer;
    }

    void sampleOverflow(bool startup) {
        int set = readOverflow();
        if (set < 0) {
            overflow = -1;
            return;
        }
        if (startup) startupOverflow = set;
        else {
            overflow = set;
            if (set && !clearPending) ++overflows;
        }
        clearPending = set && iio_device_reg_write(dev, dmaStatus, overflowBit) != 0;
        if (clearPending) overflow = -1;
    }

    void pollStatus() {
        sampleOverflow(false);
        uint32_t value = 0;
        if (iio_device_reg_read(phy, secondChannel ? 0x5F : 0x5E, &value) == 0) overgain = value & 1;
        else overgain = -1;
    }

    void worker() {
        using Clock = std::chrono::steady_clock;
        auto* i = iio_device_find_channel(dev, secondChannel ? "voltage2" : "voltage0", false);
        auto* q = iio_device_find_channel(dev, secondChannel ? "voltage3" : "voltage1", false);
        if (!i || !q) {
            failed = true;
            flog::error("PlutoSDR: missing RX scan channels");
            return;
        }
        // Tezuka mux: I+Q = CS16, I only = CS8, Q only = framed CS12.
        if (iqmodeId != 2) iio_channel_enable(i);
        else iio_channel_disable(i);
        if (iqmodeId != 1) iio_channel_enable(q);
        else iio_channel_disable(q);
        size_t step = iqmodeId == 0 ? 4 : 2;
        size_t words = std::min<size_t>(1048576, samplerate / 20);
        size_t capacity = words * step;
        pluto::RxQueue queue(capacity);
        // Some backends accept the count but fail allocation on open.
        iio_buffer* buffer = nullptr;
        if (deepBuffers && iio_device_set_kernel_buffers_count(dev, 16) == 0) {
            buffer = openRxBuffer(words);
            if (buffer) kernelBuffers = 16;
        }
        if (!buffer) {
            if (deepBuffers) flog::warn("PlutoSDR: 16 IIO buffers unavailable, retrying with 8");
            kernelBuffers = iio_device_set_kernel_buffers_count(dev, 8) == 0 ? 8 : 0;
            buffer = openRxBuffer(words);
        }
        if (!buffer || iio_buffer_step(buffer) != (ptrdiff_t)step) {
            failed = true;
            flog::error("PlutoSDR: cannot create buffer with requested scan mask");
            if (buffer) iio_buffer_destroy(buffer);
            iio_channel_disable(i);
            iio_channel_disable(q);
            return;
        }

        flog::info("PlutoSDR kernel_buffers={} block_bytes={} decoder={}", kernelBuffers.load(),
            capacity, iqmodeId != 2 ? "VOLK" : pluto::Cs12::supportsAvx2() ? "AVX2" : "scalar");
        flog::info("PlutoSDR startup pre_open={} baseline={} overflow={} clear_pending={}",
            beforeOpen.load(), baseline.load(), startupOverflow.load(), (int)clearPending.load());
        {
            std::lock_guard<std::mutex> guard(bufferMutex);
            activeBuffer = buffer;
        }
        std::thread consumer(&PlutoSDRSourceModule::consume, this, std::ref(queue));
        // Keep synchronous control transactions out of the refill path. The
        // mutex protects only the timer and statistics, never an IIO operation.
        std::mutex statusMutex;
        std::condition_variable statusWake;
        bool done = false;
        double peakPollMs = 0;
        std::thread statusThread([&] {
            std::unique_lock<std::mutex> lock(statusMutex);
            while (!statusWake.wait_for(lock, std::chrono::milliseconds(500), [&] { return done; })) {
                lock.unlock();
                auto begin = Clock::now();
                pollStatus();
                double ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
                lock.lock();
                peakPollMs = std::max(peakPollMs, ms);
            }
        });
        uint64_t bytes = 0, shorts = 0, previous = 0;
        unsigned refills = 0, slow = 0;
        double sumMs = 0, maxMs = 0;
        const double budgetMs = 1000.0 * capacity / (samplerate * (iqmodeId == 2 ? 3.0 : step));
        auto startTime = Clock::now(), report = startTime;
        while (running) {
            auto* slot = queue.acquire();
            if (!slot || !running) break;
            auto begin = Clock::now();
            auto n = iio_buffer_refill(buffer);
            double ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
            sumMs += ms;
            maxMs = std::max(maxMs, ms);
            ++refills;
            if (ms > 2 * budgetMs) ++slow;
            if (!running) break;
            if (n <= 0 || (size_t)n > capacity || n % step != 0 || iio_buffer_step(buffer) != (ptrdiff_t)step) {
                failed = true;
                flog::error("PlutoSDR: invalid refill length {}", (int64_t)n);
                break;
            }
            if ((size_t)n != capacity) ++shorts;
            std::memcpy(slot->data.data(), iio_buffer_start(buffer), n);
            queue.publish(n);
            bytes += n;
            auto now = Clock::now();
            double seconds = std::chrono::duration<double>(now - report).count();
            if (seconds >= 1.0) {
                uint64_t total = delivered.load();
                rate = (total - previous) / (seconds * 1e6);
                previous = total;
                report = now;
                double pollMs;
                {
                    std::lock_guard<std::mutex> guard(statusMutex);
                    pollMs = peakPollMs;
                    peakPollMs = 0;
                }
                peakRefillMs = maxMs;
                char line[512];
                snprintf(line, sizeof(line), "PlutoRX %s target=%d elapsed=%.6f bytes=%llu delivered=%llu MS/s=%.3f short=%llu waits=%llu overflow=%u sync=%u gaps=%u startup=%d clear_pending=%d "
                    "buffers=%d refills=%u avg_ms=%.3f peak_ms=%.3f slow=%u poll_ms=%.3f pre_open=%d baseline=%d",
                    iqmodeselect.key(iqmodeId).c_str(), samplerate, std::chrono::duration<double>(now - startTime).count(),
                    (unsigned long long)bytes, (unsigned long long)total, rate.load(), (unsigned long long)shorts,
                    (unsigned long long)queue.waits, overflows.load(), markers.load(), gaps.load(), startupOverflow.load(), (int)clearPending.load(),
                    kernelBuffers.load(), refills, sumMs / refills, maxMs, slow, pollMs, beforeOpen.load(), baseline.load());
                refills = slow = 0;
                sumMs = maxMs = 0;
                flog::info("{}", line);
            }
        }
        queue.close();
        {
            std::lock_guard<std::mutex> guard(statusMutex);
            done = true;
        }
        statusWake.notify_one();
        statusThread.join();
        consumer.join();
        {
            std::lock_guard<std::mutex> guard(bufferMutex);
            activeBuffer = nullptr;
        }
        iio_buffer_destroy(buffer);
        iio_channel_disable(i);
        iio_channel_disable(q);
    }

    std::string name;
    bool enabled = true;
    dsp::stream<dsp::complex_t> stream;
    SourceManager::SourceHandler handler;
    std::thread workerThread;
    iio_context* ctx = NULL;
    iio_device* phy = NULL;
    iio_device* dev = NULL;
    iio_channel* rxLO = NULL;
    iio_channel* rxChan = NULL;
    std::atomic<bool> running{false}, failed{false}, locked{false};
    std::atomic<unsigned> overflows{0}, markers{0}, gaps{0};
    std::atomic<uint64_t> delivered{0};
    std::atomic<double> rate{0};
    std::mutex bufferMutex;
    iio_buffer* activeBuffer = nullptr;
    bool secondChannel = false;

    std::string devDesc = "";
    std::string uri = "";

    double freq = 0;
    int samplerate = 4000000;
    int bandwidth = 0;
    float gain = -1;

    int devId = 0;
    int srId = 0;
    int bwId = 0;
    int gmId = 0;
    int rfId = 0;
    int iqmodeId = 0;
    bool deepBuffers = true;
    std::atomic<int> kernelBuffers{-1};
    std::atomic<double> peakRefillMs{0};
    std::atomic<bool> clearPending{false};
    std::atomic<int> beforeOpen{-1}, baseline{-1};
    std::atomic<int> startupOverflow{-1};
    std::atomic<int> overflow{-1}, overgain{-1};

    OptionList<std::string, std::string> devices;
    OptionList<int, double> samplerates;
    OptionList<int, double> bandwidths;
    OptionList<std::string, std::string> gainModes;
    OptionList<std::string, std::string> rfinputselect;
    OptionList<std::string, std::string> iqmodeselect;
};

MOD_EXPORT void _INIT_() {
    json defConf = {};
    defConf["device"] = "";
    defConf["devices"] = {};
    config.setPath(core::args["root"].s() + "/plutosdr_source_config.json");
    config.load(defConf);
    config.enableAutoSave();

    // Reset the configuration if the old format is still used
    config.acquire();
    if (!config.conf.contains("device") || !config.conf.contains("devices")) {
        config.conf = defConf;
        config.release(true);
    }
    else {
        config.release();
    }
}

MOD_EXPORT ModuleManager::Instance* _CREATE_INSTANCE_(std::string name) {
    return new PlutoSDRSourceModule(name);
}

MOD_EXPORT void _DELETE_INSTANCE_(ModuleManager::Instance* instance) {
    delete (PlutoSDRSourceModule*)instance;
}

MOD_EXPORT void _END_() {
    config.disableAutoSave();
    config.save();
}
