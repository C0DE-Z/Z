#include "audioengine.h"
#include "audiosource.h"
#include <portaudio.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>
#include <sys/qos.h>
#endif
#include <QDebug>
#include <QtGlobal>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

int paCallback(const void*, void* outputBuffer, unsigned long framesPerBuffer,
               const PaStreamCallbackTimeInfo*, PaStreamCallbackFlags, void*) {
    AudioEngine::instance().processAudio(static_cast<float*>(outputBuffer), framesPerBuffer);
    return paContinue;
}

int64_t steadyNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string hostApiName(PaHostApiIndex index) {
    const PaHostApiInfo* info = Pa_GetHostApiInfo(index);
    return info && info->name ? info->name : "";
}

// Windows exposes every device through several host APIs. WASAPI (shared
// mode, at the device's own rate) gives ~10-30 ms latency where MME adds
// ~200 ms; other platforms use their default host API.
PaHostApiIndex preferredHostApi() {
#ifdef _WIN32
    const PaHostApiIndex wasapi = Pa_HostApiTypeIdToHostApiIndex(paWASAPI);
    if (wasapi >= 0) {
        const PaHostApiInfo* info = Pa_GetHostApiInfo(wasapi);
        if (info && info->defaultOutputDevice != paNoDevice) return wasapi;
    }
#endif
    return Pa_GetDefaultHostApi();
}

} // namespace

bool AudioEngine::init() {
    if (isInitialized.load(std::memory_order_acquire)) return true;
    const PaError err = Pa_Initialize();
    if (err != paNoError) {
        std::lock_guard<std::mutex> lock(streamMutex);
        lastError = std::string("Audio system unavailable: ") + Pa_GetErrorText(err);
        qWarning() << "[Audio]" << QString::fromStdString(lastError);
        return false;
    }
    mutedOutput = qEnvironmentVariableIntValue("Z_AUDIO_MUTED") != 0;
    isInitialized.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(streamMutex);
        openStreamLocked(requestedDevice);
    }
    mixerRunning.store(true, std::memory_order_release);
    mixerThread = std::thread([this] { mixerLoop(); });
    return true;
}

void AudioEngine::shutdown() {
    if (!isInitialized.load(std::memory_order_acquire)) return;
    activePlayback.store(false, std::memory_order_release);
    mixerRunning.store(false, std::memory_order_release);
    wake.notify_all();
    if (mixerThread.joinable()) mixerThread.join();
    {
        std::lock_guard<std::mutex> lock(streamMutex);
        closeStreamLocked();
    }
    Pa_Terminate();
    isInitialized.store(false, std::memory_order_release);
}

void AudioEngine::closeStreamLocked() {
    if (!paStream) return;
    PaStream* stream = static_cast<PaStream*>(paStream);
    Pa_AbortStream(stream);
    Pa_CloseStream(stream);
    paStream = nullptr;
    openDeviceName.clear();
    openHostApi.clear();
}

bool AudioEngine::openStreamLocked(const std::string& deviceName) {
    closeStreamLocked();
    lastError.clear();

    PaDeviceIndex device = paNoDevice;
    if (!deviceName.empty()) {
        for (PaDeviceIndex i = 0; i < Pa_GetDeviceCount(); ++i) {
            const PaDeviceInfo* info = Pa_GetDeviceInfo(i);
            if (info && info->maxOutputChannels > 0 && info->name && deviceName == info->name &&
                info->hostApi == preferredHostApi()) {
                device = i;
                break;
            }
        }
        if (device == paNoDevice) {
            qWarning() << "[Audio] Output device" << QString::fromStdString(deviceName) << "not found; using the default device";
        }
    }
    std::vector<PaDeviceIndex> candidates;
    if (device != paNoDevice) candidates.push_back(device);
    if (const PaHostApiInfo* host = Pa_GetHostApiInfo(preferredHostApi()); host && host->defaultOutputDevice != paNoDevice) {
        candidates.push_back(host->defaultOutputDevice);
    }
    if (Pa_GetDefaultOutputDevice() != paNoDevice) candidates.push_back(Pa_GetDefaultOutputDevice());

    std::string failures;
    for (PaDeviceIndex candidate : candidates) {
        const PaDeviceInfo* info = Pa_GetDeviceInfo(candidate);
        if (!info || info->maxOutputChannels <= 0) continue;
        PaStreamParameters params{};
        params.device = candidate;
        params.channelCount = std::min(2, info->maxOutputChannels);
        params.sampleFormat = paFloat32;
        // Shared-mode WASAPI needs the device's own mixing rate; using the
        // device default rate also avoids an OS resampler elsewhere.
        const double rate = info->defaultSampleRate > 0.0 ? info->defaultSampleRate : 48000.0;
        params.suggestedLatency = std::max(info->defaultLowOutputLatency, 0.02);
        params.hostApiSpecificStreamInfo = nullptr;
        PaStream* stream = nullptr;
        PaError err = Pa_OpenStream(&stream, nullptr, &params, rate, paFramesPerBufferUnspecified, paNoFlag, paCallback, nullptr);
        if (err == paNoError) err = Pa_StartStream(stream);
        if (err != paNoError) {
            if (stream) Pa_CloseStream(stream);
            failures += std::string(info->name ? info->name : "?") + ": " + Pa_GetErrorText(err) + "; ";
            continue;
        }
        paStream = stream;
        sampleRate.store(static_cast<int>(std::lround(rate)), std::memory_order_release);
        outputChannels.store(params.channelCount, std::memory_order_release);
        double latency = params.suggestedLatency;
        if (const PaStreamInfo* streamInfo = Pa_GetStreamInfo(stream)) {
            latency = streamInfo->outputLatency;
            sampleRate.store(static_cast<int>(std::lround(streamInfo->sampleRate)), std::memory_order_release);
        }
        outputLatency.store(std::clamp(latency, 0.0, 0.5), std::memory_order_release);
        openDeviceName = info->name ? info->name : "";
        openHostApi = hostApiName(info->hostApi);
        lastCallbackNs.store(steadyNowNs(), std::memory_order_release);
        qInfo().noquote() << "[Audio] Output:" << QString::fromStdString(openDeviceName)
                          << "(" + QString::fromStdString(openHostApi) + ")"
                          << sampleRate.load() << "Hz," << params.channelCount << "ch, latency"
                          << QString::number(outputLatency.load() * 1000.0, 'f', 1) << "ms";
        return true;
    }
    lastError = candidates.empty() ? "No audio output device is available."
                                   : "Could not open an audio output device (" + failures + ")";
    qWarning() << "[Audio]" << QString::fromStdString(lastError);
    return false;
}

std::vector<AudioEngine::DeviceInfo> AudioEngine::outputDevices() {
    std::vector<DeviceInfo> devices;
    if (!isInitialized.load(std::memory_order_acquire)) return devices;
    std::lock_guard<std::mutex> lock(streamMutex);
    const PaHostApiIndex host = preferredHostApi();
    const PaHostApiInfo* hostInfo = Pa_GetHostApiInfo(host);
    for (PaDeviceIndex i = 0; i < Pa_GetDeviceCount(); ++i) {
        const PaDeviceInfo* info = Pa_GetDeviceInfo(i);
        if (!info || info->maxOutputChannels <= 0 || info->hostApi != host) continue;
        DeviceInfo device;
        device.index = i;
        device.name = info->name ? info->name : "";
        device.hostApi = hostApiName(info->hostApi);
        device.maxOutputChannels = info->maxOutputChannels;
        device.defaultSampleRate = info->defaultSampleRate;
        device.isDefault = hostInfo && hostInfo->defaultOutputDevice == i;
        devices.push_back(std::move(device));
    }
    return devices;
}

bool AudioEngine::setOutputDevice(const std::string& deviceName) {
    if (!isInitialized.load(std::memory_order_acquire)) {
        requestedDevice = deviceName;
        return false;
    }
    // Read the position before the stream (and possibly the rate) changes.
    const double position = getPlayheadTime();
    bool ok = false;
    {
        std::lock_guard<std::mutex> lock(streamMutex);
        requestedDevice = deviceName;
        ok = openStreamLocked(deviceName) && (deviceName.empty() || openDeviceName == deviceName);
    }
    // The device rate may have changed: restart production at the playhead.
    seekTime.store(position, std::memory_order_release);
    generation.fetch_add(1, std::memory_order_acq_rel);
    wake.notify_all();
    return ok;
}

std::string AudioEngine::outputDeviceName() const {
    std::lock_guard<std::mutex> lock(streamMutex);
    return openDeviceName;
}

AudioEngine::Status AudioEngine::status() const {
    Status s;
    s.initialized = isInitialized.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lock(streamMutex);
        s.streamOpen = paStream != nullptr;
        s.deviceName = openDeviceName;
        s.hostApi = openHostApi;
        s.error = s.initialized ? lastError : (lastError.empty() ? "Audio system not initialized." : lastError);
    }
    s.sampleRate = sampleRate.load(std::memory_order_acquire);
    s.channels = outputChannels.load(std::memory_order_acquire);
    s.outputLatency = outputLatency.load(std::memory_order_acquire);
    s.underruns = underruns.load(std::memory_order_relaxed);
    s.callbacks = callbacks.load(std::memory_order_relaxed);
    s.deviceRecoveries = deviceRecoveries.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(timelineMutex);
        s.segmentCount = static_cast<int>(timeline->size());
    }
    s.unreadableSources = unreadableSources.load(std::memory_order_relaxed);
    s.recentPeak = recentPeak.load(std::memory_order_relaxed);
    s.audibleCallbacks = audibleCallbacks.load(std::memory_order_relaxed);
    return s;
}

bool AudioEngine::start() {
    if (!isInitialized.load(std::memory_order_acquire)) return false;
    // The mixer has already pre-rolled audio for the current position while
    // paused, so the device can play it on its next callback.
    activePlayback.store(true, std::memory_order_release);
    wake.notify_all();
    std::lock_guard<std::mutex> lock(streamMutex);
    return paStream != nullptr;
}

void AudioEngine::stop() {
    // Freeze the clock at the audible position so a resume continues there.
    const double position = getPlayheadTime();
    activePlayback.store(false, std::memory_order_release);
    seekTime.store(position, std::memory_order_release);
    generation.fetch_add(1, std::memory_order_acq_rel);
    wake.notify_all();
}

void AudioEngine::setPlayheadTime(double time) {
    time = std::max(0.0, time);
    // Re-setting the same position (UI refreshes) keeps the pre-rolled audio.
    if (std::abs(seekTime.load(std::memory_order_acquire) - time) < 1e-7 &&
        !activePlayback.load(std::memory_order_acquire)) {
        return;
    }
    seekTime.store(time, std::memory_order_release);
    generation.fetch_add(1, std::memory_order_acq_rel);
    wake.notify_all();
}

double AudioEngine::getPlayheadTime() const {
    const double floor = seekTime.load(std::memory_order_acquire);
    if (!activePlayback.load(std::memory_order_acquire)) return floor;
    // Only trust the callback clock once it is playing this generation's audio.
    if (callbackGeneration.load(std::memory_order_acquire) != generation.load(std::memory_order_acquire) ||
        !callbackSawAudio.load(std::memory_order_acquire)) {
        return floor;
    }
    const int rate = std::max(1, sampleRate.load(std::memory_order_acquire));
    const double atCallback = static_cast<double>(callbackTimelineFrame.load(std::memory_order_acquire)) / rate;
    const double since = (steadyNowNs() - callbackSteadyNs.load(std::memory_order_acquire)) / 1.0e9;
    // If callbacks stop (device lost), stop advancing after 250 ms so the
    // caller's stall detection takes over.
    const double audible = atCallback - outputLatency.load(std::memory_order_acquire) + std::clamp(since, 0.0, 0.25);
    return std::max(floor, audible);
}

double AudioEngine::getOutputLatency() const {
    return outputLatency.load(std::memory_order_acquire);
}

void AudioEngine::setTimeline(std::vector<AudioTimelineSegment> segments, bool flush) {
    std::stable_sort(segments.begin(), segments.end(), [](const AudioTimelineSegment& a, const AudioTimelineSegment& b) {
        return a.timelineStart < b.timelineStart;
    });
    auto snapshot = std::make_shared<const std::vector<AudioTimelineSegment>>(std::move(segments));
    {
        std::lock_guard<std::mutex> lock(timelineMutex);
        timeline = std::move(snapshot);
    }
    timelineVersion.fetch_add(1, std::memory_order_acq_rel);
    if (flush) {
        if (activePlayback.load(std::memory_order_acquire)) {
            // Playing: keep the next ~43 ms, re-render the rest (no gap).
            softFlush.store(true, std::memory_order_release);
        } else {
            // Paused: restart the pre-roll at the playhead.
            seekTime.store(getPlayheadTime(), std::memory_order_release);
            generation.fetch_add(1, std::memory_order_acq_rel);
        }
    }
    wake.notify_all();
}

void AudioEngine::setBuses(AudioBusConfig buses) {
    auto snapshot = std::make_shared<const AudioBusConfig>(std::move(buses));
    {
        std::lock_guard<std::mutex> lock(timelineMutex);
        busConfig = std::move(snapshot);
    }
    timelineVersion.fetch_add(1, std::memory_order_acq_rel);
    if (activePlayback.load(std::memory_order_acquire)) {
        softFlush.store(true, std::memory_order_release);
    } else {
        seekTime.store(getPlayheadTime(), std::memory_order_release);
        generation.fetch_add(1, std::memory_order_acq_rel);
    }
    wake.notify_all();
}

void AudioEngine::setMasterGain(float gain) {
    if (!std::isfinite(gain)) return;
    masterGainValue.store(std::clamp(gain, 0.0f, 4.0f), std::memory_order_relaxed);
}

AudioEngine::Meters AudioEngine::takeMeters() {
    Meters meters;
    for (int t = 0; t < kMeterTracks; ++t) {
        meters.track[static_cast<size_t>(t)] = meterTrack[static_cast<size_t>(t)].exchange(0.0f, std::memory_order_relaxed);
    }
    meters.master[0] = meterMaster[0].exchange(0.0f, std::memory_order_relaxed);
    meters.master[1] = meterMaster[1].exchange(0.0f, std::memory_order_relaxed);
    meters.clipped = meterClipped.exchange(false, std::memory_order_relaxed);
    return meters;
}

void AudioEngine::setOutputCapture(int maxFrames) {
    // Stop the callback writing, then (re)size while it can't touch the buffer.
    captureEnabled.store(false, std::memory_order_seq_cst);
    while (captureBusy.load(std::memory_order_seq_cst)) std::this_thread::yield();
    maxFrames = std::max(0, maxFrames);
    captureBuffer.assign(static_cast<size_t>(maxFrames) * 2, 0.0f);
    captureMax = maxFrames;
    captureFrames.store(0, std::memory_order_release);
    if (maxFrames > 0) captureEnabled.store(true, std::memory_order_seq_cst);
}

std::vector<float> AudioEngine::takeOutputCapture() {
    captureEnabled.store(false, std::memory_order_seq_cst);
    while (captureBusy.load(std::memory_order_seq_cst)) std::this_thread::yield();
    const int frames = std::min(captureFrames.load(std::memory_order_acquire), captureMax);
    std::vector<float> captured(captureBuffer.begin(), captureBuffer.begin() + static_cast<std::ptrdiff_t>(frames) * 2);
    captureFrames.store(0, std::memory_order_release);
    return captured;
}

void AudioEngine::mixerLoop() {
    // The mixer feeds a real-time stream: let it preempt ordinary work (UI,
    // decoding, background analysis) so a busy machine doesn't starve it.
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    AudioMixer mixer(sampleRate.load(std::memory_order_acquire));
    uint32_t producerGeneration = 0;
    int64_t produceFrame = 0;
    uint64_t seenTimelineVersion = ~0ULL;
    std::shared_ptr<const std::vector<AudioTimelineSegment>> segments =
        std::make_shared<const std::vector<AudioTimelineSegment>>();
    std::shared_ptr<const AudioBusConfig> buses = std::make_shared<const AudioBusConfig>();
    auto lastPrune = std::chrono::steady_clock::now();
    auto lastWatchdog = std::chrono::steady_clock::now();

    while (mixerRunning.load(std::memory_order_acquire)) {
        const int rate = sampleRate.load(std::memory_order_acquire);
        if (mixer.rate() != rate) {
            mixer.setRate(rate);
            producerGeneration = 0; // restart at the playhead in the new rate's frames
        }

        const auto now = std::chrono::steady_clock::now();
        // Device watchdog: an open stream whose callback stopped for 2 s
        // (device unplugged / driver reset) is reopened on the default device.
        if (now - lastWatchdog > std::chrono::milliseconds(500)) {
            lastWatchdog = now;
            const double silentFor = (steadyNowNs() - lastCallbackNs.load(std::memory_order_acquire)) / 1.0e9;
            std::unique_lock<std::mutex> lock(streamMutex);
            bool reopen = false;
            if (paStream) {
                const PaError active = Pa_IsStreamActive(static_cast<PaStream*>(paStream));
                reopen = active != 1 || silentFor > 2.0;
            } else {
                reopen = silentFor > 5.0; // retry a missing device every few seconds
                if (reopen) lastCallbackNs.store(steadyNowNs(), std::memory_order_release);
            }
            if (reopen) {
                qWarning() << "[Audio] Output device stopped responding; reopening";
                const double position = getPlayheadTime();
                const bool hadStream = paStream != nullptr;
                // Re-scan devices (hot-plugged hardware) by restarting PortAudio.
                closeStreamLocked();
                Pa_Terminate();
                Pa_Initialize();
                if (openStreamLocked(requestedDevice) && hadStream) deviceRecoveries.fetch_add(1);
                lock.unlock();
                // Resume where playback was, not at the last seek.
                seekTime.store(position, std::memory_order_release);
                generation.fetch_add(1, std::memory_order_acq_rel);
                continue;
            }
        }

        if (!activePlayback.load(std::memory_order_acquire) && now - lastPrune > std::chrono::seconds(5)) {
            lastPrune = now;
            mixer.prune(*segments);
        }

        const uint32_t gen = generation.load(std::memory_order_acquire);
        if (gen != producerGeneration) {
            // Seek, start or stop: render from the new position.
            producerGeneration = gen;
            produceFrame = static_cast<int64_t>(std::llround(seekTime.load(std::memory_order_acquire) * mixer.rate()));
            softFlush.store(false, std::memory_order_relaxed);
        } else if (softFlush.load(std::memory_order_relaxed) && softFlush.exchange(false, std::memory_order_acq_rel)) {
            // The timeline changed while playing. Keep the blocks the device is
            // about to play (at least one callback plus margin, ~43 ms) and
            // re-render everything queued after them with the new timeline.
            // Only the consumer advances ringRead; rewinding ringWrite is safe
            // as long as the consumer cannot be inside the rewound blocks, which
            // is re-checked after the store (the thread may be preempted).
            const uint64_t read = ringRead.load(std::memory_order_acquire);
            const uint64_t write = ringWrite.load(std::memory_order_relaxed);
            const int callbackLength = std::max(1, callbackFrames.load(std::memory_order_relaxed));
            const uint64_t perCallback = static_cast<uint64_t>((callbackLength + kBlockFrames - 1) / kBlockFrames + 1);
            const uint64_t keep = read + std::max<uint64_t>(static_cast<uint64_t>(kSoftFlushBlocks), perCallback + 4);
            if (static_cast<int64_t>(write - keep) > 0) {
                const Block& last = ring[(keep - 1) % kRingBlocks];
                if (last.generation.load(std::memory_order_relaxed) == producerGeneration) {
                    const int64_t resume = last.timelineFrame.load(std::memory_order_relaxed) + kBlockFrames;
                    ringWrite.store(keep, std::memory_order_release);
                    const uint64_t readNow = ringRead.load(std::memory_order_acquire);
                    if (readNow + perCallback < keep) {
                        produceFrame = resume;
                    } else {
                        // The device caught up meanwhile: keep everything queued
                        // (the edit is then heard after it, ~340 ms).
                        ringWrite.store(write, std::memory_order_release);
                    }
                }
            }
        }

        const uint64_t version = timelineVersion.load(std::memory_order_acquire);
        if (version != seenTimelineVersion) {
            seenTimelineVersion = version;
            std::shared_ptr<const AudioBusConfig> latestBuses;
            {
                std::lock_guard<std::mutex> lock(timelineMutex);
                segments = timeline;
                latestBuses = busConfig;
            }
            if (latestBuses != buses) {
                buses = std::move(latestBuses);
                mixer.setBuses(*buses);
            }
        }

        const uint64_t write = ringWrite.load(std::memory_order_relaxed);
        const uint64_t read = ringRead.load(std::memory_order_acquire);
        if (static_cast<int64_t>(write - read) >= kRingBlocks) {
            // Full. While paused this is the pre-roll for the playhead; stale
            // blocks are dropped by the callback, so wait briefly for that.
            const bool playing = activePlayback.load(std::memory_order_acquire);
            const bool headStale = ring[read % kRingBlocks].generation.load(std::memory_order_relaxed) != gen;
            std::unique_lock<std::mutex> lock(wakeMutex);
            wake.wait_for(lock, std::chrono::milliseconds(playing || headStale ? 3 : 30));
            continue;
        }
        Block& block = ring[write % kRingBlocks];
        mixer.prefetch(*segments, produceFrame, 3.0);
        // The master gain is applied in the callback, so fader moves are heard
        // at once; blocks carry the pre-master mix.
        mixer.render(*segments, produceFrame, kBlockFrames, 1.0f, block.samples.data(), &block.meters);
        block.timelineFrame.store(produceFrame, std::memory_order_relaxed);
        block.generation.store(gen, std::memory_order_relaxed);
        produceFrame += kBlockFrames;
        ringWrite.store(write + 1, std::memory_order_release);
        unreadableSources.store(mixer.failedCount(), std::memory_order_relaxed);
    }
}

void AudioEngine::publishLevels(double bass, double mid, double high) {
    const auto smooth = [](std::atomic<float>& value, double target) {
        const float current = value.load(std::memory_order_relaxed);
        value.store(current * 0.8f + std::clamp(static_cast<float>(target), 0.0f, 1.0f) * 0.2f, std::memory_order_relaxed);
    };
    smooth(bassValue, bass);
    smooth(midValue, mid);
    smooth(highValue, high);
}

namespace {

// Lock-free "max" for meters the UI drains with exchange(0).
void raisePeak(std::atomic<float>& meter, float value) {
    float current = meter.load(std::memory_order_relaxed);
    while (value > current && !meter.compare_exchange_weak(current, value, std::memory_order_relaxed)) {
    }
}

} // namespace

void AudioEngine::publishBlockMeters(const MixMeters& meters) {
    for (size_t t = 0; t < meters.track.size(); ++t) {
        if (meters.track[t] > 0.0f) raisePeak(meterTrack[t], meters.track[t]);
    }
}

int AudioEngine::startGateFrames(int frames) {
    return std::min(2 * frames + kBlockFrames, kRingBlocks * kBlockFrames / 2);
}

void AudioEngine::processChunk(float* out, int frames, int offset, uint32_t gen, bool playing, int64_t nowNs,
                               CallbackStats& stats) {
    std::fill(out, out + static_cast<size_t>(frames) * 2, 0.0f);
    const int rate = std::max(8000, sampleRate.load(std::memory_order_relaxed));
    // De-click ramps: 2.5 ms, shortened to fit very small buffers.
    const int fade = std::min(frames, std::clamp(rate / 400, 16, kMaxDeclickFrames));
    uint64_t read = ringRead.load(std::memory_order_relaxed);
    const uint64_t write = ringWrite.load(std::memory_order_acquire);
    if (static_cast<int64_t>(write - read) > kRingBlocks) {
        read = write; // cannot happen with a single producer; recover rather than replay garbage
        blockReadOffset = 0;
    }

    // `write` may briefly be behind `read` while the mixer rewinds a soft
    // flush: signed differences treat that as an empty ring.
    const auto hasBlock = [&](uint64_t index) { return static_cast<int64_t>(write - index) > 0; };
    const auto generationAt = [&](uint64_t index) {
        return ring[index % kRingBlocks].generation.load(std::memory_order_relaxed);
    };
    // Copies up to `count` frames of generation `g` from the head of the ring.
    const auto pull = [&](float* dst, int count, uint32_t g) {
        int copied = 0;
        while (copied < count && hasBlock(read) && generationAt(read) == g) {
            const Block& block = ring[read % kRingBlocks];
            if (blockReadOffset == 0) publishBlockMeters(block.meters);
            const int take = std::min(kBlockFrames - blockReadOffset, count - copied);
            std::memcpy(dst + static_cast<size_t>(copied) * 2, block.samples.data() + static_cast<size_t>(blockReadOffset) * 2,
                        static_cast<size_t>(take) * 2 * sizeof(float));
            blockReadOffset += take;
            copied += take;
            if (blockReadOffset >= kBlockFrames) {
                blockReadOffset = 0;
                ++read;
            }
        }
        return copied;
    };
    // Drops blocks of other generations at the head (seeks, stops).
    const auto discardStale = [&](uint32_t g) {
        while (hasBlock(read) && generationAt(read) != g) {
            ++read;
            blockReadOffset = 0;
        }
    };
    // Frames of generation `g` queued behind any stale blocks (cursor unchanged).
    const auto queuedOf = [&](uint32_t g, int enough) {
        uint64_t index = read;
        int partial = blockReadOffset;
        while (hasBlock(index) && generationAt(index) != g) {
            ++index;
            partial = 0;
        }
        int64_t total = 0;
        while (total < enough && hasBlock(index) && generationAt(index) == g) {
            total += kBlockFrames - partial;
            partial = 0;
            ++index;
        }
        return total;
    };
    const auto headFrame = [&]() {
        return ring[read % kRingBlocks].timelineFrame.load(std::memory_order_relaxed) + blockReadOffset;
    };
    const auto setClock = [&]() {
        if (stats.clockSet) return;
        callbackTimelineFrame.store(headFrame() - offset, std::memory_order_release);
        callbackSteadyNs.store(nowNs, std::memory_order_release);
        callbackGeneration.store(gen, std::memory_order_release);
        callbackSawAudio.store(true, std::memory_order_release);
        stats.clockSet = true;
    };
    // Ramps samples [from, from + n) of `out` from `hold` (or the samples
    // themselves when `real`) down to silence.
    const auto rampDown = [&](int from, int n, int real, float holdLeft, float holdRight) {
        for (int i = 0; i < n; ++i) {
            const float w = 1.0f - (static_cast<float>(i) + 0.5f) / static_cast<float>(n);
            float* frame = out + static_cast<size_t>(from + i) * 2;
            if (i >= real) {
                frame[0] = holdLeft;
                frame[1] = holdRight;
            }
            frame[0] *= w;
            frame[1] *= w;
        }
    };

    if (playing && gen == playingGeneration) {
        // Continuing playback.
        if (hasBlock(read) && generationAt(read) == gen) setClock();
        const int got = pull(out, frames, gen);
        if (got < frames) {
            // Starved: ramp the cut instead of dropping to zero, and restart only
            // once a whole buffer is queued again (never on a partial block).
            stats.starved = true;
            const float holdLeft = got > 0 ? out[static_cast<size_t>(got - 1) * 2] : lastOut[0];
            const float holdRight = got > 0 ? out[static_cast<size_t>(got - 1) * 2 + 1] : lastOut[1];
            rampDown(got, std::min(fade, frames - got), 0, holdLeft, holdRight);
            playingGeneration = 0;
        }
    } else if (playing && queuedOf(gen, startGateFrames(frames)) >= startGateFrames(frames)) {
        // Start gate passed (play, seek, or recovery after starvation): two
        // whole buffers plus a block of this generation are queued, so the
        // stream never starts on a partial block or one hiccup away from
        // starving. Crossfade from what was playing (its real continuation
        // when queued, else its last sample) to it.
        float* old = declickTail.data();
        int tail = 0;
        if (playingGeneration != 0) tail = pull(old, fade, playingGeneration);
        const float holdLeft = tail > 0 ? old[static_cast<size_t>(tail - 1) * 2] : lastOut[0];
        const float holdRight = tail > 0 ? old[static_cast<size_t>(tail - 1) * 2 + 1] : lastOut[1];
        for (int i = tail; i < fade; ++i) {
            old[static_cast<size_t>(i) * 2] = holdLeft;
            old[static_cast<size_t>(i) * 2 + 1] = holdRight;
        }
        discardStale(gen);
        setClock();
        pull(out, frames, gen);
        for (int i = 0; i < fade; ++i) {
            const float w = (static_cast<float>(i) + 0.5f) / static_cast<float>(fade);
            float* frame = out + static_cast<size_t>(i) * 2;
            frame[0] = frame[0] * w + old[static_cast<size_t>(i) * 2] * (1.0f - w);
            frame[1] = frame[1] * w + old[static_cast<size_t>(i) * 2 + 1] * (1.0f - w);
        }
        playingGeneration = gen;
    } else {
        // Paused, or this position's audio is not queued yet: fade out what was
        // playing, then keep only the current generation (the pre-roll).
        int tail = 0;
        if (playingGeneration != 0) tail = pull(out, fade, playingGeneration);
        const float holdLeft = tail > 0 ? out[static_cast<size_t>(tail - 1) * 2] : lastOut[0];
        const float holdRight = tail > 0 ? out[static_cast<size_t>(tail - 1) * 2 + 1] : lastOut[1];
        if (tail > 0 || holdLeft != 0.0f || holdRight != 0.0f) rampDown(0, fade, tail, holdLeft, holdRight);
        discardStale(gen);
        playingGeneration = 0;
        if (playing && !stats.clockSet && callbackGeneration.load(std::memory_order_relaxed) == gen &&
            callbackSawAudio.load(std::memory_order_relaxed)) {
            // Waiting after an underrun: hold the clock where the audio stopped
            // so video waits instead of running ahead and jumping back.
            if (hasBlock(read)) callbackTimelineFrame.store(headFrame() - offset, std::memory_order_release);
            callbackSteadyNs.store(nowNs, std::memory_order_release);
        }
    }
    ringRead.store(read, std::memory_order_release);
    lastOut[0] = out[static_cast<size_t>(frames - 1) * 2];
    lastOut[1] = out[static_cast<size_t>(frames - 1) * 2 + 1];
}

void AudioEngine::processAudio(float* outputBuffer, unsigned long framesPerBuffer) {
    if (!outputBuffer) return;
    const int channels = std::clamp(outputChannels.load(std::memory_order_relaxed), 1, 2);
    callbacks.fetch_add(1, std::memory_order_relaxed);
    const int64_t nowNs = steadyNowNs();
    lastCallbackNs.store(nowNs, std::memory_order_relaxed);
    callbackFrames.store(static_cast<int>(std::min<unsigned long>(framesPerBuffer, 1UL << 20)), std::memory_order_relaxed);
    const uint32_t gen = generation.load(std::memory_order_acquire);
    const bool playing = activePlayback.load(std::memory_order_acquire);

    CallbackStats stats;
    double levelSum = 0.0;
    float peak = 0.0f;
    unsigned long done = 0;
    while (done < framesPerBuffer) {
        const int frames = static_cast<int>(std::min<unsigned long>(framesPerBuffer - done, kMaxChunkFrames));
        float* mix = callbackMix.get();
        processChunk(mix, frames, static_cast<int>(done), gen, playing, nowNs, stats);

        // Master gain, ramped across the chunk so fader moves never click.
        const float target = masterGainValue.load(std::memory_order_relaxed);
        const float from = appliedMasterGain;
        float peakLeft = 0.0f;
        float peakRight = 0.0f;
        for (int i = 0; i < frames; ++i) {
            const float g = from + (target - from) * (static_cast<float>(i + 1) / static_cast<float>(frames));
            float& left = mix[static_cast<size_t>(i) * 2];
            float& right = mix[static_cast<size_t>(i) * 2 + 1];
            left *= g;
            right *= g;
            levelSum += std::abs(left + right) * 0.5;
            peakLeft = std::max(peakLeft, std::abs(left));
            peakRight = std::max(peakRight, std::abs(right));
        }
        appliedMasterGain = target;
        raisePeak(meterMaster[0], peakLeft);
        raisePeak(meterMaster[1], peakRight);
        if (peakLeft >= 1.0f || peakRight >= 1.0f) meterClipped.store(true, std::memory_order_relaxed);
        peak = std::max(peak, std::max(peakLeft, peakRight));

        // Test capture tap: exactly what goes to the device (before test muting).
        if (captureEnabled.load(std::memory_order_acquire)) {
            captureBusy.store(true, std::memory_order_seq_cst);
            if (captureEnabled.load(std::memory_order_seq_cst)) {
                const int position = captureFrames.load(std::memory_order_relaxed);
                const int count = std::max(0, std::min(frames, captureMax - position));
                if (count > 0) {
                    std::memcpy(captureBuffer.data() + static_cast<size_t>(position) * 2, mix, static_cast<size_t>(count) * 2 * sizeof(float));
                    captureFrames.store(position + count, std::memory_order_release);
                }
            }
            captureBusy.store(false, std::memory_order_seq_cst);
        }

        float* dst = outputBuffer + done * static_cast<unsigned long>(channels);
        if (channels == 2) {
            std::memcpy(dst, mix, static_cast<size_t>(frames) * 2 * sizeof(float));
        } else {
            for (int i = 0; i < frames; ++i) {
                dst[i] = 0.5f * (mix[static_cast<size_t>(i) * 2] + mix[static_cast<size_t>(i) * 2 + 1]);
            }
        }
        done += static_cast<unsigned long>(frames);
    }

    // Genuine underruns only: audio of this generation was flowing and ran out
    // (waiting at the start gate after a seek or play is not an underrun).
    if (playing && stats.starved) underruns.fetch_add(1, std::memory_order_relaxed);
    if (!stats.clockSet && callbackGeneration.load(std::memory_order_relaxed) != gen) {
        callbackSawAudio.store(false, std::memory_order_release);
    }
    recentPeak.store(std::max(peak, recentPeak.load(std::memory_order_relaxed) * 0.95f), std::memory_order_relaxed);
    if (peak > 1e-4f) audibleCallbacks.fetch_add(1, std::memory_order_relaxed);
    if (mutedOutput) std::memset(outputBuffer, 0, framesPerBuffer * static_cast<unsigned long>(channels) * sizeof(float));

    if (playing && framesPerBuffer > 0) {
        const double level = levelSum / static_cast<double>(framesPerBuffer);
        publishLevels(level * 1.5 * 12.0, level * 8.0, level * 0.8 * 20.0);
    } else {
        bassValue.store(bassValue.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
        midValue.store(midValue.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
        highValue.store(highValue.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
    }
}

void AudioEngine::renderOffline(const std::vector<AudioTimelineSegment>& segments, int rate,
                                double startSeconds, int frames, std::vector<float>& out, float masterGain,
                                const AudioBusConfig* buses) {
    std::vector<AudioTimelineSegment> sorted = segments;
    std::stable_sort(sorted.begin(), sorted.end(), [](const AudioTimelineSegment& a, const AudioTimelineSegment& b) {
        return a.timelineStart < b.timelineStart;
    });
    AudioMixer mixer(rate);
    if (buses) mixer.setBuses(*buses);
    out.assign(static_cast<size_t>(std::max(0, frames)) * 2, 0.0f);
    int64_t position = static_cast<int64_t>(std::llround(startSeconds * mixer.rate()));
    for (int done = 0; done < frames; done += kBlockFrames) {
        const int count = std::min(kBlockFrames, frames - done);
        mixer.render(sorted, position, count, masterGain, out.data() + static_cast<size_t>(done) * 2);
        position += count;
    }
}
