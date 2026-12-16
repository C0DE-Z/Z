#ifndef PROJECT_H
#define PROJECT_H

#include <functional>
#include <string>
#include <vector>
#include <map>
#include "core/keyframe.h"
#include "core/maskpath.h"
#include "core/cliptime.h"
#include "core/clipenvelope.h"
#include "core/cliptransform.h"
#include "core/audioeffects.h"
#include "engine/pluginmanager.h"
#include <QJsonObject>
#include <QJsonArray>

// An effect limited by one of the masks of the same clip (or layer), like
// After Effects' mask reference: the effect shows only inside the mask, or
// everywhere except inside it when `outside` is set.
struct EffectMaskRef {
    std::string maskId;
    bool outside = false;
    bool operator==(const EffectMaskRef&) const = default;
};

struct AppliedEffect {
    std::string instanceId;
    std::string pluginId;
    // Seconds from the start of the owning clip. Effects added at the
    // playhead affect the rest of that clip only.
    double startOffset = 0.0;
    std::vector<ShaderParameter> parameters;
    // Name shown in Active Effects (renamed like an After Effects effect);
    // empty: the effect's own name.
    std::string name;
    // Where the effect applies. Empty: the whole clip (or, for a layer
    // effect, every clip on the track). Otherwise only these masks of the
    // same owner limit it: "inside" references combine in mask-list order
    // with each mask's mode, and "outside" references are removed from that
    // area (see EffectMasks and MaskGenerator::effectUses).
    std::vector<EffectMaskRef> maskRefs;
    // A file the effect reads (the .cube of Apply LUT); empty: none.
    std::string resource;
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
    // Outline colour in Preview and the panels ("#RRGGBB"); new masks cycle
    // through Labels::kMaskCycle. Empty: the default mask colour.
    std::string color;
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
    std::vector<MaskPoint> points;
    std::vector<MaskPathKeyframe> pathKeyframes;

    // A clip mask cuts the clip itself: it keeps only the area inside (cut
    // out) or, with excludeRegion, removes that area. Any other mask is an
    // effect mask that effects reference (AppliedEffect::maskRefs); for those,
    // excludeRegion is the default for effects that start using the mask
    // ("effects off inside").
    bool maskSourceClip = false;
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

void retimeMask(ClipMask& mask, double newStart);

struct ProjectClip {
    std::string id;
    std::string mediaId;
    std::string linkId;
    // Premiere-style group (Clip > Group): selected, moved and deleted together.
    std::string groupId;
    std::string name;
    // Label colour ("#RRGGBB", as Premiere's clip labels). Empty: the
    // track's colour.
    std::string label;
    // Premiere's Clip > Enable: a disabled clip stays on the timeline but is
    // neither shown nor heard (preview and export); lower tracks show through.
    bool enabled = true;
    // Synthetic clips (text, color matte, bars, counting leader, adjustment
    // layer; see engine/generators.h): the generator id and its settings.
    // Empty for media clips.
    std::string generator;
    QJsonObject generatorSettings;
    std::string filePath;
    // Cached H.264 P-frame proxy used by the native Datamosh effect. It is
    // intentionally separate from filePath so normal/alpha editing remains lossless.
    std::string datamoshProxyPath;
    // In-point in the media. The clip plays source [sourceStart, sourceStart + span]
    // where span follows from the duration and `speed` (see ClipTimeMap).
    double sourceStart = 0.0;
    // Length of the clip ON THE TIMELINE (equal to the source span at 1x).
    double sourceDuration = 0.0;
    double timelineStart = 0.0;
    // Static clip volume, linear (1 = 0 dB), used when there are no gain keys.
    double volume = 1.0;
    // Fade in/out lengths in timeline seconds (0 = none); see ClipEnvelope.
    double fadeIn = 0.0;
    double fadeOut = 0.0;
    FadeShape fadeInShape = FadeShape::Linear;
    FadeShape fadeOutShape = FadeShape::Linear;
    // Part of a fade beyond the clip edge; only set by splits inside a fade.
    double fadeInOutside = 0.0;
    double fadeOutOutside = 0.0;
    // Volume keyframes in dB, pinned to source times (sorted).
    std::vector<GainKey> gainKeys;
    // Speed / time remapping. For audio, `preservePitch` selects time-stretch
    // (pitch kept) instead of varispeed (pitch follows speed).
    ClipSpeed speed;
    bool preservePitch = false;
    // Audio channels (Premiere's Fill Left with Right / Fill Right with Left /
    // Swap Channels, or a mono sum) and the clip's own pan (balance, -1..1),
    // applied before the track's volume and pan.
    AudioChannelMode audioChannels = AudioChannelMode::Stereo;
    double pan = 0.0;
    // Motion, Opacity and blend mode (video clips); see ClipTransform.
    ClipTransform transform;
    bool useClipEffects = false;
    std::vector<AppliedEffect> effects; 
    std::vector<ClipMask> masks;
    // Immutable completed scan, shared by Qt's copy-on-write undo snapshots.
    QJsonObject detectionScan;

    ClipTimeMap timeMap() const { return ClipTimeMap(sourceStart, sourceDuration, speed); }
    // Source time at timeline time `t` (seconds on the timeline).
    double sourceAtTimeline(double t) const { return timeMap().sourceAt(t - timelineStart); }
    // "Content time": seconds of footage from the in-point, the clock of masks,
    // effect start offsets and scan-derived keys. Equals t - timelineStart at 1x.
    double contentAtTimeline(double t) const { return sourceAtTimeline(t) - sourceStart; }
    // Timeline time at which content time `c` plays.
    double timelineAtContent(double c) const { return timelineStart + timeMap().localAt(sourceStart + c); }
    double sourceSpan() const { return timeMap().sourceSpan(); }
    ClipEnvelope envelope() const {
        ClipEnvelope env;
        env.map = timeMap();
        env.baseDb = ClipGain::linearToDb(volume);
        env.keys = gainKeys;
        env.fadeIn = {fadeIn, fadeInOutside, fadeInShape};
        env.fadeOut = {fadeOut, fadeOutOutside, fadeOutShape};
        return env;
    }
};

// Content-time keys (masks, Motion/Opacity) follow a moved in-point: a key at
// content time c moves to c - newStart (see retimeMask).
void retimeTransform(ClipTransform& transform, double newStart);
void retimeClipContent(ProjectClip& clip, double newStart);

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
    double cutTime = 0.0;    
    std::string alignment = "center"; // "center", "start", "end"
    std::vector<ShaderParameter> parameters;
};

struct TimelineTrack {
    int id;
    std::string name;
    // Track colour ("#RRGGBB"): the header strip and the colour of its clips
    // that have no label of their own. Empty: the default for the type.
    std::string color;
    TimelineTrackType type = TimelineTrackType::Video;
    // Hidden video tracks do not contribute to preview or export. Locked
    // tracks reject clip moves, trims, cuts, deletes and drops.
    bool hidden = false;
    bool locked = false;
    // Sync Lock (Premiere): ripple edits made on other tracks (Ripple Delete,
    // Extract, ripple trims) shift this track too, so its media stays in
    // sync. Off: the track only changes when an edit is made on it.
    bool syncLocked = true;
    // Muted tracks contribute no audio to preview playback or export.
    bool muted = false;
    // When any audio track is soloed, only soloed tracks are heard (mute still wins).
    bool solo = false;
    // Linear audio gain for the whole track (1 = unity).
    double volume = 1.0;
    // Stereo balance of the track's audio, -1 (left) .. 1 (right); 0 = centre.
    double pan = 0.0;
    // Audio effects on the track's sum (Audio Track Mixer), in order.
    std::vector<AudioEffect> audioEffects;
    // Height in the timeline, pixels (0 = default for the track type).
    int height = 0;
    std::vector<ProjectClip> clips;
    std::vector<AppliedEffect> effects;
    std::vector<ProjectTransition> transitions;
    std::vector<AppliedEffect> layerEffects;
    std::vector<ClipMask> layerMasks;
};

// A named, coloured marker on the timeline ruler (Premiere's sequence markers).
struct TimelineMarker {
    std::string id;
    double time = 0.0; // timeline seconds
    std::string name;
    std::string comment;
    std::string color; // "#RRGGBB"; empty: the default marker colour
    double duration = 0.0; // seconds; 0 = a point marker, else it spans time..time+duration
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
// Splits every clip that spans `cutTime` on the tracks `include` accepts (all
// tracks when empty), like Premiere's Add Edit. Linked clips cut at the same
// time stay linked: left halves keep their group, right halves share a new
// one. Both halves keep the clip's effects and masks. Returns the right
// halves' ids.
std::vector<std::string> splitClipsAt(std::vector<TimelineTrack>& tracks, double cutTime,
                                      const std::function<bool(int trackIndex)>& include = {});

// A media file in the project (Premiere's Project panel). Clips refer to it
// through their mediaId; it stays in the project when no clip uses it, and it
// keeps the Source Monitor's In and Out points.
struct MediaItem {
    std::string id;          // the clips' mediaId (and the decoder key)
    std::string name;        // shown in the Project panel
    std::string filePath;
    std::string datamoshProxyPath;
    double duration = 0.0;   // seconds; 0 = not known yet
    double fps = 0.0;
    int width = 0;
    int height = 0;
    bool hasVideo = true;
    bool hasAudio = false;
    double markIn = -1.0;    // Source Monitor marks, media seconds (-1 = none)
    double markOut = -1.0;
    std::string label;       // "#RRGGBB"; empty = the default
};

// Sequence settings (Premiere's frame size and frame rate). 0 = automatic:
// the first video clip on the timeline sets them.
struct SequenceSettings {
    int width = 0;
    int height = 0;
    double fps = 0.0;
    bool hasFrameSize() const { return width > 0 && height > 0; }
    bool isAutomatic() const { return !hasFrameSize() && fps <= 0.0; }
};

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
    // Kept sorted by time.
    std::vector<TimelineMarker>& getMarkers() { return markers; }
    const std::vector<TimelineMarker>& getMarkers() const { return markers; }
    void sortMarkers();

    std::vector<PatchNode>& getNodes() { return nodes; }
    std::vector<PatchConnection>& getConnections() { return connections; }
    std::vector<ModulationBinding>& getModulations() { return modulations; }

    double getDuration() const;
    // Master output gain, linear (1 = 0 dB), after all tracks are mixed.
    double getMasterVolume() const { return masterVolume; }
    void setMasterVolume(double volume) { masterVolume = std::clamp(volume, 0.0, 4.0); }
    // Audio effects on the master (the sum of all tracks, before the master fader).
    std::vector<AudioEffect>& masterAudioEffects() { return masterEffects; }
    const std::vector<AudioEffect>& masterAudioEffects() const { return masterEffects; }
    SequenceSettings& sequence() { return sequenceSettings; }
    const SequenceSettings& sequence() const { return sequenceSettings; }
    // Project media (see MediaItem), in the order they were added.
    std::vector<MediaItem>& media() { return mediaItems; }
    const std::vector<MediaItem>& media() const { return mediaItems; }
    MediaItem* findMedia(const std::string& id);
    const MediaItem* findMedia(const std::string& id) const;
    // Known media lengths (media id -> seconds), e.g. for AudioTimeline::build.
    std::map<std::string, double> mediaDurations() const {
        std::map<std::string, double> durations;
        for (const MediaItem& item : mediaItems) {
            if (item.duration > 0.0) durations[item.id] = item.duration;
        }
        return durations;
    }
    // Adds a media item for every file a clip uses that has none (projects
    // saved before the Project panel kept its own list). Returns how many.
    int addMissingMediaFromClips();

private:
    Project() = default;
    std::vector<TimelineTrack> tracks;
    std::vector<TimelineMarker> markers;
    std::vector<PatchNode> nodes;
    std::vector<PatchConnection> connections;
    std::vector<ModulationBinding> modulations;
    double masterVolume = 1.0;
    std::vector<AudioEffect> masterEffects;
    SequenceSettings sequenceSettings;
    std::vector<MediaItem> mediaItems;
};

#endif 
