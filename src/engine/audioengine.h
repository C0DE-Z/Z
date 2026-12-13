#ifndef AUDIOENGINE_H
#define AUDIOENGINE_H

#include <memory>
#include <vector>
#include <mutex>
#include <atomic>
#include <algorithm>
#include <chrono>

class AudioEngine {
public:
    static AudioEngine& instance() {
        static AudioEngine inst;
        return inst;
    }

    bool init();
    void shutdown();

    bool start();
    void stop();

    float getBass() const { return bassValue.load(std::memory_order_relaxed); }
    float getMid() const { return midValue.load(std::memory_order_relaxed); }
    float getHigh() const { return highValue.load(std::memory_order_relaxed); }

    void setPlayheadTime(double time);
    // Audible position while playing (interpolated between device callbacks
    // and corrected for output latency); the set position otherwise.
    double getPlayheadTime() const;
    double getOutputLatency() const;

    void loadClipSamples(const std::vector<float>& samples, double timelineOffset, double sourceOffset = 0.0, double sourceDuration = -1.0);
    // Shares the buffer instead of copying it (clip changes, clip drags).
    void loadClipSamples(std::shared_ptr<const std::vector<float>> samples, double timelineOffset, double sourceOffset = 0.0, double sourceDuration = -1.0);
    void clearClipSamples();

    void processAudio(float* outputBuffer, unsigned long framesPerBuffer);

private:
    AudioEngine() = default;
    ~AudioEngine() { shutdown(); }
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    // Automated tests set Z_AUDIO_MUTED=1: the audio clock keeps running but
    // silence is written, so benchmarks don't play sound on the machine.
    bool mutedOutput = false;
    std::atomic<bool> isInitialized{false};
    void* paStream = nullptr; 
    std::atomic<bool> isRunning{false};
    std::atomic<bool> activePlayback{false};

    std::atomic<float> bassValue{0.0f};
    std::atomic<float> midValue{0.0f};
    std::atomic<float> highValue{0.0f};

    double playheadTime = 0.0;          // write position (start of the next buffer)
    // Clock interpolation: the device asks for audio in bursts (often two
    // 512-frame buffers at a time), so the write position moves in ~23-35 ms
    // steps. getPlayheadTime() returns the *audible* position: the position
    // at the last callback, minus the output latency, plus the time since.
    std::chrono::steady_clock::time_point lastCallbackTime{};
    double positionAtCallback = 0.0;    // first sample of the last buffer
    double clockFloor = 0.0;            // never report earlier than a seek
    bool clockValid = false;
    double outputLatency = 0.0;         // seconds, from PortAudio
    std::shared_ptr<const std::vector<float>> clipSamples;
    double clipTimelineOffset = 0.0;
    double clipSourceOffset = 0.0;
    double clipSourceDuration = -1.0;
    mutable std::mutex audioMutex;
};

#endif
