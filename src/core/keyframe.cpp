#include "keyframe.h"

#include <cmath>

namespace {

constexpr double kSameTime = 0.001; // keyframes closer than 1 ms are the same keyframe

bool flatHandleOut(const Keyframe& key) {
    return std::abs(key.handleOutY) < 1e-12;
}

bool flatHandleIn(const Keyframe& key) {
    return std::abs(key.handleInY) < 1e-12;
}

} // namespace

void AnimationCurve::insertKeyframe(double time, double value) {
    const auto it = std::find_if(keyframes.begin(), keyframes.end(), [time](const Keyframe& k) {
        return std::abs(k.time - time) < kSameTime;
    });
    if (it != keyframes.end()) {
        it->value = value;
        return;
    }
    insertKeyframe(time, value, InterpolationMode::Linear);
}

void AnimationCurve::insertKeyframe(double time, double value, InterpolationMode mode) {
    if (keyframes.empty() || time >= keyframes.back().time + kSameTime) {
        Keyframe key;
        key.time = time;
        key.value = value;
        key.mode = mode;
        keyframes.push_back(key);
        return;
    }
    auto it = std::find_if(keyframes.begin(), keyframes.end(), [time](const Keyframe& k) {
        return std::abs(k.time - time) < kSameTime;
    });

    if (it != keyframes.end()) {
        it->value = value;
        it->mode = mode;
    } else {
        Keyframe k;
        k.time = time;
        k.value = value;
        k.mode = mode;
        keyframes.push_back(k);
        std::sort(keyframes.begin(), keyframes.end());
    }
}

void AnimationCurve::removeKeyframeAt(double time, double tolerance) {
    keyframes.erase(
        std::remove_if(keyframes.begin(), keyframes.end(), [time, tolerance](const Keyframe& k) {
            return std::abs(k.time - time) < tolerance;
        }),
        keyframes.end()
    );
}

bool AnimationCurve::moveKeyframe(double fromTime, double toTime, double tolerance) {
    auto it = std::find_if(keyframes.begin(), keyframes.end(), [=](const Keyframe& k) {
        return std::abs(k.time - fromTime) <= tolerance;
    });
    if (it == keyframes.end()) return false;
    Keyframe moved = *it;
    keyframes.erase(it);
    moved.time = toTime;
    auto duplicate = std::find_if(keyframes.begin(), keyframes.end(), [=](const Keyframe& k) {
        return std::abs(k.time - toTime) <= tolerance;
    });
    if (duplicate != keyframes.end()) *duplicate = moved;
    else keyframes.push_back(moved);
    std::sort(keyframes.begin(), keyframes.end());
    return true;
}

bool AnimationCurve::setInterpolationAt(double time, InterpolationMode mode, double tolerance) {
    auto it = std::find_if(keyframes.begin(), keyframes.end(), [=](const Keyframe& k) {
        return std::abs(k.time - time) <= tolerance;
    });
    if (it == keyframes.end()) return false;
    it->mode = mode;
    return true;
}

bool AnimationCurve::hasKeyframeAt(double time, double tolerance) const {
    return std::any_of(keyframes.begin(), keyframes.end(), [=](const Keyframe& k) {
        return std::abs(k.time - time) <= tolerance;
    });
}

int AnimationCurve::indexAt(double time, double tolerance) const {
    for (size_t i = 0; i < keyframes.size(); ++i) {
        if (std::abs(keyframes[i].time - time) <= tolerance) return static_cast<int>(i);
    }
    return -1;
}

void AnimationCurve::clear() {
    keyframes.clear();
}

InterpolationMode AnimationCurve::incomingMode(size_t index) const {
    if (index >= keyframes.size()) return InterpolationMode::Linear;
    const Keyframe& key = keyframes[index];
    InterpolationMode mode = key.inMode;
    if (!key.hasInMode) {
        // The first keyframe has no incoming segment: shown as its own mode.
        mode = index == 0 ? key.mode : keyframes[index - 1].mode;
    }
    return mode == InterpolationMode::Step ? InterpolationMode::Linear : mode;
}

bool AnimationCurve::applyInterpolation(size_t index, KeyframeInterpolation command) {
    if (index >= keyframes.size() || command == KeyframeInterpolation::Count) return false;
    // Pin down the sides that would otherwise follow this keyframe's
    // outgoing mode, so a command only changes what it names.
    if (index + 1 < keyframes.size() && !keyframes[index + 1].hasInMode) {
        keyframes[index + 1].inMode = incomingMode(index + 1);
        keyframes[index + 1].hasInMode = true;
    }
    Keyframe& key = keyframes[index];
    if (!key.hasInMode) {
        key.inMode = incomingMode(index);
        key.hasInMode = true;
    }
    const auto flattenIn = [&key] {
        key.handleInY = 0.0;
        if (std::abs(key.handleInX) < 1e-5) key.handleInX = -0.1;
    };
    const auto flattenOut = [&key] {
        key.handleOutY = 0.0;
        if (std::abs(key.handleOutX) < 1e-5) key.handleOutX = 0.1;
    };
    switch (command) {
    case KeyframeInterpolation::Linear:
        key.mode = InterpolationMode::Linear;
        key.inMode = InterpolationMode::Linear;
        break;
    case KeyframeInterpolation::Bezier:
        key.mode = InterpolationMode::Bezier;
        key.inMode = InterpolationMode::Bezier;
        flattenIn();
        flattenOut();
        break;
    case KeyframeInterpolation::AutoBezier:
        key.mode = InterpolationMode::AutoBezier;
        key.inMode = InterpolationMode::AutoBezier;
        break;
    case KeyframeInterpolation::Hold:
        key.mode = InterpolationMode::Step;
        break;
    case KeyframeInterpolation::EaseIn:
        key.inMode = InterpolationMode::Bezier;
        flattenIn();
        break;
    case KeyframeInterpolation::EaseOut:
        key.mode = InterpolationMode::Bezier;
        flattenOut();
        break;
    case KeyframeInterpolation::Count:
        return false;
    }
    return true;
}

bool AnimationCurve::applyInterpolationAt(double time, KeyframeInterpolation command, double tolerance) {
    const int index = indexAt(time, tolerance);
    return index >= 0 && applyInterpolation(static_cast<size_t>(index), command);
}

bool AnimationCurve::describe(size_t index, KeyframeInterpolation& command) const {
    if (index >= keyframes.size()) return false;
    const Keyframe& key = keyframes[index];
    const InterpolationMode in = incomingMode(index);
    const InterpolationMode out = key.mode;
    if (out == InterpolationMode::Step) {
        command = KeyframeInterpolation::Hold;
    } else if (in == out) {
        command = in == InterpolationMode::Linear ? KeyframeInterpolation::Linear
                : in == InterpolationMode::AutoBezier ? KeyframeInterpolation::AutoBezier
                                                      : KeyframeInterpolation::Bezier;
    } else if (in == InterpolationMode::Bezier && out == InterpolationMode::Linear && flatHandleIn(key)) {
        command = KeyframeInterpolation::EaseIn;
    } else if (in == InterpolationMode::Linear && out == InterpolationMode::Bezier && flatHandleOut(key)) {
        command = KeyframeInterpolation::EaseOut;
    } else {
        return false;
    }
    return true;
}

const char* AnimationCurve::commandName(KeyframeInterpolation command) {
    switch (command) {
    case KeyframeInterpolation::Linear: return "Linear";
    case KeyframeInterpolation::Bezier: return "Bezier";
    case KeyframeInterpolation::AutoBezier: return "Auto Bezier";
    case KeyframeInterpolation::Hold: return "Hold";
    case KeyframeInterpolation::EaseIn: return "Ease In";
    case KeyframeInterpolation::EaseOut: return "Ease Out";
    case KeyframeInterpolation::Count: break;
    }
    return "";
}

// Auto Bezier: the slope through the keyframe from its neighbours (central
// difference), zero at a peak or dip and limited to three times the smaller
// neighbouring slope, so the curve never overshoots (Fritsch-Carlson). The
// first and last keyframes take the slope towards their one neighbour.
double AnimationCurve::autoSlope(size_t index) const {
    const size_t count = keyframes.size();
    if (count < 2 || index >= count) return 0.0;
    const auto slope = [this](size_t a, size_t b) {
        const double span = keyframes[b].time - keyframes[a].time;
        return span > 1e-9 ? (keyframes[b].value - keyframes[a].value) / span : 0.0;
    };
    if (index == 0) return slope(0, 1);
    if (index + 1 == count) return slope(count - 2, count - 1);
    const double before = slope(index - 1, index);
    const double after = slope(index, index + 1);
    if (before * after <= 0.0) return 0.0;
    const double central = slope(index - 1, index + 1);
    const double limit = 3.0 * std::min(std::abs(before), std::abs(after));
    return std::clamp(central, -limit, limit);
}

double AnimationCurve::outgoingSlope(size_t index, double secant) const {
    const Keyframe& key = keyframes[index];
    switch (key.mode) {
    case InterpolationMode::Bezier: {
        const double dx = std::abs(key.handleOutX) > 1e-5 ? std::abs(key.handleOutX) : 0.1;
        return key.handleOutY / dx;
    }
    case InterpolationMode::AutoBezier:
        return autoSlope(index);
    case InterpolationMode::Linear:
    case InterpolationMode::Step:
        break;
    }
    return secant;
}

double AnimationCurve::incomingSlope(size_t index, double secant) const {
    const Keyframe& key = keyframes[index];
    switch (incomingMode(index)) {
    case InterpolationMode::Bezier: {
        const double dx = std::abs(key.handleInX) > 1e-5 ? std::abs(key.handleInX) : 0.1;
        return key.handleInY / dx;
    }
    case InterpolationMode::AutoBezier:
        return autoSlope(index);
    case InterpolationMode::Linear:
    case InterpolationMode::Step:
        break;
    }
    return secant;
}

double AnimationCurve::evaluate(double time) const {
    if (keyframes.empty()) {
        return defaultValue;
    }
    if (time <= keyframes.front().time) {
        return keyframes.front().value;
    }
    if (time >= keyframes.back().time) {
        return keyframes.back().value;
    }
    Keyframe probe;
    probe.time = time;
    auto it = std::upper_bound(keyframes.begin(), keyframes.end(), probe);
    if (it == keyframes.begin()) {
        return keyframes.front().value;
    }
    const size_t second = static_cast<size_t>(it - keyframes.begin());
    const size_t first = second - 1;
    const Keyframe& k1 = keyframes[first];
    const Keyframe& k2 = keyframes[second];
    const double duration = k2.time - k1.time;
    if (duration <= 0.0 || k1.mode == InterpolationMode::Step) {
        return k1.value;
    }
    const double t = (time - k1.time) / duration;
    const InterpolationMode in = incomingMode(second);
    if (k1.mode == InterpolationMode::Linear && in == InterpolationMode::Linear) {
        return k1.value + t * (k2.value - k1.value);
    }
    // Cubic Hermite between the two keyframes with the slope each side asks
    // for: linear sides keep the straight line's slope, Bezier sides their
    // handle's (flat: an ease), Auto Bezier the neighbours'. The same as a
    // Bezier curve with handles one third of the way along.
    const double secant = (k2.value - k1.value) / duration;
    const double m1 = outgoingSlope(first, secant) * duration;
    const double m2 = incomingSlope(second, secant) * duration;
    const double t2 = t * t;
    const double t3 = t2 * t;
    const double h00 = 2.0 * t3 - 3.0 * t2 + 1.0;
    const double h10 = t3 - 2.0 * t2 + t;
    const double h01 = -2.0 * t3 + 3.0 * t2;
    const double h11 = t3 - t2;
    return h00 * k1.value + h10 * m1 + h01 * k2.value + h11 * m2;
}
