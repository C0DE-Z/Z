#ifndef AUDIOFX_H
#define AUDIOFX_H

// Audio effect processing for track and master chains (see
// core/audioeffects.h for the saved description). Processors are stereo,
// work in place on interleaved float blocks and keep their state between
// blocks; the mixer resets them when playback jumps.

#include "core/audioeffects.h"

#include <memory>
#include <vector>

namespace AudioFx {

class Processor {
public:
    virtual ~Processor() = default;
    virtual void process(float* stereo, int frames) = 0;
    virtual void reset() = 0;
    // Takes new parameters of the same effect type, keeping the running
    // state (no click when a knob moves). False: rebuild instead.
    virtual bool update(const AudioEffect& effect) = 0;
    // Still sounding after the input went silent (delay echoes, audio
    // still inside a look-ahead or analysis buffer).
    virtual bool hasTail() const { return false; }
    // Frames by which the output lags the input (look-ahead, block
    // processing). The mixer renders the track that much earlier, so it
    // stays in sync with the other tracks and the picture.
    virtual int latency() const { return 0; }
    // Frames of input history needed to reach the steady state (an adaptive
    // estimate). After a jump the mixer feeds this much of the audio before
    // the start point through the chain and discards the output.
    virtual int warmup() const { return 0; }
};

// nullptr for unknown types.
std::unique_ptr<Processor> create(const AudioEffect& effect, int rate);

// The enabled effects of one track (or the master), in order.
class Chain {
public:
    void configure(const std::vector<AudioEffect>& effects, int rate);
    void process(float* stereo, int frames);
    void reset();
    bool empty() const { return processors.empty(); }
    bool hasTail() const;
    // Total output delay of the chain in frames.
    int latency() const { return totalLatency; }
    // Frames of input to pre-roll after a reset: the longest warm-up of any
    // effect, plus the chain's latency (so later effects get it too).
    int warmup() const;

private:
    std::vector<AudioEffect> active; // the enabled, known effects the processors were made for
    int currentRate = 0;
    int totalLatency = 0;
    std::vector<std::unique_ptr<Processor>> processors;
};

} // namespace AudioFx

#endif // AUDIOFX_H
