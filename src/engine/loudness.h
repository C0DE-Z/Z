#ifndef LOUDNESS_H
#define LOUDNESS_H

// Loudness measurement after ITU-R BS.1770-4 and EBU R128 / Tech 3341-3342,
// for stereo programmes (left and right weighted 1.0; no surround channels).
//
//  * K-weighting: the BS.1770 high-shelf and RLB high-pass filters, derived
//    for the actual sample rate (the standard's coefficients at 48 kHz).
//  * Integrated loudness: 400 ms blocks with 75 % overlap, absolute gate at
//    -70 LUFS, relative gate 10 LU below the absolutely gated mean.
//  * Momentary (400 ms) and short-term (3 s) loudness, and their maxima.
//  * Loudness range (EBU Tech 3342): short-term values every 100 ms, gated
//    at -70 LUFS and 20 LU below their mean, 95th minus 10th percentile.
//  * Sample peak in dBFS. This is not true peak (no oversampling): true
//    peaks between samples can be up to a few dB higher.
//
// Loudness is perceived level and differs from the waveform's amplitude.

#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <vector>

struct AudioTimelineSegment;
struct AudioBusConfig;

namespace Loudness {

constexpr double kSilent = -std::numeric_limits<double>::infinity();

class Meter {
public:
    explicit Meter(int sampleRate);

    // Interleaved stereo samples (L, R).
    void add(const float* stereo, int frames);
    void reset();

    double integrated() const;    // LUFS; kSilent when nothing passes the gates
    double momentary() const;     // LUFS over the last 400 ms
    double shortTerm() const;     // LUFS over the last 3 s
    double maxMomentary() const { return maxMomentaryValue; }
    double maxShortTerm() const { return maxShortTermValue; }
    double loudnessRange() const; // LU
    double samplePeakDb() const;  // dBFS
    double seconds() const { return static_cast<double>(frames) / rate; }
    int sampleRate() const { return rate; }

private:
    struct Biquad {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    };
    struct State {
        double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;
    };
    static double run(const Biquad& f, State& s, double x);
    // Loudness of the last `count` complete 100 ms sub-blocks (kSilent if fewer).
    double windowLoudness(int count) const;
    void closeSubBlock();

    int rate = 48000;
    Biquad shelf;
    Biquad highpass;
    State state[2][2];
    int subBlockFrames = 4800;
    int subBlockFilled = 0;
    double subBlockEnergy = 0.0;      // sum over samples of (zL^2 + zR^2)
    std::vector<double> subBlocks;    // energy sum per complete 100 ms sub-block
    std::vector<double> shortTermValues; // LUFS every 100 ms once 3 s are in
    double peak = 0.0;
    int64_t frames = 0;
    double maxMomentaryValue = kSilent;
    double maxShortTermValue = kSilent;
};

// Block loudness: -0.691 + 10 log10(mean square sum over channels).
double loudnessOf(double meanSquareSum);

struct Result {
    bool ok = false;
    bool cancelled = false;
    std::string error;
    double integrated = kSilent;
    double loudnessRange = 0.0;
    double maxShortTerm = kSilent;
    double maxMomentary = kSilent;
    double samplePeakDb = kSilent;
    double seconds = 0.0;
};

// The loudness of the mix of `segments` from `start` for `duration`
// seconds, rendered by the same mixer as playback and export (track gain,
// pan, clip automation and fades, speed), with `masterGain` applied.
// `progress` receives 0..1 and returns false to cancel.
Result measure(const std::vector<AudioTimelineSegment>& segments, double start, double duration, float masterGain,
               const std::function<bool(double)>& progress = {}, const AudioBusConfig* buses = nullptr);

// Text such as "-23.0 LUFS" ("-inf LUFS" when silent).
std::string format(double lufs, const char* unit = "LUFS");

} // namespace Loudness

#endif // LOUDNESS_H
