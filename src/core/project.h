#ifndef PROJECT_H
#define PROJECT_H

#include <string>
#include <vector>
#include <map>
#include "core/keyframe.h"
#include "core/maskpath.h"
#include "engine/pluginmanager.h"
#include <QJsonObject>
#include <QJsonArray>

struct AppliedEffect {
    std::string instanceId;
    std::string pluginId;
    // Seconds from the start of the owning clip. Effects added at the
    // playhead affect the rest of that clip only.
    double startOffset = 0.0;
    std::vector<ShaderParameter> parameters;
};

enum class MaskShapeType {
    Rectangle,
    Ellipse,
    Polygon,
    Bezier
};

enum class MaskMode {
    Add,
    Subtract,
    Intersect,
    Difference
};

struct ClipMask {
    std::string id;
    std::string name = "Mask 1";
    MaskShapeType shapeType = MaskShapeType::Rectangle;
    MaskMode mode = MaskMode::Add;
    bool enabled = true;
    bool inverted = false;
    bool closed = true;

    // Transform & Feather properties (base values)
    double posX = 0.5; // normalized center (0..1)
    double posY = 0.5;
    double scaleX = 1.0;
    double scaleY = 1.0;
    double rotation = 0.0; // degrees
    double feather = 6.0;  // pixels
    double opacity = 1.0;  // 0..1
    double expansion = 0.0; // pixels

    // Keyframe curves for animating properties over clip local time
    AnimationCurve posXCurve;
    AnimationCurve posYCurve;
    AnimationCurve scaleXCurve;
    AnimationCurve scaleYCurve;
    AnimationCurve rotationCurve;
    AnimationCurve featherCurve;
    AnimationCurve opacityCurve;
    AnimationCurve expansionCurve;

    // Control vertices. When pathKeyframes is non-empty the animated path
    // replaces these base vertices (see MaskPath::evaluate).
    std::vector<MaskPoint> points;
    std::vector<MaskPathKeyframe> pathKeyframes;

    // Targeting: empty = all effects on clip
    std::vector<std::string> targetEffectIds;
    bool maskSourceClip = false; // if true, masks the source video clip itself
    // Inverts what the mask does to its target: for effects, effects are
    // blocked inside the mask instead of limited to it; for the clip, the
    // mask area is removed instead of kept (the opposite of a cut-out).
    bool excludeRegion = false;

    double evalProp(const AnimationCurve& curve, double defaultVal, double localTime) const {
        return curve.getKeyframes().empty() ? defaultVal : curve.evaluate(localTime);
    }
    std::vector<MaskPoint> evalPoints(double localTime, bool* topologyHeld = nullptr) const {
        return MaskPath::evaluate(pathKeyframes, points, localTime, topologyHeld);
    }
    // Rectangle and ellipse masks are parametric; only path shapes expose vertices.
    bool hasEditablePath() const {
        return shapeType == MaskShapeType::Polygon || shapeType == MaskShapeType::Bezier;
    }
    bool hasAnyKeyframes() const {
        for (const AnimationCurve* curve : { &posXCurve, &posYCurve, &scaleXCurve, &scaleYCurve,
                 &rotationCurve, &featherCurve, &opacityCurve, &expansionCurve }) {
            if (!curve->getKeyframes().empty()) return true;
        }
        return !pathKeyframes.empty();
    }
};

// Shifts every mask animation key so that clip-local time `newStart` becomes 0.
// Used when a clip is cut so the right half continues the same animation.
void retimeMask(ClipMask& mask, double newStart);

struct ProjectClip {
    std::string id;
    // The decoder/cache key. Audio and video clips can share one media source
    // while remaining independently movable on their own timeline lanes.
    std::string mediaId;
    // Non-empty when this clip is paired with clips on other tracks (e.g. the
    // audio and video components of one import). Edits like cut act on the pair.
    std::string linkId;
    std::string name;
    std::string filePath;
    // Cached H.264 P-frame proxy used by the native Datamosh effect. It is
    // intentionally separate from filePath so normal/alpha editing remains lossless.
    std::string datamoshProxyPath;
    double sourceStart; 
    double sourceDuration;
    double timelineStart; 
    bool useClipEffects = false;
    std::vector<AppliedEffect> effects; 
    std::vector<ClipMask> masks;
};

enum class TimelineTrackType {
    Video,
    Audio
};

struct ProjectTransition {
    std::string id;
    std::string pluginId;
    std::string leftClipId;
    std::string rightClipId;
    double duration = 1.0;
    double cutTime = 0.0;    // exact timeline position of the cut point
    std::string alignment = "center"; // "center", "start", "end"
    std::vector<ShaderParameter> parameters;
};

struct TimelineTrack {
    int id;
    std::string name;
    TimelineTrackType type = TimelineTrackType::Video;
    // Hidden video tracks do not contribute to preview or export. Locked
    // tracks reject clip moves, trims, cuts, deletes and drops.
    bool hidden = false;
    bool locked = false;
    std::vector<ProjectClip> clips;
    // Legacy template list: copied into a clip's effects when the clip first
    // gets an effect. It is never rendered directly.
    std::vector<AppliedEffect> effects;
    std::vector<ProjectTransition> transitions;
    // Layer (track) effects run after each clip's own effects, on every clip
    // of the track. Layer masks limit those effects or cut the whole layer;
    // their keyframes use timeline time, so they stay put when clips move.
    std::vector<AppliedEffect> layerEffects;
    std::vector<ClipMask> layerMasks;
};

struct PatchNode {
    std::string id;
    std::string type; 
    double posX;
    double posY;
};

struct PatchConnection {
    std::string fromNodeId;
    int fromPinIdx;
    std::string toNodeId;
    int toPinIdx;
};

struct ModulationBinding {
    std::string targetEffectIdx; 
    std::string targetParamName;
    std::string sourceName; 
    double scale = 1.0;
};

// Splits the clip `clipId` and every clip sharing its linkId at `cutTime`
// (timeline seconds). Each component keeps its own source-relative offset.
// Left halves keep the original ids/linkId; right halves get new ids and one
// shared new linkId. Returns false if the clip is not found or the cut is not
// strictly inside it. Linked partners that don't span cutTime are untouched.
bool splitLinkedClips(std::vector<TimelineTrack>& tracks, const std::string& clipId, double cutTime);

class Project {
public:
    static Project& instance() {
        static Project inst;
        return inst;
    }

    bool load(const std::string& filePath);
    // Atomic (temporary file + rename). On failure the previous file is
    // untouched and `error` (if given) says why.
    bool save(const std::string& filePath, QString* error = nullptr);
    QJsonObject toJson() const;
    void fromJson(const QJsonObject& root);
    void clear();

    std::vector<TimelineTrack>& getTracks() { return tracks; }
    const std::vector<TimelineTrack>& getTracks() const { return tracks; }

    std::vector<PatchNode>& getNodes() { return nodes; }
    std::vector<PatchConnection>& getConnections() { return connections; }
    std::vector<ModulationBinding>& getModulations() { return modulations; }

    double getDuration() const;

private:
    Project() = default;
    std::vector<TimelineTrack> tracks;
    std::vector<PatchNode> nodes;
    std::vector<PatchConnection> connections;
    std::vector<ModulationBinding> modulations;
};

#endif 
