#include "audioengine.h"
#include "audiosource.h"
#include <portaudio.h>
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

// Per-clip decoding state, owned by the mixer thread.
struct AudioEngine::Mixer {
    struct Source {
        std::unique_ptr<AudioSourceReader> reader;
        bool failed = false;
        std::chrono::steady_clock::time_point lastUsed;
    };
    int rate = 48000;
    std::map<std::string, Source> sources; // by clip id
    std::vector<float> scratch;
    int failedCount = 0;

    AudioSourceReader* readerFor(const AudioTimelineSegment& segment) {
        Source& source = sources[segment.clipId];
        source.lastUsed = std::chrono::steady_clock::now();
        if (source.failed) return nullptr;
        if (!source.reader) {
            source.reader = std::make_unique<AudioSourceReader>();
            if (!source.reader->open(segment.filePath, rate)) {
                // Video-only media is normal; anything else is worth a log line.
                if (source.reader->error() != "no audio stream") {
                    qWarning() << "[Audio] Cannot play audio of" << QString::fromStdString(segment.filePath)
                               << ":" << QString::fromStdString(source.reader->error());
                    ++failedCount;
                }
                source.failed = true;
                source.reader.reset();
                return nullptr;
            }
        }
        return source.reader.get();
    }

    // Mixes timeline frames [startFrame, startFrame + frames) into out (stereo).
    void render(const std::vector<AudioTimelineSegment>& segments, int64_t startFrame, int frames, float* out) {
        std::fill(out, out + frames * 2, 0.0f);
        const double blockStart = static_cast<double>(startFrame) / rate;
        const double blockEnd = static_cast<double>(startFrame + frames) / rate;
        if (scratch.size() < static_cast<size_t>(frames) * 2) scratch.resize(static_cast<size_t>(frames) * 2);
        for (const AudioTimelineSegment& segment : segments) {
            if (segment.timelineStart >= blockEnd) break; // sorted by start
            const double segmentEnd = segment.timelineStart + segment.duration;
            if (segmentEnd <= blockStart) continue;
            const int64_t segStartFrame = static_cast<int64_t>(std::llround(segment.timelineStart * rate));
            const int64_t segEndFrame = static_cast<int64_t>(std::llround(segmentEnd * rate));
            const int64_t from = std::max(startFrame, segStartFrame);
            const int64_t to = std::min(startFrame + frames, segEndFrame);
            if (to <= from) continue;
            AudioSourceReader* reader = readerFor(segment);
            if (!reader) continue;
            const int64_t sourceFrame = static_cast<int64_t>(std::llround(segment.sourceStart * rate)) + (from - segStartFrame);
            // Continue reading if the reader is already there; otherwise seek.
            if (std::llabs(reader->positionFrames() - sourceFrame) > 1) {
                reader->seek(static_cast<double>(sourceFrame) / rate);
            }
            const int count = static_cast<int>(to - from);
            reader->read(scratch.data(), count);
            float* dst = out + (from - startFrame) * 2;
            const float gain = segment.gain;
            if (segment.fadeIn > 1e-6 || segment.fadeOut > 1e-6) {
                const double t0 = static_cast<double>(from - segStartFrame) / rate;
                for (int i = 0; i < count; ++i) {
                    const float g = gain * static_cast<float>(segment.envelope(t0 + static_cast<double>(i) / rate));
                    dst[i * 2] += scratch[static_cast<size_t>(i) * 2] * g;
                    dst[i * 2 + 1] += scratch[static_cast<size_t>(i) * 2 + 1] * g;
                }
            } else {
                for (int i = 0; i < count * 2; ++i) dst[i] += scratch[static_cast<size_t>(i)] * gain;
            }
        }
    }

    // Opens and positions the readers of clips starting within `seconds`, so
    // their file open and seek never happen at the moment they must sound.
    void prefetch(const std::vector<AudioTimelineSegment>& segments, int64_t startFrame, double seconds) {
        const double now = static_cast<double>(startFrame) / rate;
        for (const AudioTimelineSegment& segment : segments) {
            if (segment.timelineStart > now + seconds) break;
            if (segment.timelineStart <= now) continue;
            const auto found = sources.find(segment.clipId);
            if (found != sources.end()) continue;
            if (AudioSourceReader* reader = readerFor(segment)) reader->seek(segment.sourceStart);
            return; // one per block keeps each block's work small
        }
    }

    // Drops readers unused for a while, and forgets failures so a relinked
    // or newly available file is retried.
    void prune(const std::vector<AudioTimelineSegment>& segments) {
        const auto now = std::chrono::steady_clock::now();
        for (auto it = sources.begin(); it != sources.end();) {
            const bool inTimeline = std::any_of(segments.begin(), segments.end(), [&](const AudioTimelineSegment& s) {
                return s.clipId == it->first;
            });
            if (!inTimeline || now - it->second.lastUsed > std::chrono::seconds(30)) it = sources.erase(it);
            else ++it;
        }
    }
};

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
    bool ok = false;
    {
        std::lock_guard<std::mutex> lock(streamMutex);
        requestedDevice = deviceName;
        ok = openStreamLocked(deviceName) && (deviceName.empty() || openDeviceName == deviceName);
    }
    // The device rate may have changed: restart production at the playhead.
    setPlayheadTime(getPlayheadTime());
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
        // Re-render queued (or pre-rolled) audio from the audible position.
        seekTime.store(getPlayheadTime(), std::memory_order_release);
        generation.fetch_add(1, std::memory_order_acq_rel);
    }
    wake.notify_all();
}

void AudioEngine::mixerLoop() {
    Mixer mixer;
    uint32_t producerGeneration = 0;
    int64_t produceFrame = 0;
    uint64_t seenTimelineVersion = ~0ULL;
    std::shared_ptr<const std::vector<AudioTimelineSegment>> segments;
    auto lastPrune = std::chrono::steady_clock::now();
    auto lastWatchdog = std::chrono::steady_clock::now();

    while (mixerRunning.load(std::memory_order_acquire)) {
        const int rate = sampleRate.load(std::memory_order_acquire);
        if (mixer.rate != rate) {
            mixer.sources.clear();
            mixer.rate = rate;
        }
        const uint64_t version = timelineVersion.load(std::memory_order_acquire);
        if (version != seenTimelineVersion) {
            seenTimelineVersion = version;
            std::lock_guard<std::mutex> lock(timelineMutex);
            segments = timeline;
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
                const bool hadStream = paStream != nullptr;
                // Re-scan devices (hot-plugged hardware) by restarting PortAudio.
                closeStreamLocked();
                Pa_Terminate();
                Pa_Initialize();
                if (openStreamLocked(requestedDevice) && hadStream) deviceRecoveries.fetch_add(1);
                lock.unlock();
                generation.fetch_add(1, std::memory_order_acq_rel);
                continue;
            }
        }

        // While paused the mixer keeps the ring filled for the current seek
        // position (pre-roll), so pressing play is audible on the next callback.
        if (!activePlayback.load(std::memory_order_acquire) && now - lastPrune > std::chrono::seconds(5) && segments) {
            lastPrune = now;
            mixer.prune(*segments);
        }

        const uint32_t gen = generation.load(std::memory_order_acquire);
        if (gen != producerGeneration) {
            producerGeneration = gen;
            produceFrame = static_cast<int64_t>(std::llround(seekTime.load(std::memory_order_acquire) * mixer.rate));
        }

        const uint64_t write = ringWrite.load(std::memory_order_relaxed);
        const uint64_t read = ringRead.load(std::memory_order_acquire);
        if (write - read >= static_cast<uint64_t>(kRingBlocks)) {
            if (!activePlayback.load(std::memory_order_acquire)) {
                // Paused with a full pre-roll: the callback doesn't consume, but
                // stale blocks of an older generation are dropped here.
                const Block& oldest = ring[read % kRingBlocks];
                if (oldest.generation != generation.load(std::memory_order_acquire)) {
                    uint64_t expected = read;
                    ringRead.compare_exchange_strong(expected, read + 1);
                    continue;
                }
            }
            std::unique_lock<std::mutex> lock(wakeMutex);
            wake.wait_for(lock, std::chrono::milliseconds(activePlayback.load(std::memory_order_acquire) ? 3 : 30));
            continue;
        }
        Block& block = ring[write % kRingBlocks];
        if (segments) mixer.prefetch(*segments, produceFrame, 3.0);
        mixer.render(segments ? *segments : std::vector<AudioTimelineSegment>{}, produceFrame, kBlockFrames, block.samples.data());
        block.generation = gen;
        block.timelineFrame = produceFrame;
        produceFrame += kBlockFrames;
        ringWrite.store(write + 1, std::memory_order_release);
        unreadableSources.store(mixer.failedCount, std::memory_order_relaxed);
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

void AudioEngine::processAudio(float* outputBuffer, unsigned long framesPerBuffer) {
    if (!outputBuffer) return;
    const int channels = std::clamp(outputChannels.load(std::memory_order_relaxed), 1, 2);
    callbacks.fetch_add(1, std::memory_order_relaxed);
    const int64_t nowNs = steadyNowNs();
    lastCallbackNs.store(nowNs, std::memory_order_relaxed);
    const uint32_t gen = generation.load(std::memory_order_acquire);
    const bool playing = activePlayback.load(std::memory_order_acquire);

    double levelSum = 0.0;
    float peak = 0.0f;
    bool clockSet = false;
    bool starved = false;
    unsigned long frame = 0;
    while (frame < framesPerBuffer) {
        if (!playing) break;
        uint64_t read = ringRead.load(std::memory_order_relaxed);
        const uint64_t write = ringWrite.load(std::memory_order_acquire);
        // Discard blocks produced before the latest seek/start.
        while (read != write && ring[read % kRingBlocks].generation != gen) {
            ++read;
            blockReadOffset = 0;
        }
        ringRead.store(read, std::memory_order_release);
        if (read == write) {
            starved = true;
            break;
        }
        const Block& block = ring[read % kRingBlocks];
        if (!clockSet) {
            callbackTimelineFrame.store(block.timelineFrame + blockReadOffset, std::memory_order_release);
            callbackSteadyNs.store(nowNs, std::memory_order_release);
            callbackGeneration.store(gen, std::memory_order_release);
            callbackSawAudio.store(true, std::memory_order_release);
            clockSet = true;
        }
        const int available = kBlockFrames - blockReadOffset;
        const int count = static_cast<int>(std::min<unsigned long>(static_cast<unsigned long>(available), framesPerBuffer - frame));
        const float* src = block.samples.data() + blockReadOffset * 2;
        float* dst = outputBuffer + frame * channels;
        for (int i = 0; i < count; ++i) {
            const float left = src[i * 2];
            const float right = src[i * 2 + 1];
            levelSum += std::abs(left + right) * 0.5;
            peak = std::max(peak, std::max(std::abs(left), std::abs(right)));
            if (channels == 2) {
                dst[i * 2] = left;
                dst[i * 2 + 1] = right;
            } else {
                dst[i] = 0.5f * (left + right);
            }
        }
        frame += static_cast<unsigned long>(count);
        blockReadOffset += count;
        if (blockReadOffset >= kBlockFrames) {
            blockReadOffset = 0;
            ringRead.store(read + 1, std::memory_order_release);
        }
    }
    if (frame < framesPerBuffer) {
        std::memset(outputBuffer + frame * channels, 0, (framesPerBuffer - frame) * channels * sizeof(float));
    }
    if (playing && starved) {
        // Count genuine underruns: audio was flowing in this generation.
        if (callbackGeneration.load(std::memory_order_relaxed) == gen && callbackSawAudio.load(std::memory_order_relaxed)) {
            underruns.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (!clockSet) {
        if (callbackGeneration.load(std::memory_order_relaxed) != gen) {
            callbackSawAudio.store(false, std::memory_order_release);
        }
    }
    recentPeak.store(std::max(peak, recentPeak.load(std::memory_order_relaxed) * 0.95f), std::memory_order_relaxed);
    if (peak > 1e-4f) audibleCallbacks.fetch_add(1, std::memory_order_relaxed);
    if (mutedOutput) std::memset(outputBuffer, 0, framesPerBuffer * channels * sizeof(float));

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
                                double startSeconds, int frames, std::vector<float>& out) {
    std::vector<AudioTimelineSegment> sorted = segments;
    std::stable_sort(sorted.begin(), sorted.end(), [](const AudioTimelineSegment& a, const AudioTimelineSegment& b) {
        return a.timelineStart < b.timelineStart;
    });
    Mixer mixer;
    mixer.rate = rate;
    out.assign(static_cast<size_t>(frames) * 2, 0.0f);
    int64_t position = static_cast<int64_t>(std::llround(startSeconds * rate));
    for (int done = 0; done < frames; done += kBlockFrames) {
        const int count = std::min(kBlockFrames, frames - done);
        mixer.render(sorted, position, count, out.data() + static_cast<size_t>(done) * 2);
        position += count;
    }
}
