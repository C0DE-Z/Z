#ifndef PROJECT_H
#define PROJECT_H

#include <functional>
#include <optional>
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

// an effect uses the area inside a clip or layer mask, or its complement when `outside` is set
struct EffectMaskRef {
    std::string maskId;
    bool outside = false;
    bool operator==(const EffectMaskRef&) const = default;
};

struct AppliedEffect {
    std::string instanceId;
    std::string pluginId;
    // content seconds on a clip; timeline seconds on a layer
    double startOffset = 0.0;
    std::vector<ShaderParameter> parameters;
    // name displayed in active effects;
    // empty: the effect's own name
    std::string name;
    // combine inside masks in list order, then subtract outside masks. no refs means unrestricted
    std::vector<EffectMaskRef> maskRefs;
    // a file the effect reads (the .cube of apply lut); empty: none
    std::string resource;
    bool enabled = true;
    // a delayed effect trimmed to or past its start is not a whole-clip effect
    std::optional<double> startBeforeIn;
    void rebaseStart(double shift);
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
    // outline colour in preview and the panels ("#RRGGBB"); new masks cycle
    // through Labels::kMaskCycle. empty: the default mask colour
    std::string color;
    MaskShapeType shapeType = MaskShapeType::Rectangle;
    MaskMode mode = MaskMode::Add;
    bool enabled = true;
    bool inverted = false;
    bool closed = true;

    // transform & feather properties (base values)
    double posX = 0.5; // normalized center (0..1)
    double posY = 0.5;
    double scaleX = 1.0;
    double scaleY = 1.0;
    double rotation = 0.0; // degrees
    double feather = 6.0;  // pixels
    double opacity = 1.0;  // 0..1
    double expansion = 0.0; // pixels

    // keyframe curves for animating properties over clip local time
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

    // for effect masks, excludeRegion sets the default polarity of new references
    bool maskSourceClip = false;
    bool excludeRegion = false;

    double evalProp(const AnimationCurve& curve, double defaultVal, double localTime) const {
        return curve.getKeyframes().empty() ? defaultVal : curve.evaluate(localTime);
    }
    std::vector<MaskPoint> evalPoints(double localTime, bool* topologyHeld = nullptr) const {
        return MaskPath::evaluate(pathKeyframes, points, localTime, topologyHeld);
    }
    // rectangle and ellipse masks are parametric; only path shapes expose vertices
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

struct EffectPreset {
    bool layer = false;
    double origin = 0.0;
    std::vector<AppliedEffect> effects;
    std::vector<ClipMask> masks;

    QJsonObject toJson() const;
    static QString read(const QJsonObject& object, EffectPreset& preset);
};

struct ProjectClip {
    std::string id;
    std::string mediaId;
    std::string linkId;
    // a group is selected, moved and deleted together
    std::string groupId;
    std::string name;
    // label colour ("#RRGGBB"). empty: the
    // track's colour
    std::string label;
    // a disabled clip stays on the timeline but is
    // neither shown nor heard (preview and export); lower tracks show through
    bool enabled = true;
    bool premultipliedAlpha = false;
    // media clips have no generator id
    std::string generator;
    QJsonObject generatorSettings;
    // a cut or hold changes the visible range, not the animation's source clock
    double generatorOrigin = 0.0;
    double generatorSpan = 0.0;
    void pinGeneratorTiming();
    struct GeneratorTime { double position, duration; };
    GeneratorTime generatorTimeAt(double timelineTime) const;
    std::string filePath;
    // use the h.264 proxy only for packet datamosh, not normal playback
    std::string datamoshProxyPath;
    // source span depends on speed and timeline duration
    double sourceStart = 0.0;
    // length of the clip on the timeline (equal to the source span at 1x)
    double sourceDuration = 0.0;
    double timelineStart = 0.0;
    // static clip volume, linear (1 = 0 dB), used when there are no gain keys
    double volume = 1.0;
    // fade in/out lengths in timeline seconds (0 = none); see ClipEnvelope
    double fadeIn = 0.0;
    double fadeOut = 0.0;
    FadeShape fadeInShape = FadeShape::Linear;
    FadeShape fadeOutShape = FadeShape::Linear;
    // part of a fade beyond the clip edge; only set by splits inside a fade
    double fadeInOutside = 0.0;
    double fadeOutOutside = 0.0;
    // volume keyframes in dB, pinned to source times (sorted)
    std::vector<GainKey> gainKeys;
    // speed / time remapping. for audio, `preservePitch` selects time-stretch
    // (pitch kept) instead of varispeed (pitch follows speed)
    ClipSpeed speed;
    bool preservePitch = false;
    // channel routing and clip pan (stereo balance, -1..1),
    // applied before the track's volume and pan
    AudioChannelMode audioChannels = AudioChannelMode::Stereo;
    double pan = 0.0;
    // motion, opacity and blend mode (video clips); see ClipTransform
    ClipTransform transform;
    bool useClipEffects = false;
    std::vector<AppliedEffect> effects; 
    std::vector<ClipMask> masks;
    // immutable completed scan, shared by qt's copy-on-write undo snapshots
    QJsonObject detectionScan;

    ClipTimeMap timeMap() const { return ClipTimeMap(sourceStart, sourceDuration, speed); }
    // source time at timeline time `t` (seconds on the timeline)
    double sourceAtTimeline(double t) const { return timeMap().sourceAt(t - timelineStart); }
    // masks and effect offsets use footage seconds from the in-point
    double contentAtTimeline(double t) const { return sourceAtTimeline(t) - sourceStart; }
    // timeline time at which content time `c` plays
    double timelineAtContent(double c) const { return timelineStart + timeMap().localAt(sourceStart + c); }
    double sourceSpan() const { return timeMap().sourceSpan(); }
    bool canSplitAt(double time) const;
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

// move content-time animation with the footage. trims and slips are reversible;
// splits retain only the preceding keys needed for interpolation
enum class InPointEdit { TrimOrSlip, Split };
void retimeClipContent(ProjectClip& clip, double shift, InPointEdit edit = InPointEdit::TrimOrSlip);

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
    int id = 0;
    std::string name;
    // track colour ("#RRGGBB"): the header strip and the colour of its clips
    // that have no label of their own. empty: the default for the type
    std::string color;
    TimelineTrackType type = TimelineTrackType::Video;
    // hidden video tracks do not contribute to preview or export. locked
    // tracks reject clip moves, trims, cuts, deletes and drops
    bool hidden = false;
    bool locked = false;
    // follow ripple edits on other tracks
    bool syncLocked = true;
    bool targeted = false;
    bool collapsed = false;
    double opacity = 1.0;
    BlendMode blend = BlendMode::Normal;
    // muted tracks contribute no audio to preview playback or export
    bool muted = false;
    // when any audio track is soloed, only soloed tracks are heard (mute still wins)
    bool solo = false;
    // linear audio gain for the whole track (1 = unity)
    double volume = 1.0;
    // stereo balance of the track's audio, -1 (left) .. 1 (right); 0 = centre
    double pan = 0.0;
    // audio effects on the track's sum (audio track mixer), in order
    std::vector<AudioEffect> audioEffects;
    // height in the timeline, pixels (0 = default for the track type)
    int height = 0;
    std::vector<ProjectClip> clips;
    std::vector<AppliedEffect> effects;
    std::vector<ProjectTransition> transitions;
    std::vector<AppliedEffect> layerEffects;
    std::vector<ClipMask> layerMasks;
};

namespace TrackLayout {
int indexOf(const std::vector<TimelineTrack>& tracks, int id);
int nextId(const std::vector<TimelineTrack>& tracks);
int videoCount(const std::vector<TimelineTrack>& tracks);
// storage is V1..Vn, A1..An. this maps both from and to top-down display rows
constexpr int flipVideoBand(int row, int videos) {
    return row >= 0 && row < videos ? videos - 1 - row : row;
}
void group(std::vector<TimelineTrack>& tracks);
int add(std::vector<TimelineTrack>& tracks, TimelineTrackType type, std::string name = {});
}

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

// only split partners spanning the cut. their right halves share a new link id
using SplitIds = std::map<std::string, std::string>;
bool splitLinkedClips(std::vector<TimelineTrack>& tracks, const std::string& clipId, double cutTime,
                      SplitIds* rightIds = nullptr);
// an empty filter includes all tracks. returns the IDs of the right halves
std::vector<std::string> splitClipsAt(std::vector<TimelineTrack>& tracks, double cutTime,
                                      const std::function<bool(int trackIndex)>& include = {}, SplitIds* rightIds = nullptr,
                                      const std::function<bool(const ProjectClip&)>& includeClip = {});

// source marks belong to the media even when no timeline clips reference it
struct MediaItem {
    std::string id;          // the clips' mediaId (and the decoder key)
    std::string name;        // shown in the project panel
    std::string filePath;
    std::string datamoshProxyPath;
    double duration = 0.0;   // seconds; 0 = not known yet
    double fps = 0.0;
    int width = 0;
    int height = 0;
    bool hasVideo = true;
    bool hasAudio = false;
    // a picture: duration is how long it runs when placed, not a length of the file
    bool still = false;
    double markIn = -1.0;    // source monitor marks, media seconds (-1 = none)
    double markOut = -1.0;
    std::string label;       // "#RRGGBB"; empty = the default
};

// sequence size and frame rate. 0 = automatic:
// the first video clip on the timeline sets them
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
    // atomic (temporary file + rename). on failure the previous file is
    // untouched and `error` (if given) says why.
    // interactive saves also require a complete backup before replacing an existing project
    bool save(const std::string& filePath, QString* error = nullptr, bool keepBackup = false);
    QJsonObject toJson() const;
    void fromJson(const QJsonObject& root);
    void clear();

    std::vector<TimelineTrack>& getTracks() { return tracks; }
    const std::vector<TimelineTrack>& getTracks() const { return tracks; }
    // kept sorted by time
    std::vector<TimelineMarker>& getMarkers() { return markers; }
    const std::vector<TimelineMarker>& getMarkers() const { return markers; }
    void sortMarkers();

    std::vector<PatchNode>& getNodes() { return nodes; }
    std::vector<PatchConnection>& getConnections() { return connections; }
    std::vector<ModulationBinding>& getModulations() { return modulations; }

    double getDuration() const;
    // master output gain, linear (1 = 0 dB), after all tracks are mixed
    double getMasterVolume() const { return masterVolume; }
    void setMasterVolume(double volume) { masterVolume = std::clamp(volume, 0.0, 4.0); }
    // audio effects on the master (the sum of all tracks, before the master fader)
    std::vector<AudioEffect>& masterAudioEffects() { return masterEffects; }
    const std::vector<AudioEffect>& masterAudioEffects() const { return masterEffects; }
    SequenceSettings& sequence() { return sequenceSettings; }
    const SequenceSettings& sequence() const { return sequenceSettings; }
    // project media (see MediaItem), in the order they were added
    std::vector<MediaItem>& media() { return mediaItems; }
    const std::vector<MediaItem>& media() const { return mediaItems; }
    MediaItem* findMedia(const std::string& id);
    const MediaItem* findMedia(const std::string& id) const;
    // known media lengths (media id -> seconds), e.g. for AudioTimeline::build
    std::map<std::string, double> mediaDurations() const {
        std::map<std::string, double> durations;
        for (const MediaItem& item : mediaItems) {
            if (item.duration > 0.0) durations[item.id] = item.duration;
        }
        return durations;
    }
    // adds a media item for every file a clip uses that has none (projects
    // saved before the project panel kept its own list). returns how many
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
