#ifndef AUDIOTRANSITIONS_H
#define AUDIOTRANSITIONS_H

// Premiere's audio transitions (Crossfade): placed at a cut between two
// clips on an audio track, stored as ProjectTransition with one of these ids.
// The outgoing clip keeps playing into its tail handle while it fades out and
// the incoming clip starts early from its head handle while it fades in
// (centred on the cut). Where a clip has no media beyond the cut, its fade is
// shortened to end at its media, so nothing stops abruptly.
//
// Ids are stored in project files: never change an existing id.

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace AudioTransitions {

enum class Curve { ConstantPower, ConstantGain, Exponential };

struct Info {
    const char* id;
    const char* name;
    const char* description;
    Curve curve;
};

inline const std::vector<Info>& all() {
    static const std::vector<Info> transitions = {
        {"audio_constant_power", "Constant Power",
         "A smooth crossfade: the outgoing clip fades slowly at first and quickly at the end, the incoming clip the "
         "other way round (sine/cosine), so uncorrelated sounds keep a constant loudness. Premiere's default.",
         Curve::ConstantPower},
        {"audio_constant_gain", "Constant Gain",
         "A linear crossfade: both clips change level at a constant rate. Can sound like a dip between "
         "different sounds; sums to the original level for identical material.",
         Curve::ConstantGain},
        {"audio_exponential_fade", "Exponential Fade",
         "The outgoing clip drops quickly and tails off over an exponential curve while the incoming clip rises "
         "the opposite way: a softer, more natural sounding fade, especially out of or into silence.",
         Curve::Exponential},
    };
    return transitions;
}

inline const Info* find(const std::string& id) {
    for (const Info& info : all()) {
        if (id == info.id) return &info;
    }
    return nullptr;
}

inline bool isAudio(const std::string& id) {
    return find(id) != nullptr;
}

inline constexpr const char* kDefaultId = "audio_constant_power";
inline constexpr double kDefaultDuration = 1.0; // seconds, as in Premiere

// Gain of the outgoing clip at progress p (0 = start of the transition, 1 = end).
inline double outgoing(Curve curve, double p) {
    p = std::clamp(p, 0.0, 1.0);
    switch (curve) {
    case Curve::ConstantPower:
        return std::cos(p * 1.5707963267948966);
    case Curve::ConstantGain:
        return 1.0 - p;
    case Curve::Exponential: {
        // 60 dB of decay over the transition, offset so it ends at silence.
        constexpr double kFloor = 0.001;
        return (std::pow(kFloor, p) - kFloor) / (1.0 - kFloor);
    }
    }
    return 1.0 - p;
}

// Gain of the incoming clip at progress p: the mirror image of the outgoing curve.
inline double incoming(Curve curve, double p) {
    return outgoing(curve, 1.0 - std::clamp(p, 0.0, 1.0));
}

} // namespace AudioTransitions

#endif // AUDIOTRANSITIONS_H
