#include <imgui.h>
#include <module.h>
#include <gui/gui.h>
#include <signal_path/signal_path.h>
#include <signal_path/sink.h>
#include <dsp/sink/null_sink.h>
#include <dsp/sink/handler_sink.h>
#include "playback_fifo.h"
#include <utils/flog.h>
#include <RtAudio.h>
#include <config.h>
#include <core.h>

#define CONCAT(a, b) ((std::string(a) + b).c_str())

SDRPP_MOD_INFO{
    /* Name:            */ "audio_sink",
    /* Description:     */ "Audio sink module for SDR++",
    /* Author:          */ "Ryzerth",
    /* Version:         */ 0, 1, 1,
    /* Max instances    */ 1
};

ConfigManager config;

class AudioSink : SinkManager::Sink {
public:
    AudioSink(SinkManager::Stream* stream, std::string streamName) {
        _stream = stream;
        _streamName = streamName;
        ns.init(_stream->sinkOut);
        writer.init(_stream->sinkOut, [](dsp::stereo_t* frames, int count, void* ctx) {
            auto* self = static_cast<AudioSink*>(ctx);
            self->fifo.push(frames, count);
            unsigned played = self->fifo.framesPlayed();
            if (played - self->lastReport >= self->reportInterval) {
                self->lastReport = played;
                flog::info("Audio playback: {} frames, {} starvation events", played, self->fifo.starvations());
            }
        }, this);

#if RTAUDIO_VERSION_MAJOR >= 6
        audio.setErrorCallback(&errorCallback);
#endif

        bool created = false;
        config.acquire();
        if (!config.conf.contains(_streamName)) {
            created = true;
            config.conf[_streamName]["device"] = "";
            config.conf[_streamName]["devices"] = json({});
        }
        selectedDevName = config.conf[_streamName]["device"];
        config.release(created);

        // Refresh available devices which also selects from the device name
        refresh();
    }

    ~AudioSink() {
        // Stop the sink
        stop();
    }

    void refresh() {
        // Clear the current list
        devList.clear();
        deviceIds.clear();
        txtDevList.clear();

        RtAudio::DeviceInfo info;
#if RTAUDIO_VERSION_MAJOR >= 6
        for (int i : audio.getDeviceIds()) {
#else
        int count = audio.getDeviceCount();
        for (int i = 0; i < count; i++) {
#endif
            try {
                info = audio.getDeviceInfo(i);
#if !defined(RTAUDIO_VERSION_MAJOR) || RTAUDIO_VERSION_MAJOR < 6
                if (!info.probed) { continue; }
#endif
                if (info.outputChannels == 0) { continue; }
                if (info.isDefaultOutput) { defaultDevId = devList.size(); }
                devList.push_back(info);
                deviceIds.push_back(i);
                txtDevList += info.name;
                txtDevList += '\0';
            }
            catch (const std::exception& e) {
                flog::error("AudioSinkModule Error getting audio device ({}) info: {}", i, e.what());
            }
        }

        // Reselect the device using its name
        selectByName(selectedDevName);
    }

    void start() {
        if (running) { return; }
        running = doStart();
    }

    void stop() {
        if (!running) { return; }
        doStop();
        running = false;
    }

    void selectFirst() {
        selectById(defaultDevId);
    }

    void selectByName(std::string name) {
        for (int i = 0; i < devList.size(); i++) {
            if (devList[i].name == name) {
                selectById(i);
                return;
            }
        }
        selectFirst();
    }

    void selectById(int id) {
        // If no devices are available, give up
        if (devList.empty()) {
            selectedDevName = "";
            devId = -1;
            return;
        }

        devId = id;
        bool created = false;
        config.acquire();
        selectedDevName = devList[id].name;
        if (!config.conf[_streamName]["devices"].contains(selectedDevName)) {
            created = true;
            config.conf[_streamName]["devices"][selectedDevName] = devList[id].preferredSampleRate;
        }
        sampleRate = config.conf[_streamName]["devices"][selectedDevName];
        config.release(created);

        sampleRates = devList[id].sampleRates;
        sampleRatesTxt = "";
        char buf[256];
        bool found = false;
        unsigned int defaultId = 0;
        unsigned int defaultSr = devList[id].preferredSampleRate;
        for (int i = 0; i < sampleRates.size(); i++) {
            if (sampleRates[i] == sampleRate) {
                found = true;
                srId = i;
            }
            if (sampleRates[i] == defaultSr) {
                defaultId = i;
            }
            sprintf(buf, "%d", sampleRates[i]);
            sampleRatesTxt += buf;
            sampleRatesTxt += '\0';
        }
        if (!found) {
            sampleRate = defaultSr;
            srId = defaultId;
        }

        _stream->setSampleRate(sampleRate);

        if (running) { doStop(); }
        if (running) { running = doStart(); }
    }

    void menuHandler() {
        float menuWidth = ImGui::GetContentRegionAvail().x;

        ImGui::SetNextItemWidth(menuWidth);
        if (ImGui::Combo(("##_audio_sink_dev_" + _streamName).c_str(), &devId, txtDevList.c_str())) {
            selectById(devId);

            if (!selectedDevName.empty()) {
                config.acquire();
                config.conf[_streamName]["device"] = selectedDevName;
                config.release(true);
            }
        }

        if (ImGui::Button(CONCAT("Refresh##_audio_sink_refresh_", _streamName), ImVec2(menuWidth, 0))) {
            refresh();
        }

        ImGui::SetNextItemWidth(menuWidth);
        if (ImGui::Combo(("##_audio_sink_sr_" + _streamName).c_str(), &srId, sampleRatesTxt.c_str())) {
            sampleRate = sampleRates[srId];
            _stream->setSampleRate(sampleRate);
            if (running) {
                doStop();
                running = doStart();
            }
            if (!selectedDevName.empty()) {
                config.acquire();
                config.conf[_streamName]["devices"][selectedDevName] = sampleRate;
                config.release(true);
            }
        }
    }

#if RTAUDIO_VERSION_MAJOR >= 6
    static void errorCallback(RtAudioErrorType type, const std::string& errorText) {
        switch (type) {
        case RtAudioErrorType::RTAUDIO_NO_ERROR:
            return;
        case RtAudioErrorType::RTAUDIO_WARNING:
        case RtAudioErrorType::RTAUDIO_NO_DEVICES_FOUND:
        case RtAudioErrorType::RTAUDIO_DEVICE_DISCONNECT:
            flog::warn("AudioSinkModule Warning: {} ({})", errorText, (int)type);
            break;
        default:
            throw std::runtime_error(errorText);
        }
    }
#endif

private:
    bool doStart() {
        // If no device is selected, just start the null sink
        if (devId < 0) {
            ns.start();
            return true;
        }

        // Configure the stream
        RtAudio::StreamParameters parameters;
        parameters.deviceId = deviceIds[devId];
        parameters.nChannels = 2;
        unsigned int bufferFrames = sampleRate / 60;
        RtAudio::StreamOptions opts;
        opts.numberOfBuffers = 4;
        opts.streamName = _streamName;

        // Start the stream
        try {
            audio.openStream(&parameters, NULL, RTAUDIO_FLOAT32, sampleRate, &bufferFrames, &callback, this, &opts);
            if (!audio.isStreamOpen()) return false;
            lastReport = 0;
            reportInterval = 5 * sampleRate;
            fifo.reset(sampleRate, bufferFrames);
            audio.startStream();
            if (!audio.isStreamRunning()) {
                audio.closeStream();
                return false;
            }
            writer.start();
        }
        catch (const std::exception& e) {
            if (audio.isStreamOpen()) audio.closeStream();
            flog::error("Could not open audio device {0}", e.what());
            return false;
        }

        flog::info("RtAudio stream open");
        return true;
    }

    void doStop() {
        ns.stop();
        fifo.stop();
        writer.stop();
        if (audio.isStreamRunning()) audio.stopStream();
        if (audio.isStreamOpen()) {
            audio.closeStream();
            flog::info("Audio playback starvation events: {}", fifo.starvations());
        }
    }

    static int callback(void* output, void*, unsigned int frames, double, RtAudioStreamStatus, void* ctx) {
        static_cast<AudioSink*>(ctx)->fifo.render(static_cast<dsp::stereo_t*>(output), frames);
        return 0;
    }

    SinkManager::Stream* _stream;
    unsigned lastReport = 0, reportInterval = 0;
    PlaybackFifo<dsp::stereo_t> fifo;
    dsp::sink::Handler<dsp::stereo_t> writer;
    dsp::sink::Null<dsp::stereo_t> ns;

    std::string selectedDevName;
    std::string _streamName;

    int srId = 0;
    int devCount;
    int devId = -1;
    bool running = false;

    unsigned int defaultDevId = 0;

    std::vector<RtAudio::DeviceInfo> devList;
    std::vector<unsigned int> deviceIds;
    std::string txtDevList;

    std::vector<unsigned int> sampleRates;
    std::string sampleRatesTxt;
    unsigned int sampleRate = 48000;

    RtAudio audio;
};

class AudioSinkModule : public ModuleManager::Instance {
public:
    AudioSinkModule(std::string name) {
        this->name = name;
        provider.create = create_sink;
        provider.ctx = this;

        sigpath::sinkManager.registerSinkProvider("Audio", provider);
    }

    ~AudioSinkModule() {
        // Unregister sink, this will automatically stop and delete all instances of the audio sink
        sigpath::sinkManager.unregisterSinkProvider("Audio");
    }

    void postInit() {}

    void enable() {
        enabled = true;
    }

    void disable() {
        enabled = false;
    }

    bool isEnabled() {
        return enabled;
    }

private:
    static SinkManager::Sink* create_sink(SinkManager::Stream* stream, std::string streamName, void* ctx) {
        return (SinkManager::Sink*)(new AudioSink(stream, streamName));
    }

    std::string name;
    bool enabled = true;
    SinkManager::SinkProvider provider;
};

MOD_EXPORT void _INIT_() {
    json def = json({});
    config.setPath(core::args["root"].s() + "/audio_sink_config.json");
    config.load(def);
    config.enableAutoSave();
}

MOD_EXPORT void* _CREATE_INSTANCE_(std::string name) {
    AudioSinkModule* instance = new AudioSinkModule(name);
    return instance;
}

MOD_EXPORT void _DELETE_INSTANCE_(void* instance) {
    delete (AudioSinkModule*)instance;
}

MOD_EXPORT void _END_() {
    config.disableAutoSave();
    config.save();
}
