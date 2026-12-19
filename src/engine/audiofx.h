#ifndef AUDIOFX_H
#define AUDIOFX_H

// Keep filter state across contiguous stereo blocks; reset it on seeks.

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
    // The mixer renders this many frames ahead to compensate for latency.
    virtual int latency() const { return 0; }
    // Discard this many frames of history when priming after a seek.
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
