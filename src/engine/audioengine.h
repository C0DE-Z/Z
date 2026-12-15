#ifndef AUDIOENGINE_H
#define AUDIOENGINE_H

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "core/audiotimeline.h"

class AudioSourceReader;

// Timeline audio playback.
//
// A mixer thread decodes every audible clip (AudioSourceReader, streaming;
// nothing is preloaded), mixes overlapping clips with their gain, and writes
// fixed-size blocks ahead of the playhead into a lock-free single-producer /
// single-consumer ring. The PortAudio callback only copies blocks out of the
// ring (no locks, allocation, file or decoder work). Each block carries its
// timeline position and a seek generation: a seek bumps the generation and
// the callback discards stale blocks, so seeking never waits for the device.
// The audible playhead (getPlayheadTime) is derived from the timeline
// position of the samples the device is playing, minus the output latency:
// audio is the playback master clock and video follows it.
class AudioEngine {
public:
    static AudioEngine& instance() {
        static AudioEngine inst;
        return inst;
    }

    struct DeviceInfo {
        int index = -1;           // PortAudio device index
        std::string name;
        std::string hostApi;
        int maxOutputChannels = 0;
        double defaultSampleRate = 0.0;
        bool isDefault = false;
    };

    struct Status {
        bool initialized = false;
        bool streamOpen = false;
        std::string deviceName;
        std::string hostApi;
        double sampleRate = 0.0;
        int channels = 0;
        double outputLatency = 0.0;
        uint64_t underruns = 0;     // callbacks that found no audio while playing
        uint64_t callbacks = 0;
        uint64_t deviceRecoveries = 0;
        std::string error;          // empty when output is working
        int segmentCount = 0;
        int unreadableSources = 0;  // clips whose audio couldn't be decoded
        float recentPeak = 0.0f;    // peak sample sent to the device (before test muting), decays
        uint64_t audibleCallbacks = 0; // callbacks that delivered non-silent audio
    };

    bool init();
    void shutdown();

    // start(): begin producing timeline audio from the current playhead.
    bool start();
    void stop();
    bool isPlaying() const { return activePlayback.load(std::memory_order_acquire); }

    float getBass() const { return bassValue.load(std::memory_order_relaxed); }
    float getMid() const { return midValue.load(std::memory_order_relaxed); }
    float getHigh() const { return highValue.load(std::memory_order_relaxed); }

    // Seek: audio restarts at `time` (flushes queued audio).
    void setPlayheadTime(double time);
    // Audible position while playing; the last seek position otherwise.
    double getPlayheadTime() const;
    double getOutputLatency() const;

    // Replaces the clips being played (build with AudioTimeline::build). Safe
    // to call at any time from the UI thread; the mixer picks it up at its
    // next block. Changes take effect after already-queued audio (<~100 ms)
    // unless `flush` is set, which restarts at the current audible position.
    void setTimeline(std::vector<AudioTimelineSegment> segments, bool flush = true);

    std::vector<DeviceInfo> outputDevices();
    // Empty name = system default. Reopens the stream; false (with
    // status().error) when the device can't be opened, in which case the
    // default device is tried.
    bool setOutputDevice(const std::string& deviceName);
    std::string outputDeviceName() const;
    Status status() const;

    // Real-time callback body (public for the PortAudio trampoline and tests).
    void processAudio(float* outputBuffer, unsigned long framesPerBuffer);

    // Test hooks: run the mixer synchronously without a device.
    // renderOffline() mixes `frames` stereo frames starting at timeline
    // `startSeconds` at `sampleRate` into `out` (2 * frames floats).
    static void renderOffline(const std::vector<AudioTimelineSegment>& segments, int sampleRate,
                              double startSeconds, int frames, std::vector<float>& out);

private:
    AudioEngine() = default;
    ~AudioEngine() { shutdown(); }
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    static constexpr int kBlockFrames = 256;
    static constexpr int kRingBlocks = 64;        // ~340 ms at 48 kHz (seeks don't wait for it)
    struct Block {
        uint32_t generation = 0;
        int64_t timelineFrame = 0;                // first frame, timeline position
        std::array<float, kBlockFrames * 2> samples{};
    };

    struct Mixer;                                 // readers + mixing state (mixer thread only)

    bool openStreamLocked(const std::string& deviceName);
    void closeStreamLocked();
    void mixerLoop();
    void publishLevels(double bass, double mid, double high);

    std::atomic<bool> isInitialized{false};
    bool mutedOutput = false;                     // Z_AUDIO_MUTED=1 (automated tests)

    // Stream (guarded by streamMutex; never touched by the callback).
    mutable std::mutex streamMutex;
    void* paStream = nullptr;
    std::string requestedDevice;
    std::string openDeviceName;
    std::string openHostApi;
    std::string lastError;
    std::atomic<int> sampleRate{48000};
    std::atomic<int> outputChannels{2};
    std::atomic<double> outputLatency{0.0};
    std::atomic<uint64_t> deviceRecoveries{0};

    // Ring (SPSC: mixer writes, callback reads).
    std::unique_ptr<Block[]> ring{new Block[kRingBlocks]};
    std::atomic<uint64_t> ringWrite{0};
    std::atomic<uint64_t> ringRead{0};
    int blockReadOffset = 0;                      // callback only

    // Playback / seek state.
    std::atomic<bool> activePlayback{false};
    std::atomic<uint32_t> generation{1};
    std::atomic<double> seekTime{0.0};            // timeline seconds of the last seek
    // Clock published by the callback.
    std::atomic<int64_t> callbackTimelineFrame{0};
    std::atomic<int64_t> callbackSteadyNs{0};
    std::atomic<int64_t> lastCallbackNs{0};       // watchdog: any callback
    std::atomic<uint32_t> callbackGeneration{0};
    std::atomic<uint64_t> underruns{0};
    std::atomic<uint64_t> callbacks{0};
    std::atomic<bool> callbackSawAudio{false};
    std::atomic<float> recentPeak{0.0f};
    std::atomic<uint64_t> audibleCallbacks{0};

    // Timeline snapshot handed to the mixer.
    mutable std::mutex timelineMutex;
    std::shared_ptr<const std::vector<AudioTimelineSegment>> timeline =
        std::make_shared<const std::vector<AudioTimelineSegment>>();
    std::atomic<uint64_t> timelineVersion{0};
    std::atomic<int> unreadableSources{0};

    // Mixer thread.
    std::thread mixerThread;
    std::atomic<bool> mixerRunning{false};
    std::mutex wakeMutex;
    std::condition_variable wake;

    std::atomic<float> bassValue{0.0f};
    std::atomic<float> midValue{0.0f};
    std::atomic<float> highValue{0.0f};
};

#endif
