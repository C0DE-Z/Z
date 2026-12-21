#ifndef KEYFRAME_H
#define KEYFRAME_H

#include <algorithm>
#include <cstddef>
#include <vector>

// how a value travels between keyframes. stored in project files as its
// number: never reorder
enum class InterpolationMode {
    Linear,     // constant speed
    Step,       // hold: the value stays until the next keyframe
    Bezier,     // eased with the keyframe's handles (flat by default)
    AutoBezier  // a smooth speed through the keyframe, set from its neighbours
};

// temporal interpolation commands (keyframe context menu)
enum class KeyframeInterpolation {
    Linear,      // in and out
    Bezier,      // in and out, flat handles: eases into and out of the keyframe
    AutoBezier,  // in and out
    Hold,        // out: holds the value until the next keyframe
    EaseIn,      // in: slows down into the keyframe
    EaseOut,     // out: speeds up away from it
    Count
};

struct Keyframe {
    double time = 0.0;
    double value = 0.0;
    // outgoing interpolation: how the value travels to the next keyframe
    InterpolationMode mode = InterpolationMode::Linear;
    // an unset incoming mode inherits the previous key's outgoing mode
    bool hasInMode = false;
    InterpolationMode inMode = InterpolationMode::Linear;
    // bezier handles; the slope at the keyframe is Y / |X| (value per second)
    double handleInX = -0.1;
    double handleInY = 0.0;
    double handleOutX = 0.1;
    double handleOutY = 0.0;

    bool operator<(const Keyframe& other) const {
        return time < other.time;
    }
};

class AnimationCurve {
public:
    AnimationCurve() : defaultValue(0.0) {}
    AnimationCurve(double defaultVal) : defaultValue(defaultVal) {}

    // a keyframe at `time` (within 1 ms) with `value`: an existing keyframe
    // keeps its interpolation, a new one is linear
    void insertKeyframe(double time, double value);
    // the same, setting the keyframe's outgoing mode
    void insertKeyframe(double time, double value, InterpolationMode mode);
    void removeKeyframeAt(double time, double tolerance = 0.01);
    bool moveKeyframe(double fromTime, double toTime, double tolerance = 0.01);
    bool setInterpolationAt(double time, InterpolationMode mode, double tolerance = 0.01);
    bool hasKeyframeAt(double time, double tolerance = 0.01) const;
    void clear();

    // temporal interpolation commands on keyframe `index` (or the keyframe at
    // `time`). the neighbouring keyframes' own sides stay as they are
    bool applyInterpolation(size_t index, KeyframeInterpolation command);
    bool applyInterpolationAt(double time, KeyframeInterpolation command, double tolerance = 0.01);
    // the effective incoming mode of keyframe `index` (hold counts as linear)
    InterpolationMode incomingMode(size_t index) const;
    // the command that describes keyframe `index`; false when its sides
    // match none of them (for example ease in with auto bezier out)
    bool describe(size_t index, KeyframeInterpolation& command) const;
    // index of the keyframe at `time`, or -1
    int indexAt(double time, double tolerance = 0.01) const;

    void setDefaultValue(double val) { defaultValue = val; }
    double getDefaultValue() const { return defaultValue; }

    double evaluate(double time) const;
    const std::vector<Keyframe>& getKeyframes() const { return keyframes; }
    std::vector<Keyframe>& getKeyframes() { return keyframes; }

    static const char* commandName(KeyframeInterpolation command);

private:
    std::vector<Keyframe> keyframes;
    double defaultValue;

    // slopes (value per second) of the segment's ends
    double outgoingSlope(size_t index, double secant) const;
    double incomingSlope(size_t index, double secant) const;
    double autoSlope(size_t index) const;
};

#endif
