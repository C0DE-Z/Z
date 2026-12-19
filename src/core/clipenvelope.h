#ifndef CLIPENVELOPE_H
#define CLIPENVELOPE_H

// Gain keys use source time; fades use timeline seconds from the clip edges.
// `outside` preserves the ramp when a split falls inside a fade.

#include "core/cliptime.h"

#include <algorithm>
#include <cmath>
#include <vector>

enum class FadeShape { Linear, EqualPower };

enum class AudioChannelMode { Stereo, LeftToBoth, RightToBoth, Swap, Mono };

struct ClipFade {
    double length = 0.0;   // timeline seconds; 0 = no fade
    double outside = 0.0;  // seconds of the fade beyond the clip edge (splits)
    FadeShape shape = FadeShape::Linear;
    bool active() const { return length > 1e-9; }
    bool operator==(const ClipFade&) const = default;
};

struct GainKey {
    double sourceTime = 0.0; // pinned to the footage
    double gainDb = 0.0;
    bool smooth = false;     // eased (S-curve in dB) towards the next key
    bool operator==(const GainKey&) const = default;
};

constexpr double kSilenceDb = -96.0; // at or below: silence
constexpr double kMaxGainDb = 12.0;

namespace ClipGain {

inline double dbToLinear(double db) {
    return db <= kSilenceDb ? 0.0 : std::pow(10.0, db / 20.0);
}

inline double linearToDb(double gain) {
    return gain <= 0.0 ? kSilenceDb : std::max(kSilenceDb, 20.0 * std::log10(gain));
}

inline double clampDb(double db) {
    if (!std::isfinite(db)) return kSilenceDb;
    return std::clamp(db, kSilenceDb, kMaxGainDb);
}

// Gain of a fade at progress x (0 = silent end, 1 = full level).
inline double fadeShape(FadeShape shape, double x) {
    x = std::clamp(x, 0.0, 1.0);
    return shape == FadeShape::EqualPower ? std::sin(x * 1.5707963267948966) : x;
}

// Level in dB at `sourceTime` for keys sorted by sourceTime.
inline double keyLevelDb(const std::vector<GainKey>& keys, double sourceTime) {
    if (keys.empty()) return 0.0;
    if (sourceTime <= keys.front().sourceTime) return keys.front().gainDb;
    if (sourceTime >= keys.back().sourceTime) return keys.back().gainDb;
    const auto upper = std::upper_bound(keys.begin(), keys.end(), sourceTime,
        [](double s, const GainKey& key) { return s < key.sourceTime; });
    const GainKey& b = *upper;
    const GainKey& a = *(upper - 1);
    const double width = b.sourceTime - a.sourceTime;
    double f = width > 0.0 ? (sourceTime - a.sourceTime) / width : 1.0;
    if (a.smooth) f = f * f * (3.0 - 2.0 * f);
    return a.gainDb + (b.gainDb - a.gainDb) * f;
}

inline void sortKeys(std::vector<GainKey>& keys) {
    std::stable_sort(keys.begin(), keys.end(),
        [](const GainKey& a, const GainKey& b) { return a.sourceTime < b.sourceTime; });
}

} // namespace ClipGain

struct ClipEnvelope {
    ClipTimeMap map;
    double baseDb = 0.0;        // static clip volume, used when there are no keys
    std::vector<GainKey> keys;  // sorted by sourceTime
    ClipFade fadeIn;
    ClipFade fadeOut;

    bool operator==(const ClipEnvelope&) const = default;

    double levelDbAtSource(double sourceTime) const {
        return keys.empty() ? baseDb : ClipGain::keyLevelDb(keys, sourceTime);
    }
    double levelDb(double local) const { return levelDbAtSource(map.sourceAt(local)); }

    // Product of both fades at `local` timeline seconds into the clip.
    double fadeFactor(double local) const {
        double factor = 1.0;
        if (fadeIn.active()) {
            factor *= ClipGain::fadeShape(fadeIn.shape, (local + fadeIn.outside) / fadeIn.length);
        }
        if (fadeOut.active()) {
            factor *= ClipGain::fadeShape(fadeOut.shape, (map.duration() - local + fadeOut.outside) / fadeOut.length);
        }
        return factor;
    }

    double gain(double local) const { return ClipGain::dbToLinear(levelDb(local)) * fadeFactor(local); }
    bool isUnity() const {
        return keys.empty() && std::abs(baseDb) < 1e-9 && !fadeIn.active() && !fadeOut.active();
    }
};

#endif
