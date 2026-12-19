#ifndef AUDIOVOICE_H
#define AUDIOVOICE_H

// Anchor WSOLA grains to source positions from the time map to avoid drift.

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "core/audiotimeline.h"
#include "engine/audiofx.h"

class AudioSourceReader;

constexpr int kMeterTracks = 32;

struct MixMeters {
    std::array<float, kMeterTracks> track{}; // peak |sample| per track index, before the master gain
    float master[2] = {0.0f, 0.0f};          // peak per channel after the master gain
    bool clipped = false;                    // a master sample reached full scale
};

// Out-of-range source frames read as silence.
class SourceWindow {
public:
    void attach(AudioSourceReader* reader, int rate);
    // Makes frames [first, last] available. False when the reader is unusable.
    bool ensure(int64_t first, int64_t last, bool backwards = false);
    const float* frame(int64_t index) const; // valid after ensure() covering it
    void clear();

private:
    AudioSourceReader* reader_ = nullptr;
    int rate_ = 48000;
    std::vector<float> data_; // frames [base_, base_ + count_)
    int64_t base_ = 0;
    int64_t count_ = 0;
    std::array<float, 2> zero_{};
};

// Streaming WSOLA time-stretcher over a SourceWindow.
class WsolaStretcher {
public:
    static constexpr int kGrain = 1536;   // 32 ms at 48 kHz
    static constexpr int kHop = kGrain / 2;
    static constexpr int kSearch = 384;   // +/- 8 ms

    // Anchor the hop grid to the clip start so seeks reproduce the same grains.
    template <typename IdealSource>
    void render(int64_t outStart, int count, const IdealSource& idealSource, bool reverse, SourceWindow& source,
                float* out, int64_t origin = 0);
    void reset() { started_ = false; }

private:
    void addGrain(int64_t grainOut, double idealCenter, bool reverse, SourceWindow& source);
    std::array<float, kGrain> window_ = makeWindow();
    static std::array<float, kGrain> makeWindow();
    bool started_ = false;
    int64_t nextOut_ = 0;      // first output frame not yet delivered
    int64_t nextGrain_ = 0;    // output frame where the next grain starts
    int64_t prevSource_ = 0;   // source start of the previous grain
    bool havePrev_ = false;
    std::vector<float> accum_; // output frames [accumStart_, ...), overlap-added
    int64_t accumStart_ = 0;
};

class ClipVoice {
public:
    ClipVoice();
    ~ClipVoice();
    bool open(const std::string& path, int rate);
    const std::string& path() const { return path_; }
    bool failed() const { return failed_; }
    const std::string& error() const;

    // Positions the voice to start at the segment's first frame (prefetch:
    // the file open and seek happen before the clip must sound).
    void prepare(const AudioTimelineSegment& segment);
    // Adds the segment's audio for timeline frames [frame0, frame0 + frames)
    // to `out` (stereo) and returns the peak |sample| it added.
    float render(const AudioTimelineSegment& segment, int64_t frame0, int frames, float* out);

    std::chrono::steady_clock::time_point lastUsed{};

private:
    void renderNormal(const AudioTimelineSegment& segment, int64_t segmentFrame0, int64_t from, int count, float* dst);
    void renderVarispeed(const AudioTimelineSegment& segment, int64_t segmentFrame0, int64_t from, int count, float* dst);

    std::unique_ptr<AudioSourceReader> reader_;
    SourceWindow window_;
    WsolaStretcher stretcher_;
    std::string path_;
    int rate_ = 48000;
    bool failed_ = false;
    std::vector<float> scratch_;
    std::vector<double> gridPositions_; // varispeed: mapped source frame per 16-frame grid point
};

class AudioMixer {
public:
    explicit AudioMixer(int rate = 48000);
    ~AudioMixer();
    int rate() const { return rate_; }
    void setRate(int rate);

    // Overwrite the interleaved stereo output, summing overlapping clips.
    void render(const std::vector<AudioTimelineSegment>& segments, int64_t startFrame, int frames,
                float masterGain, float* out, MixMeters* meters = nullptr);
    // Reset and prime the mix after a discontinuity.
    void setBuses(const AudioBusConfig& config);
    // Opens and positions voices of clips starting within `seconds` (one per call).
    void prefetch(const std::vector<AudioTimelineSegment>& segments, int64_t startFrame, double seconds);
    // Drops voices no longer on the timeline or unused for 30 s.
    void prune(const std::vector<AudioTimelineSegment>& segments);
    int failedCount() const { return failedCount_; }

private:
    ClipVoice* voiceFor(const AudioTimelineSegment& segment);
    // During priming, activeFrom sets the first frame for each track slot.
    void mix(const std::vector<AudioTimelineSegment>& segments, int64_t position, int frames, float* out,
             MixMeters* meters, const int64_t* activeFrom, bool runMaster);
    // After a reset: feeds each chain the audio before `startFrame` it needs
    // (latency and warm-up), output discarded.
    void preroll(const std::vector<AudioTimelineSegment>& segments, int64_t startFrame);
    std::array<int, kMeterTracks + 1> latencies() const; // per track chain, master last
    int rate_ = 48000;
    std::map<std::string, std::unique_ptr<ClipVoice>> voices_; // by clip id
    int failedCount_ = 0;
    // Per-track sums for one block (track meters), reused between blocks.
    std::array<std::vector<float>, kMeterTracks + 1> trackMix_; // last: tracks >= kMeterTracks
    std::array<bool, kMeterTracks + 1> trackUsed_{};
    // Effects: per track index (tracks >= kMeterTracks have none) and master.
    AudioBusConfig buses_;
    std::array<AudioFx::Chain, kMeterTracks> trackChains_;
    AudioFx::Chain masterChain_;
    int64_t expectedFrame_ = -1; // where the next block continues without a jump
    std::array<int, kMeterTracks + 1> primedLatency_{}; // chain latencies the running state was primed for
    std::vector<float> prerollMix_;
};

// Unlike live playback, export must stop on a source failure. A false sink result cancels the mix.
bool renderSoundtrack(const std::vector<AudioTimelineSegment>& segments, int rate, int64_t frames, float masterGain,
                      const std::function<bool(const float*, int)>& sink, const AudioBusConfig* buses = nullptr);

#endif
