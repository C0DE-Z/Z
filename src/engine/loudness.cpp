#include "engine/loudness.h"

#include "core/audiotimeline.h"
#include "engine/audiovoice.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace Loudness {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kAbsoluteGate = -70.0;     // LUFS
constexpr double kRelativeGate = -10.0;     // LU below the absolutely gated loudness
constexpr double kRangeRelativeGate = -20.0; // LU, loudness range (EBU Tech 3342)
constexpr int kMomentaryBlocks = 4;          // 400 ms of 100 ms sub-blocks
constexpr int kShortTermBlocks = 30;         // 3 s

double energyOf(double lufs) {
    return std::pow(10.0, (lufs + 0.691) / 10.0);
}
} // namespace

double loudnessOf(double meanSquareSum) {
    if (!(meanSquareSum > 0.0)) return kSilent;
    return -0.691 + 10.0 * std::log10(meanSquareSum);
}

Meter::Meter(int sampleRate) : rate(std::max(8000, sampleRate)) {
    // K-weighting, stage 1: the head's acoustic effect (a high shelf of
    // about +4 dB above 1.5 kHz). Analogue prototype from BS.1770, mapped to
    // this sample rate with the bilinear transform (at 48 kHz this gives the
    // coefficients printed in the standard).
    {
        const double f0 = 1681.974450955533;
        const double gainDb = 3.999843853973347;
        const double q = 0.7071752369554196;
        const double k = std::tan(kPi * f0 / rate);
        const double vh = std::pow(10.0, gainDb / 20.0);
        const double vb = std::pow(vh, 0.4996667741545416);
        const double a0 = 1.0 + k / q + k * k;
        shelf.b0 = (vh + vb * k / q + k * k) / a0;
        shelf.b1 = 2.0 * (k * k - vh) / a0;
        shelf.b2 = (vh - vb * k / q + k * k) / a0;
        shelf.a1 = 2.0 * (k * k - 1.0) / a0;
        shelf.a2 = (1.0 - k / q + k * k) / a0;
    }
    // Stage 2: the revised low-frequency B-curve (RLB), a high-pass near 38 Hz.
    {
        const double f0 = 38.13547087602444;
        const double q = 0.5003270373238773;
        const double k = std::tan(kPi * f0 / rate);
        const double a0 = 1.0 + k / q + k * k;
        highpass.b0 = 1.0;
        highpass.b1 = -2.0;
        highpass.b2 = 1.0;
        highpass.a1 = 2.0 * (k * k - 1.0) / a0;
        highpass.a2 = (1.0 - k / q + k * k) / a0;
    }
    subBlockFrames = std::max(1, static_cast<int>(std::lround(rate * 0.1)));
}

void Meter::reset() {
    for (auto& channel : state) {
        for (State& stage : channel) stage = State{};
    }
    subBlockFilled = 0;
    subBlockEnergy = 0.0;
    subBlocks.clear();
    shortTermValues.clear();
    peak = 0.0;
    frames = 0;
    maxMomentaryValue = kSilent;
    maxShortTermValue = kSilent;
}

double Meter::run(const Biquad& f, State& s, double x) {
    const double y = f.b0 * x + f.b1 * s.x1 + f.b2 * s.x2 - f.a1 * s.y1 - f.a2 * s.y2;
    s.x2 = s.x1;
    s.x1 = x;
    s.y2 = s.y1;
    s.y1 = y;
    return y;
}

void Meter::add(const float* stereo, int count) {
    for (int i = 0; i < count; ++i) {
        double energy = 0.0;
        for (int c = 0; c < 2; ++c) {
            const double x = stereo[static_cast<size_t>(i) * 2 + static_cast<size_t>(c)];
            peak = std::max(peak, std::abs(x));
            const double z = run(highpass, state[c][1], run(shelf, state[c][0], x));
            energy += z * z;
        }
        subBlockEnergy += energy;
        if (++subBlockFilled == subBlockFrames) closeSubBlock();
    }
    frames += std::max(0, count);
}

void Meter::closeSubBlock() {
    subBlocks.push_back(subBlockEnergy);
    subBlockEnergy = 0.0;
    subBlockFilled = 0;
    if (static_cast<int>(subBlocks.size()) >= kMomentaryBlocks) {
        maxMomentaryValue = std::max(maxMomentaryValue, windowLoudness(kMomentaryBlocks));
    }
    if (static_cast<int>(subBlocks.size()) >= kShortTermBlocks) {
        const double value = windowLoudness(kShortTermBlocks);
        shortTermValues.push_back(value);
        maxShortTermValue = std::max(maxShortTermValue, value);
    }
}

double Meter::windowLoudness(int count) const {
    if (count <= 0 || static_cast<int>(subBlocks.size()) < count) return kSilent;
    double sum = 0.0;
    for (size_t i = subBlocks.size() - static_cast<size_t>(count); i < subBlocks.size(); ++i) sum += subBlocks[i];
    return loudnessOf(sum / (static_cast<double>(count) * subBlockFrames));
}

double Meter::momentary() const {
    return windowLoudness(kMomentaryBlocks);
}

double Meter::shortTerm() const {
    return windowLoudness(kShortTermBlocks);
}

double Meter::integrated() const {
    // 400 ms gating blocks every 100 ms (75 % overlap).
    const int blocks = static_cast<int>(subBlocks.size()) - kMomentaryBlocks + 1;
    if (blocks <= 0) return kSilent;
    std::vector<double> meanSquares(static_cast<size_t>(blocks));
    double running = 0.0;
    for (int i = 0; i < kMomentaryBlocks - 1; ++i) running += subBlocks[static_cast<size_t>(i)];
    for (int j = 0; j < blocks; ++j) {
        running += subBlocks[static_cast<size_t>(j + kMomentaryBlocks - 1)];
        meanSquares[static_cast<size_t>(j)] = running / (static_cast<double>(kMomentaryBlocks) * subBlockFrames);
        running -= subBlocks[static_cast<size_t>(j)];
    }
    const auto gatedMean = [&](double threshold) {
        double sum = 0.0;
        int count = 0;
        for (double z : meanSquares) {
            if (loudnessOf(z) > threshold) {
                sum += z;
                ++count;
            }
        }
        return count > 0 ? sum / count : 0.0;
    };
    const double absolute = gatedMean(kAbsoluteGate);
    if (!(absolute > 0.0)) return kSilent;
    const double relativeThreshold = std::max(kAbsoluteGate, loudnessOf(absolute) + kRelativeGate);
    return loudnessOf(gatedMean(relativeThreshold));
}

double Meter::loudnessRange() const {
    std::vector<double> gated;
    gated.reserve(shortTermValues.size());
    double energy = 0.0;
    for (double value : shortTermValues) {
        if (value > kAbsoluteGate) {
            gated.push_back(value);
            energy += energyOf(value);
        }
    }
    if (gated.size() < 2) return 0.0;
    const double threshold = loudnessOf(energy / static_cast<double>(gated.size())) + kRangeRelativeGate;
    gated.erase(std::remove_if(gated.begin(), gated.end(), [threshold](double value) { return value <= threshold; }), gated.end());
    if (gated.size() < 2) return 0.0;
    std::sort(gated.begin(), gated.end());
    const auto percentile = [&gated](double p) {
        const size_t index = static_cast<size_t>(std::lround((static_cast<double>(gated.size()) - 1.0) * p));
        return gated[std::min(index, gated.size() - 1)];
    };
    return percentile(0.95) - percentile(0.10);
}

double Meter::samplePeakDb() const {
    return peak > 0.0 ? 20.0 * std::log10(peak) : kSilent;
}

Result measure(const std::vector<AudioTimelineSegment>& segments, double start, double duration, float masterGain,
               const std::function<bool(double)>& progress, const AudioBusConfig* buses) {
    Result result;
    if (!(duration > 0.0) || !std::isfinite(start)) {
        result.error = "There is nothing to measure.";
        return result;
    }
    constexpr int kRate = 48000;
    constexpr int kBlock = 4800;
    std::vector<AudioTimelineSegment> sorted = segments;
    std::stable_sort(sorted.begin(), sorted.end(), [](const AudioTimelineSegment& a, const AudioTimelineSegment& b) {
        return a.timelineStart < b.timelineStart;
    });
    AudioMixer mixer(kRate);
    if (buses) mixer.setBuses(*buses);
    Meter meter(kRate);
    const int64_t first = static_cast<int64_t>(std::llround(start * kRate));
    const int64_t total = std::max<int64_t>(1, static_cast<int64_t>(std::llround(duration * kRate)));
    std::vector<float> block(static_cast<size_t>(kBlock) * 2);
    for (int64_t done = 0; done < total; done += kBlock) {
        const int count = static_cast<int>(std::min<int64_t>(kBlock, total - done));
        mixer.render(sorted, first + done, count, masterGain, block.data());
        meter.add(block.data(), count);
        if (progress && !progress(static_cast<double>(done + count) / static_cast<double>(total))) {
            result.cancelled = true;
            return result;
        }
    }
    result.ok = true;
    if (mixer.failedCount() > 0) result.error = "Some audio could not be read and was measured as silence.";
    result.integrated = meter.integrated();
    result.loudnessRange = meter.loudnessRange();
    result.maxShortTerm = meter.maxShortTerm();
    result.maxMomentary = meter.maxMomentary();
    result.samplePeakDb = meter.samplePeakDb();
    result.seconds = meter.seconds();
    return result;
}

std::string format(double lufs, const char* unit) {
    if (!std::isfinite(lufs)) return std::string("-inf ") + unit;
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f %s", lufs, unit);
    return text;
}

} // namespace Loudness
