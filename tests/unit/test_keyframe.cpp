// Keyframe curves: linear, hold, Bezier (also as saved by older versions),
// Premiere's Temporal Interpolation commands (Linear, Bezier, Auto Bezier,
// Hold, Ease In, Ease Out) with their exact cubic values, no overshoot from
// Auto Bezier, commands that leave the other side alone, value edits that
// keep the interpolation, and the project-file round trip.
#include "core/keyframe.h"
#include "core/keyframejson.h"

#include <cmath>
#include <cstdio>

namespace {

int failures = 0;

void check(bool condition, const char* what) {
    std::printf("%s %s\n", condition ? "ok:  " : "FAIL:", what);
    if (!condition) ++failures;
}

bool near(double a, double b, double tolerance = 1e-9) {
    return std::abs(a - b) <= tolerance;
}

AnimationCurve ramp() {
    AnimationCurve curve;
    curve.insertKeyframe(0.0, 0.0);
    curve.insertKeyframe(10.0, 100.0);
    return curve;
}

void testBasics() {
    AnimationCurve constant;
    constant.setDefaultValue(42.0);
    check(near(constant.evaluate(0.0), 42.0) && near(constant.evaluate(10.0), 42.0), "no keyframes: the default value");

    AnimationCurve linear = ramp();
    check(near(linear.evaluate(0.0), 0.0) && near(linear.evaluate(5.0), 50.0) && near(linear.evaluate(10.0), 100.0) &&
              near(linear.evaluate(15.0), 100.0) && near(linear.evaluate(-1.0), 0.0),
          "linear: straight line, held before the first and after the last keyframe");

    AnimationCurve step;
    step.insertKeyframe(0.0, 10.0, InterpolationMode::Step);
    step.insertKeyframe(5.0, 20.0, InterpolationMode::Step);
    check(near(step.evaluate(4.99), 10.0) && near(step.evaluate(5.0), 20.0), "hold: the value stays until the next keyframe");

    AnimationCurve edited;
    edited.insertKeyframe(1.0, 10.0);
    edited.insertKeyframe(3.0, 30.0);
    check(edited.moveKeyframe(1.0, 2.0) && edited.hasKeyframeAt(2.0) && edited.setInterpolationAt(2.0, InterpolationMode::Step) &&
              near(edited.evaluate(2.5), 10.0),
          "move a keyframe, then hold from it");
    edited.removeKeyframeAt(2.0, 0.1);
    check(edited.getKeyframes().size() == 1 && near(edited.getKeyframes()[0].time, 3.0), "remove a keyframe");
}

void testCommands() {
    // Bezier as older versions saved it: the first keyframe's mode shaped the
    // whole segment (ease out of it and into the next).
    AnimationCurve legacy;
    legacy.insertKeyframe(0.0, 0.0, InterpolationMode::Bezier);
    legacy.insertKeyframe(10.0, 100.0);
    check(near(legacy.evaluate(2.5), 15.625) && near(legacy.evaluate(5.0), 50.0),
          "a Bezier keyframe from an older project still eases in and out (smoothstep)");

    // Ease In on the second keyframe: y = 100 (-t^3 + t^2 + t), ahead of linear.
    AnimationCurve easeIn = ramp();
    check(easeIn.applyInterpolation(1, KeyframeInterpolation::EaseIn), "Ease In applies");
    check(near(easeIn.evaluate(5.0), 62.5) && near(easeIn.evaluate(10.0), 100.0) &&
              (easeIn.evaluate(10.0) - easeIn.evaluate(9.99)) < 0.001,
          "Ease In: linear speed out of the first keyframe, slowing to a stop at the second (62.5 at mid)");
    // Ease Out on the first keyframe: y = 100 (2t^2 - t^3).
    AnimationCurve easeOut = ramp();
    easeOut.applyInterpolation(0, KeyframeInterpolation::EaseOut);
    check(near(easeOut.evaluate(5.0), 37.5) && easeOut.evaluate(0.01) < 0.001,
          "Ease Out: starts from a standstill, reaches linear speed at the next keyframe (37.5 at mid)");
    AnimationCurve both = ramp();
    both.applyInterpolation(0, KeyframeInterpolation::EaseOut);
    both.applyInterpolation(1, KeyframeInterpolation::EaseIn);
    check(near(both.evaluate(2.5), 15.625) && near(both.evaluate(5.0), 50.0), "Ease Out then Ease In: the S-curve");

    AnimationCurve bezier = ramp();
    bezier.applyInterpolation(0, KeyframeInterpolation::Bezier);
    check(near(bezier.evaluate(5.0), 37.5), "Bezier on a keyframe eases its own sides only (the next keyframe stays linear)");

    // Hold changes the outgoing side only: the ease into the keyframe stays.
    AnimationCurve held;
    held.insertKeyframe(0.0, 0.0);
    held.insertKeyframe(10.0, 100.0);
    held.insertKeyframe(20.0, 0.0);
    held.applyInterpolation(1, KeyframeInterpolation::EaseIn);
    held.applyInterpolation(1, KeyframeInterpolation::Hold);
    check(near(held.evaluate(5.0), 62.5) && near(held.evaluate(15.0), 100.0) && near(held.evaluate(20.0), 0.0),
          "Hold after Ease In: still eases into the keyframe, then holds until the next");

    // A command leaves the neighbours' own sides as they were.
    AnimationCurve pinned;
    pinned.insertKeyframe(0.0, 0.0, InterpolationMode::Bezier); // older project: the segment eases at both ends
    pinned.insertKeyframe(10.0, 100.0);
    pinned.applyInterpolation(0, KeyframeInterpolation::Linear);
    check(near(pinned.evaluate(5.0), 62.5), "Linear on the first keyframe keeps the second keyframe's ease in");

    // Changing a keyframe's value keeps its interpolation.
    AnimationCurve kept = ramp();
    kept.applyInterpolation(1, KeyframeInterpolation::EaseIn);
    kept.insertKeyframe(10.0, 200.0);
    KeyframeInterpolation described = KeyframeInterpolation::Linear;
    check(kept.describe(1, described) && described == KeyframeInterpolation::EaseIn && near(kept.evaluate(5.0), 125.0),
          "a new value at a keyframe keeps its Ease In");
}

void testAutoBezier() {
    AnimationCurve smooth;
    smooth.insertKeyframe(0.0, 0.0);
    smooth.insertKeyframe(1.0, 10.0);
    smooth.insertKeyframe(2.0, 30.0);
    for (size_t i = 0; i < 3; ++i) smooth.applyInterpolation(i, KeyframeInterpolation::AutoBezier);
    // Middle slope (30 - 0) / 2 = 15; first segment from slope 10 to 15.
    check(near(smooth.evaluate(0.5), 4.375), "Auto Bezier: the middle keyframe takes the neighbours' slope (exact value at 0.5 s)");
    const double h = 1e-5;
    const double left = (smooth.evaluate(1.0) - smooth.evaluate(1.0 - h)) / h;
    const double right = (smooth.evaluate(1.0 + h) - smooth.evaluate(1.0)) / h;
    std::printf("      speed into / out of the Auto Bezier keyframe: %.4f / %.4f per second\n", left, right);
    check(std::abs(left - right) < 1e-3 && std::abs(left - 15.0) < 1e-3, "Auto Bezier: no change of speed through the keyframe");

    AnimationCurve peak;
    peak.insertKeyframe(0.0, 0.0);
    peak.insertKeyframe(1.0, 10.0);
    peak.insertKeyframe(2.0, 0.0);
    AnimationCurve steep;
    steep.insertKeyframe(0.0, 0.0);
    steep.insertKeyframe(1.0, 1.0);
    steep.insertKeyframe(2.0, 100.0);
    for (size_t i = 0; i < 3; ++i) {
        peak.applyInterpolation(i, KeyframeInterpolation::AutoBezier);
        steep.applyInterpolation(i, KeyframeInterpolation::AutoBezier);
    }
    double highest = -1e9;
    double lowestSteep = 1e9;
    double highestFirstSegment = -1e9;
    for (int i = 0; i <= 2000; ++i) {
        const double t = i / 1000.0;
        highest = std::max(highest, peak.evaluate(t));
        lowestSteep = std::min(lowestSteep, steep.evaluate(t));
        if (t <= 1.0) highestFirstSegment = std::max(highestFirstSegment, steep.evaluate(t));
    }
    std::printf("      peak curve maximum %.6f (key 10); steep curve first segment %.6f..%.6f (keys 0..1)\n", highest,
                lowestSteep, highestFirstSegment);
    check(near(highest, 10.0, 1e-9) && lowestSteep >= -1e-9 && highestFirstSegment <= 1.0 + 1e-9,
          "Auto Bezier never overshoots: flat at a peak, limited next to a steep segment");
}

void testDescribeAndSave() {
    AnimationCurve curve;
    for (int i = 0; i < 7; ++i) curve.insertKeyframe(i, i * 10.0);
    const KeyframeInterpolation commands[] = {KeyframeInterpolation::Linear, KeyframeInterpolation::Bezier,
                                              KeyframeInterpolation::AutoBezier, KeyframeInterpolation::Hold,
                                              KeyframeInterpolation::EaseIn, KeyframeInterpolation::EaseOut};
    // Each command on the middle keyframe of its own three-keyframe curve.
    bool allDescribed = true;
    for (const KeyframeInterpolation command : commands) {
        AnimationCurve single = ramp();
        single.insertKeyframe(5.0, 50.0);
        single.applyInterpolation(1, command);
        KeyframeInterpolation back = KeyframeInterpolation::Count;
        allDescribed = allDescribed && single.describe(1, back) && back == command;
    }
    check(allDescribed, "every command reads back as itself");
    AnimationCurve mixed = ramp();
    mixed.insertKeyframe(5.0, 50.0);
    mixed.applyInterpolation(1, KeyframeInterpolation::AutoBezier);
    mixed.applyInterpolation(1, KeyframeInterpolation::EaseIn);
    KeyframeInterpolation none = KeyframeInterpolation::Count;
    check(!mixed.describe(1, none), "Ease In with Auto Bezier out matches no single command");

    curve.applyInterpolation(1, KeyframeInterpolation::EaseOut);
    curve.applyInterpolation(3, KeyframeInterpolation::AutoBezier);
    curve.applyInterpolation(5, KeyframeInterpolation::Hold);
    AnimationCurve loaded;
    for (const Keyframe& key : curve.getKeyframes()) KeyframeJson::read(loaded, KeyframeJson::write(key));
    bool same = loaded.getKeyframes().size() == curve.getKeyframes().size();
    for (int i = 0; i <= 600 && same; ++i) same = near(loaded.evaluate(i / 100.0), curve.evaluate(i / 100.0));
    for (size_t i = 0; i < curve.getKeyframes().size() && same; ++i) {
        same = loaded.getKeyframes()[i].hasInMode == curve.getKeyframes()[i].hasInMode &&
               loaded.incomingMode(i) == curve.incomingMode(i) && loaded.getKeyframes()[i].mode == curve.getKeyframes()[i].mode;
    }
    check(same, "interpolation (incoming and outgoing) survives the project file");
    QJsonObject legacyKey;
    legacyKey["time"] = 1.0;
    legacyKey["value"] = 5.0;
    legacyKey["mode"] = 9; // unknown: clamped
    AnimationCurve clamped;
    KeyframeJson::read(clamped, legacyKey);
    check(clamped.getKeyframes().size() == 1 && clamped.getKeyframes()[0].mode == InterpolationMode::AutoBezier &&
              !clamped.getKeyframes()[0].hasInMode,
          "an out-of-range mode is clamped; keyframes without an incoming mode keep the old meaning");
}

} // namespace

int main() {
    testBasics();
    testCommands();
    testAutoBezier();
    testDescribeAndSave();
    std::printf(failures ? "%d FAILURE(S)\n" : "All keyframe tests passed\n", failures);
    return failures ? 1 : 0;
}
