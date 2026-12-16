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
#include "engine/audiovoice.h"

class AudioSourceReader;

// Timeline audio playback.
//
// Threads:
//  * UI thread: builds the timeline (AudioTimeline::build), seeks, starts,
//    stops, sets the master gain and reads meters.
//  * Mixer thread: an AudioMixer (shared with export, see audiovoice.h)
//    decodes every audible clip, applies speed/pitch processing and volume
//    automation, sums tracks and writes fixed-size blocks ahead of the
//    playhead into a lock-free single-producer / single-consumer ring (about
//    340 ms). Each block also carries its track and master peaks.
//  * PortAudio callback (real time): only copies blocks out of the ring,
//    applies the master gain, de-clicks, publishes meters and the clock.
//    No locks, allocation, file or decoder work.
// Each block carries its timeline position and a seek generation: a seek
// bumps the generation and the callback discards stale blocks, so seeking
// never waits for the device. A new generation starts only once two whole
// callbacks of it are queued (never on a partial block), and every jump in
// the signal (start, stop, seek, starvation) is smoothed over 2.5 ms. Edits while
// playing keep about 43 ms of queued audio and re-render the rest, so changes
// are heard almost at once without a gap.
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
    // next block. With `flush`, queued audio is re-rendered: while playing
    // after ~43 ms (seamless), while paused the pre-roll restarts at once.
    // Without it, changes follow the already-queued audio (~340 ms).
    void setTimeline(std::vector<AudioTimelineSegment> segments, bool flush = true);
    // The track and master effect chains (AudioTimeline::buses); heard after
    // the queued audio like a timeline change.
    void setBuses(AudioBusConfig buses);

    // Master output gain, linear (1 = 0 dB). Playback applies it in the
    // callback (heard immediately, ramped per buffer); export applies the
    // same gain after mixing (AudioMixer::render).
    void setMasterGain(float gain);
    float masterGain() const { return masterGainValue.load(std::memory_order_relaxed); }

    // Peak levels of the audio the device actually played since the previous
    // call (UI thread). Track peaks are per track index, before the master
    // gain; master peaks after it. `clipped`: a master sample hit full scale.
    struct Meters {
        std::array<float, kMeterTracks> track{};
        float master[2] = {0.0f, 0.0f};
        bool clipped = false;
    };
    Meters takeMeters();

    // Test hook: records up to `maxFrames` stereo frames of exactly what the
    // callback hands to the device (before test muting). 0 disables.
    void setOutputCapture(int maxFrames);
    std::vector<float> takeOutputCapture();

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
                              double startSeconds, int frames, std::vector<float>& out, float masterGain = 1.0f,
                              const AudioBusConfig* buses = nullptr);

private:
    AudioEngine() = default;
    ~AudioEngine() { shutdown(); }
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    static constexpr int kBlockFrames = 256;
    static constexpr int kRingBlocks = 64;        // ~340 ms at 48 kHz (seeks don't wait for it)
    static constexpr int kSoftFlushBlocks = 8;    // ~43 ms kept when the timeline changes while playing
    static constexpr int kMaxChunkFrames = 4096;  // callback work buffer (larger callbacks run in chunks)
    static constexpr int kMaxDeclickFrames = 512; // 2.5 ms up to 192 kHz
    struct Block {
        // Atomic so a soft flush (see mixerLoop) never races on the header.
        std::atomic<uint32_t> generation{0};
        std::atomic<int64_t> timelineFrame{0};    // first frame, timeline position
        std::array<float, kBlockFrames * 2> samples{};
        MixMeters meters;                         // peaks of this block (track: pre-master)
    };
    struct CallbackStats {
        bool clockSet = false;
        bool starved = false;
    };

    bool openStreamLocked(const std::string& deviceName);
    void closeStreamLocked();
    void mixerLoop();
    void processChunk(float* out, int frames, int offset, uint32_t gen, bool playing, int64_t nowNs,
                      CallbackStats& stats);
    static int startGateFrames(int frames);
    void publishLevels(double bass, double mid, double high);
    void publishBlockMeters(const MixMeters& meters);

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

    // Master gain, meters and output capture (callback writes, UI reads).
    std::atomic<float> masterGainValue{1.0f};
    std::array<std::atomic<float>, kMeterTracks> meterTrack{};
    std::array<std::atomic<float>, 2> meterMaster{};
    std::atomic<bool> meterClipped{false};
    std::atomic<bool> softFlush{false};
    std::atomic<int> callbackFrames{0};           // frames of the last callback (soft-flush margin)
    std::vector<float> captureBuffer;
    std::atomic<int> captureFrames{0};
    int captureMax = 0;
    std::atomic<bool> captureEnabled{false};
    std::atomic<bool> captureBusy{false};
    // Callback-only state: de-click and master gain ramp.
    float appliedMasterGain = 1.0f;
    float lastOut[2] = {0.0f, 0.0f};              // last frame sent (before the master gain)
    uint32_t playingGeneration = 0;               // generation heard at the end of the last buffer (0: silence)
    std::unique_ptr<float[]> callbackMix{new float[kMaxChunkFrames * 2]};
    std::array<float, kMaxDeclickFrames * 2> declickTail{};

    // Timeline snapshot handed to the mixer.
    mutable std::mutex timelineMutex;
    std::shared_ptr<const std::vector<AudioTimelineSegment>> timeline =
        std::make_shared<const std::vector<AudioTimelineSegment>>();
    std::shared_ptr<const AudioBusConfig> busConfig = std::make_shared<const AudioBusConfig>();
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
