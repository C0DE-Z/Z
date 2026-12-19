#include "test_checks.h"
#include "core/cliptime.h"
#include "core/clipenvelope.h"
#include "core/project.h"
#include "core/timelineedit.h"

#include <QCoreApplication>
#include <QTemporaryDir>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>

namespace {
using ZTest::check;
using ZTest::failures;

bool near(double a, double b, double tolerance = 1e-9) {
    return std::abs(a - b) <= tolerance;
}

ProjectClip makeClip(const std::string& id, double timelineStart, double sourceStart, double duration) {
    ProjectClip c;
    c.id = id;
    c.mediaId = "m";
    c.filePath = "media.mp4";
    c.timelineStart = timelineStart;
    c.sourceStart = sourceStart;
    c.sourceDuration = duration;
    return c;
}

TimelineTrack makeTrack(int id, TimelineTrackType type) {
    TimelineTrack t;
    t.id = id;
    t.type = type;
    t.name = "T" + std::to_string(id);
    return t;
}

// Source time and gain heard at timeline time t from whichever clip covers it.
struct Heard {
    bool covered = false;
    double source = 0.0;
    double gain = 0.0;
};

Heard heardAt(const std::vector<ProjectClip>& clips, double t) {
    for (const auto& c : clips) {
        if (t >= c.timelineStart && t < c.timelineStart + c.sourceDuration) {
            const ClipEnvelope env = c.envelope();
            const double local = t - c.timelineStart;
            return {true, env.map.sourceAt(local), env.gain(local)};
        }
    }
    return {};
}

void testMapping() {
    const ClipTimeMap identity(5.0, 10.0, ClipSpeed{});
    check(identity.identity() && near(identity.sourceAt(3.0), 8.0) && near(identity.sourceSpan(), 10.0),
          "1x: source = in-point + local time");

    ClipSpeed twice;
    twice.speed = 2.0;
    const ClipTimeMap fast(5.0, 4.0, twice);
    check(near(fast.sourceAt(1.5), 8.0) && near(fast.sourceSpan(), 8.0) && near(fast.localAt(13.0), 4.0),
          "2x: twice the footage per timeline second");
    check(near(ClipTime::durationForSpan(5.0, 8.0, twice), 4.0), "2x: 8 s of footage lasts 4 s");
    ClipSpeed quarter;
    quarter.speed = 0.25;
    check(near(ClipTime::durationForSpan(0.0, 2.0, quarter), 8.0), "0.25x: 2 s of footage lasts 8 s");

    // Linear ramp 1x -> 2x across source 10..20 s: U(20) = ln(2) / 0.1.
    ClipSpeed ramp;
    ramp.points = {{10.0, 1.0}, {20.0, 2.0}};
    const double rampDuration = ClipTime::durationForSpan(10.0, 10.0, ramp);
    check(near(rampDuration, std::log(2.0) / 0.1, 1e-12), "ramp duration matches the closed-form integral");
    const ClipTimeMap rampMap(10.0, rampDuration, ramp);
    check(near(rampMap.sourceEnd(), 20.0, 1e-9), "ramp map ends where the footage ends");
    bool inverse = true;
    bool monotonic = true;
    double previous = -1.0;
    for (int i = 0; i <= 400; ++i) {
        const double u = rampDuration * i / 400.0;
        const double s = rampMap.sourceAt(u);
        inverse = inverse && near(rampMap.localAt(s), u, 1e-9);
        monotonic = monotonic && s > previous;
        previous = s;
    }
    check(inverse, "ramp: localAt(sourceAt(u)) == u");
    check(monotonic, "ramp: source time strictly increases (no jumps back)");
    check(near(rampMap.speedAt(0.0), 1.0, 1e-9) && near(rampMap.speedAt(rampDuration), 2.0, 1e-9),
          "ramp: speed at the ends equals the points");

    // Slow into a moment, hold slow motion, ramp back up: continuous mapping.
    ClipSpeed curve;
    curve.points = {{0.0, 1.0}, {2.0, 0.25}, {3.0, 0.25}, {4.0, 1.0}, {6.0, 3.0}};
    const double curveDuration = ClipTime::durationForSpan(0.0, 8.0, curve);
    const ClipTimeMap curveMap(0.0, curveDuration, curve);
    bool continuous = true;
    for (int i = 0; i < 4000; ++i) {
        const double u = curveDuration * i / 4000.0;
        const double step = curveDuration / 4000.0;
        const double ds = curveMap.sourceAt(u + step) - curveMap.sourceAt(u);
        continuous = continuous && ds > 0.0 && ds <= 3.0 * step * (1.0 + 1e-9);
    }
    check(continuous, "multi-point curve: no discontinuities, speed within its points");
    check(near(curveMap.sourceAt(curveDuration), 8.0, 1e-9), "multi-point curve covers the whole range");
    // The hold: one timeline second covers a quarter second of footage.
    const double holdStart = curveMap.localAt(2.0);
    check(near(curveMap.sourceAt(holdStart + 1.0) - 2.0, 0.25, 1e-9), "hold section plays at 0.25x");

    // Reverse: same footage backwards.
    ClipSpeed back;
    back.reverse = true;
    const ClipTimeMap reversed(5.0, 4.0, back);
    check(near(reversed.sourceAt(0.0), 9.0) && near(reversed.sourceAt(4.0), 5.0) && near(reversed.localAt(8.0), 1.0),
          "reverse: starts at the end of the range");
    check(reversed.speedAt(1.0) < 0.0, "reverse: negative speed");
}

void testEnvelope() {
    ProjectClip c = makeClip("c", 0.0, 0.0, 4.0);
    c.volume = ClipGain::dbToLinear(-6.0);
    check(near(c.envelope().gain(2.0), 0.501187, 1e-6), "-6 dB static volume = 0.501 amplitude");
    c.volume = 1.0;
    c.fadeIn = 1.0;
    c.fadeOut = 2.0;
    const ClipEnvelope linear = c.envelope();
    check(near(linear.gain(0.0), 0.0) && near(linear.gain(0.5), 0.5) && near(linear.gain(1.0), 1.0),
          "linear fade in: silence -> half -> full level");
    check(near(linear.gain(3.0), 0.5) && near(linear.gain(4.0), 0.0), "linear fade out ends in silence");
    c.fadeInShape = FadeShape::EqualPower;
    check(near(c.envelope().gain(0.5), std::sqrt(0.5), 1e-12), "equal-power fade: -3 dB at the midpoint");

    ProjectClip k = makeClip("k", 0.0, 10.0, 4.0);
    k.gainKeys = {{11.0, 0.0}, {13.0, -12.0}};
    const ClipEnvelope keyed = k.envelope();
    check(near(keyed.levelDb(1.0), 0.0) && near(keyed.levelDb(2.0), -6.0) && near(keyed.levelDb(3.5), -12.0),
          "keys interpolate in dB and hold after the last key");
    check(near(keyed.levelDb(0.0), 0.0), "keys hold before the first key");
    k.gainKeys[0].smooth = true;
    check(near(k.envelope().levelDb(2.0), -6.0, 1e-12) && k.envelope().levelDb(1.5) > -3.0 + 1e-6,
          "smooth keys ease (slower start than a straight line)");
    // Keys are pinned to footage: at 2x the same dB value arrives twice as early.
    k.speed.speed = 2.0;
    k.sourceDuration = 2.0;
    check(near(k.envelope().levelDb(1.0), -6.0), "keys follow the footage under a speed change");
}

void testSplitPreservesSound() {
    ProjectClip c = makeClip("c", 2.0, 10.0, 6.0);
    c.speed.points = {{10.0, 0.5}, {14.0, 2.0}};
    c.sourceDuration = ClipTime::durationForSpan(10.0, 8.0, c.speed);
    c.fadeIn = 2.0;
    c.fadeOut = 1.5;
    c.fadeOutShape = FadeShape::EqualPower;
    c.gainKeys = {{12.0, -3.0}, {15.0, -9.0, true}};
    const double cut = c.timelineStart + 1.2; // inside the fade in
    for (bool reverse : {false, true}) {
        ProjectClip original = c;
        original.speed.reverse = reverse;
        std::vector<TimelineTrack> tracks{makeTrack(1, TimelineTrackType::Audio)};
        tracks[0].clips = {original};
        check(splitLinkedClips(tracks, "c", cut), reverse ? "split reversed clip" : "split ramped clip");
        bool same = tracks[0].clips.size() == 2;
        for (int i = 0; i < 2000 && same; ++i) {
            const double t = original.timelineStart + original.sourceDuration * (i + 0.5) / 2000.0;
            const Heard before = heardAt({original}, t);
            const Heard after = heardAt(tracks[0].clips, t);
            same = after.covered && near(before.source, after.source, 1e-7) && near(before.gain, after.gain, 1e-9);
        }
        check(same, reverse ? "reversed split: same footage and gain everywhere"
                            : "ramped split inside a fade: same footage and gain everywhere");
    }
    // A cut inside the fade out keeps the left half's remnant.
    ProjectClip f = makeClip("f", 0.0, 0.0, 4.0);
    f.fadeOut = 2.0;
    std::vector<TimelineTrack> tracks{makeTrack(1, TimelineTrackType::Audio)};
    tracks[0].clips = {f};
    splitLinkedClips(tracks, "f", 3.0);
    const ProjectClip& left = tracks[0].clips[0];
    const ProjectClip& right = tracks[0].clips[1];
    check(near(left.fadeOut, 2.0) && near(left.fadeOutOutside, 1.0) && near(right.fadeOut, 2.0) && right.fadeIn == 0.0,
          "fade out remnant: left half continues the ramp, right half ends it");
    ProjectClip g = makeClip("g", 0.0, 0.0, 4.0);
    g.fadeIn = 0.5;
    g.fadeOut = 0.5;
    tracks[0].clips = {g};
    splitLinkedClips(tracks, "g", 2.0);
    check(tracks[0].clips[0].fadeOut == 0.0 && tracks[0].clips[1].fadeIn == 0.0,
          "split away from the fades leaves no extra fades at the cut");
}

void testSplitPreservesPicture() {
    ProjectClip original = makeClip("anim", 1.0, 3.0, 6.0);
    auto& opacity = original.transform.curves[ClipTransform::Opacity];
    opacity.insertKeyframe(0.0, 10.0, InterpolationMode::Bezier);
    opacity.insertKeyframe(6.0, 90.0);
    opacity.getKeyframes().front().handleOutY = 1.5;
    ClipMask mask;
    mask.id = "shape";
    mask.shapeType = MaskShapeType::Polygon;
    mask.points = MaskPath::rectanglePoints();
    mask.posXCurve.insertKeyframe(0.0, 0.25, InterpolationMode::AutoBezier);
    mask.posXCurve.insertKeyframe(3.0, 0.50, InterpolationMode::AutoBezier);
    mask.posXCurve.insertKeyframe(6.0, 0.90);
    mask.opacityCurve.insertKeyframe(0.0, 0.1, InterpolationMode::Step);
    mask.opacityCurve.insertKeyframe(2.0, 0.4, InterpolationMode::Linear);
    mask.opacityCurve.insertKeyframe(5.0, 1.0);
    auto end = mask.points;
    end.front().x += 0.2f;
    MaskPath::setKeyframe(mask.pathKeyframes, 0.0, mask.points, InterpolationMode::Bezier);
    MaskPath::setKeyframe(mask.pathKeyframes, 6.0, end);
    original.masks.push_back(mask);

    for (int variant = 0; variant < 3; ++variant) {
        original.speed.reverse = variant == 1;
        if (variant == 2) original.speed.points = {{3.0, 0.5}, {6.0, 1.0}, {9.0, 2.0}};
        original.sourceDuration = ClipTime::durationForSpan(3.0, 6.0, original.speed);
        auto& project = Project::instance();
        project.clear();
        auto& tracks = project.getTracks();
        tracks.push_back(makeTrack(1, TimelineTrackType::Video));
        tracks[0].clips.push_back(original);
        for (double key : {2.0, 1.25, 4.75}) {
            check(splitClipsAt(tracks, original.timelineAtContent(key)).size() == 1, "one picture cut");
        }
        project.fromJson(project.toJson());
        if (tracks.size() != 1 || tracks[0].clips.size() != 4) {
            check(false, "reopen all four animated pieces");
            continue;
        }
        double motion = 0, automatic = 0, hold = 0, path = 0;
        for (const auto& piece : tracks[0].clips) {
            if (piece.masks.size() != 1) {
                check(false, "each piece has its own mask");
                continue;
            }
            const auto& shape = piece.masks.front();
            for (int sample = 0; sample < 100; ++sample) {
                const double t = piece.timelineStart + piece.sourceDuration * (sample + 0.5) / 100.0;
                const double before = original.contentAtTimeline(t);
                const double after = piece.contentAtTimeline(t);
                motion = std::max(motion, std::abs(opacity.evaluate(before) - piece.transform.at(ClipTransform::Opacity, after)));
                automatic = std::max(automatic, std::abs(mask.posXCurve.evaluate(before) - shape.posXCurve.evaluate(after)));
                hold = std::max(hold, std::abs(mask.opacityCurve.evaluate(before) - shape.opacityCurve.evaluate(after)));
                const auto points = shape.evalPoints(after);
                path = points.empty() ? 1.0 : std::max(path, std::abs(double(mask.evalPoints(before).front().x) - points.front().x));
            }
        }
        std::printf("[ANIMATION] mode=%d max errors: opacity %.9f, auto %.9f, hold %.9f, path %.9f\n",
                    variant, motion, automatic, hold, path);
        check(motion < 1e-7, "repeated cuts preserve curved opacity and custom handles");
        check(automatic < 1e-8, "cuts retain automatic tangents");
        check(hold < 1e-8, "a cut on a key keeps its outgoing interpolation, not the preceding hold");
        check(path < 1e-6, "a moving mask does not ease in again after every cut");
        project.clear();
    }
}

void testNonDestructiveInPoint() {
    auto original = makeClip("trim", 1.0, 0.0, 5.0);
    original.useClipEffects = true;
    original.effects.emplace_back().startOffset = 3.0;
    auto& opacity = original.transform.curves[ClipTransform::Opacity];
    opacity.insertKeyframe(0.0, 0.0);
    opacity.insertKeyframe(1.0, 75.0);
    opacity.insertKeyframe(4.0, 100.0);
    auto& mask = original.masks.emplace_back();
    mask.id = "box";
    mask.points = MaskPath::rectanglePoints();
    MaskPath::setKeyframe(mask.pathKeyframes, 0.0, {}, InterpolationMode::Step);
    MaskPath::setKeyframe(mask.pathKeyframes, 1.0, mask.points);
    std::vector<TimelineTrack> tracks{makeTrack(1, TimelineTrackType::Video)};
    tracks.front().clips.push_back(original);
    const auto& cut = tracks.front().clips.front();
    const auto media = [](const ProjectClip&) { return 10.0; };
    using namespace TimelineEdit;
    check(trimClips(tracks, {"trim"}, TrimEdge::Left, 2.0, media).ok && near(cut.effects.front().startOffset, 1.0),
          "a delayed effect stays on its footage after trimming the head");
    check(trimClips(tracks, {"trim"}, TrimEdge::Left, -2.0, media).ok &&
          near(cut.transform.at(ClipTransform::Opacity, 0.25), opacity.evaluate(0.25)) &&
          cut.masks.front().evalPoints(0.25).empty() && !cut.masks.front().evalPoints(1.5).empty(),
          "re-extending a trim reveals the original motion and mask visibility");
    check(slipClips(tracks, {"trim"}, -1.0, media).ok && near(cut.effects.front().startOffset, 2.0),
          "slipping an effect moves its offset by the actual source displacement");

    auto& project = Project::instance();
    for (const double removed : {3.0, 4.0}) {
        project.clear();
        auto& rows = project.getTracks();
        rows.push_back(makeTrack(1, TimelineTrackType::Video));
        auto& item = rows[0].clips.emplace_back(original);
        item.effects[0].instanceId = "later";
        item.effects.emplace_back().instanceId = "all";
        check(trimClips(rows, {"trim"}, TrimEdge::Left, removed, media).ok, "trim up to or beyond a delayed effect");
        project.fromJson(project.toJson());
        const auto restored = trimClips(rows, {"trim"}, TrimEdge::Left, -removed, media);
        const auto* back = clipById(rows, "trim");
        check(restored.ok && back && back->effects.size() == 2 && near(back->effects[0].startOffset, 3.0) &&
              near(back->effects[1].startOffset, 0.0), "reopen and extend: delayed and whole-clip effects stay distinct");
        check(back && back->masks.size() == 1 && back->masks[0].evalPoints(0.25).empty() &&
              !back->masks[0].evalPoints(1.5).empty(), "negative visibility keys survive reopening and extension");
    }
    project.clear();
}

void testTrim() {
    const auto noMedia = [](const ProjectClip&) { return 0.0; };
    const auto media20 = [](const ProjectClip&) { return 20.0; };
    ProjectClip c = makeClip("c", 1.0, 4.0, 3.0);
    c.speed.speed = 2.0;
    ClipMask mask;
    mask.posXCurve.insertKeyframe(4.0, 0.7); // content time 4 s = source 8 s
    c.masks = {mask};
    std::vector<TimelineTrack> tracks{makeTrack(1, TimelineTrackType::Video)};
    tracks[0].clips = {c};
    const ClipMask maskBefore = mask;
    TimelineEdit::trimClips(tracks, {"c"}, TimelineEdit::TrimEdge::Left, 0.5, noMedia);
    const ProjectClip& trimmed = tracks[0].clips[0];
    check(near(trimmed.sourceStart, 5.0) && near(trimmed.timelineStart, 1.5) && near(trimmed.sourceDuration, 2.5),
          "2x left trim: 0.5 s on the timeline removes 1 s of footage");
    check(near(trimmed.masks[0].posXCurve.getKeyframes().back().time, 3.0, 1e-9), "mask key stays on its footage");
    check(near(trimmed.sourceAtTimeline(2.0), c.sourceAtTimeline(2.0), 1e-12), "trim keeps the timeline->source mapping");
    // Extending the right edge is limited by the media (20 s): 2x from source 5 => 7.5 s on the timeline.
    TimelineEdit::trimClips(tracks, {"c"}, TimelineEdit::TrimEdge::Right, 100.0, media20);
    check(near(tracks[0].clips[0].sourceDuration, 7.5, 1e-9), "right trim stops at the end of the media (speed aware)");

    ProjectClip r = makeClip("r", 0.0, 4.0, 4.0);
    r.speed.reverse = true;
    tracks[0].clips = {r};
    TimelineEdit::trimClips(tracks, {"r"}, TimelineEdit::TrimEdge::Left, 1.0, noMedia);
    check(near(tracks[0].clips[0].sourceStart, 4.0) && near(tracks[0].clips[0].sourceAtTimeline(1.0), 7.0),
          "reversed left trim removes the end of the range");
    TimelineEdit::trimClips(tracks, {"r"}, TimelineEdit::TrimEdge::Right, 10.0, noMedia);
    check(near(tracks[0].clips[0].sourceStart, 0.0, 1e-9), "reversed right extension stops at the media start");
}

void testRetime() {
    std::vector<TimelineTrack> tracks{makeTrack(1, TimelineTrackType::Video), makeTrack(2, TimelineTrackType::Audio)};
    ProjectClip v = makeClip("v", 0.0, 0.0, 4.0);
    v.linkId = "L";
    ProjectClip a = makeClip("a", 0.0, 0.0, 4.0);
    a.linkId = "L";
    ProjectClip nextV = makeClip("v2", 4.0, 10.0, 2.0);
    nextV.linkId = "M";
    ProjectClip nextA = makeClip("a2", 4.0, 10.0, 2.0);
    nextA.linkId = "M";
    AppliedEffect effect;
    effect.pluginId = "fx";
    ShaderParameter parameter;
    parameter.name = "amount";
    parameter.curve.insertKeyframe(2.0, 1.0); // footage at 2 s
    effect.parameters = {parameter};
    v.effects = {effect};
    v.useClipEffects = true;
    tracks[0].clips = {v, nextV};
    tracks[1].clips = {a, nextA};
    ClipSpeed half;
    half.speed = 0.5;
    auto result = TimelineEdit::setClipSpeeds(tracks, {{"v", half}, {"a", half}}, true);
    check(result.ok, "slow a linked pair to 0.5x");
    check(near(TimelineEdit::clipById(tracks, "v")->sourceDuration, 8.0) && near(TimelineEdit::clipById(tracks, "a")->sourceDuration, 8.0),
          "0.5x doubles the duration of both linked clips");
    check(near(TimelineEdit::clipById(tracks, "v2")->timelineStart, 8.0) && near(TimelineEdit::clipById(tracks, "a2")->timelineStart, 8.0),
          "ripple moves the next linked pair together");
    check(near(TimelineEdit::clipById(tracks, "v")->effects[0].parameters[0].curve.getKeyframes()[0].time, 4.0),
          "effect key stays on its footage (2 s of footage now plays at 4 s)");

    // Keep audio at its original speed: the video speeds up, nothing overlaps.
    ClipSpeed twice;
    twice.speed = 2.0;
    result = TimelineEdit::setClipSpeeds(tracks, {{"v", twice}}, true);
    check(result.ok && near(TimelineEdit::clipById(tracks, "v")->sourceDuration, 2.0) &&
          near(TimelineEdit::clipById(tracks, "a")->sourceDuration, 8.0) &&
          near(TimelineEdit::clipById(tracks, "v2")->timelineStart, 8.0),
          "video alone at 2x: audio keeps its length, later clips stay (no overlap)");

    // Without ripple a slower clip may not run into the next one.
    result = TimelineEdit::setClipSpeeds(tracks, {{"v2", ClipSpeed{0.25, {}, false}}}, false);
    check(result.ok, "slowing the last clip needs no room");
    result = TimelineEdit::setClipSpeeds(tracks, {{"v", ClipSpeed{0.1, {}, false}}}, false);
    check(!result.ok && near(TimelineEdit::clipById(tracks, "v")->sourceDuration, 2.0),
          "without ripple an overlapping change is rejected and nothing changes");
}

void testAdjacentSpeedChanges() {
    using namespace TimelineEdit;
    const auto row = makeTrack(1, TimelineTrackType::Video);
    const auto head = makeClip("head", 0.0, 0.0, 2.0);
    const auto middle = makeClip("middle", 2.0, 2.0, 2.0);
    auto tail = makeClip("tail", 4.0, 4.0, 2.0);
    const auto reset = [&] {
        std::vector<TimelineTrack> tracks{row};
        tracks[0].clips = {head, middle, tail};
        return tracks;
    };
    const ClipSpeed slow{0.5};
    const ClipSpeed fast{2.0};
    auto tracks = reset();
    auto result = setClipSpeeds(tracks, {{"head", slow}, {"middle", fast}}, true);
    check(result.ok && near(clipById(tracks, "middle")->timelineStart, 4.0) && near(clipById(tracks, "tail")->timelineStart, 5.0),
          "speed ripple carries later selected clips as well as the tail");
    tracks = reset();
    result = setClipSpeeds(tracks, {{"head", slow}, {"middle", fast}}, false);
    check(!result.ok && near(tracks.front().clips.front().sourceDuration, 2.0),
          "without ripple, selected neighbours also block an overlap");
    tracks = reset();
    tracks.front().clips.back().linkId = "pair";
    tracks.push_back(makeTrack(2, TimelineTrackType::Audio));
    auto sound = tail;
    sound.id = "sound";
    sound.linkId = "pair";
    tracks[1].clips = {sound};
    tracks[1].locked = true;
    result = setClipSpeeds(tracks, {{"head", slow}}, true);
    check(!result.ok && !result.error.empty() && near(clipById(tracks, "sound")->timelineStart, 4.0) &&
          near(clipById(tracks, "middle")->timelineStart, 2.0) && near(clipById(tracks, "head")->sourceDuration, 2.0),
          "speed ripple cannot move a later clip's locked partner or partially change the edit");
}

void testLongSpeedRipple() {
    constexpr int pairs = 1000;
    std::vector<TimelineTrack> tracks{makeTrack(1, TimelineTrackType::Video), makeTrack(2, TimelineTrackType::Audio)};
    std::map<std::string, ClipSpeed> speeds;
    for (int i = 0; i <= pairs; ++i) {
        const auto tag = std::to_string(i);
        auto v = makeClip("v" + tag, i, i, 1.0);
        auto a = makeClip("a" + tag, i, i, 1.0);
        v.linkId = a.linkId = "pair" + tag;
        v.useClipEffects = true;
        AppliedEffect effect;
        ShaderParameter parameter;
        parameter.curve.insertKeyframe(i + 0.5, 0.25);
        effect.parameters = {parameter};
        v.effects = {effect};
        if (i < pairs) {
            speeds[v.id] = speeds[a.id] = ClipSpeed{i % 2 == 0 ? 0.5 : 2.0};
            ProjectTransition cut;
            cut.id = "cut" + tag;
            cut.leftClipId = v.id;
            cut.rightClipId = "v" + std::to_string(i + 1);
            cut.cutTime = i + 1.0;
            cut.duration = 0.2;
            tracks[0].transitions.push_back(cut);
        }
        tracks[0].clips.push_back(std::move(v));
        tracks[1].clips.push_back(std::move(a));
    }
    const auto start = std::chrono::steady_clock::now();
    const auto result = TimelineEdit::setClipSpeeds(tracks, speeds, true);
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
    std::printf("[RIPPLE] %d linked pairs with transitions and effect keys: %.3f ms\n", pairs, elapsed.count());
    check(result.ok, "retime a long selection of linked clips");
    double next = 0.0;
    int wrong = 0;
    for (int i = 0; i <= pairs; ++i) {
        const auto& v = tracks[0].clips[i];
        const auto& a = tracks[1].clips[i];
        const double duration = i == pairs ? 1.0 : (i % 2 == 0 ? 2.0 : 0.5);
        const auto& keys = v.effects[0].parameters[0].curve.getKeyframes();
        if (v.linkId != a.linkId || !near(v.timelineStart, next) || !near(a.timelineStart, next) ||
            !near(v.sourceDuration, duration) || !near(a.sourceDuration, duration) ||
            keys.size() != 1 || !near(keys.front().time, next + duration / 2.0)) ++wrong;
        next += duration;
        if (i < pairs && !near(tracks[0].transitions[i].cutTime, next)) ++wrong;
    }
    check(wrong == 0, "all linked rows, transitions, effect keys and the unselected tail stay aligned");
}

void testParallelSpeedRipple() {
    for (const double rate : {0.5, 2.0}) {
        std::vector<TimelineTrack> tracks{makeTrack(1, TimelineTrackType::Video), makeTrack(2, TimelineTrackType::Audio)};
        tracks[0].clips = {makeClip("v", 0, 0, 2), makeClip("nextV", 2, 2, 2)};
        tracks[1].clips = {makeClip("a", 0, 0, 2), makeClip("nextA", 2, 2, 2)};
        tracks[0].clips.back().linkId = tracks[1].clips.back().linkId = "next";
        auto unequal = tracks;
        const auto mixed = TimelineEdit::setClipSpeeds(unequal, {{"v", ClipSpeed{rate}}, {"a", ClipSpeed{rate * 1.5}}}, true);
        check(mixed.ok && near(unequal[0].clips.back().timelineStart, 2.0 / rate) &&
              near(unequal[1].clips.back().timelineStart, 2.0 / rate),
              "the longer retimed row sets the shared cut, regardless of direction");
        const auto result = TimelineEdit::setClipSpeeds(tracks, {{"v", ClipSpeed{rate}}, {"a", ClipSpeed{rate}}}, true);
        check(result.ok && near(tracks[0].clips.back().timelineStart, 2.0 / rate) &&
              near(tracks[1].clips.back().timelineStart, 2.0 / rate),
              "retiming two parallel unlinked clips moves the next linked pair once, not twice");
    }
}

void testPersistence() {
    QTemporaryDir dir;
    auto& project = Project::instance();
    project.clear();
    TimelineTrack audio = makeTrack(1, TimelineTrackType::Audio);
    audio.solo = true;
    audio.height = 90;
    ProjectClip c = makeClip("c", 1.0, 2.0, 3.0);
    c.gainKeys = {{2.5, -4.0, true}, {3.5, -10.0}};
    c.fadeInShape = FadeShape::EqualPower;
    c.fadeIn = 0.4;
    c.fadeOutOutside = 0.25;
    c.fadeOut = 0.5;
    c.speed.points = {{2.0, 0.5}, {4.0, 1.5}};
    c.speed.reverse = true;
    c.preservePitch = true;
    audio.clips = {c};
    project.getTracks() = {audio};
    project.setMasterVolume(0.5);
    const std::string path = (dir.path() + "/p.json").toStdString();
    check(project.save(path), "save project with automation and speed");
    project.clear();
    check(project.load(path), "load it back");
    const auto& tracks = project.getTracks();
    const bool ok = tracks.size() == 1 && tracks[0].solo && tracks[0].height == 90 && near(project.getMasterVolume(), 0.5) &&
                    tracks[0].clips.size() == 1 && tracks[0].clips[0].gainKeys == c.gainKeys &&
                    tracks[0].clips[0].speed == ClipTime::sanitized(c.speed) && tracks[0].clips[0].preservePitch &&
                    tracks[0].clips[0].fadeInShape == FadeShape::EqualPower && near(tracks[0].clips[0].fadeOutOutside, 0.25);
    check(ok, "solo, height, master, keys, fades, ramp, reverse and pitch mode round trip");
    project.clear();
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    testMapping();
    testEnvelope();
    testSplitPreservesSound();
    testSplitPreservesPicture();
    testNonDestructiveInPoint();
    testAdjacentSpeedChanges();
    testLongSpeedRipple();
    testParallelSpeedRipple();
    testTrim();
    testRetime();
    testPersistence();
    std::printf(failures == 0 ? "[PASS] clip time tests\n" : "[FAIL] clip time tests: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
