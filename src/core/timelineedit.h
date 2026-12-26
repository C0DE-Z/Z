#ifndef TIMELINEEDIT_H
#define TIMELINEEDIT_H

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "core/project.h"

namespace TimelineEdit {

using ClipIdSet = std::set<std::string>;

// what a media length function returns for a still picture. every source time shows it,
// so its edges trim and its content slips without a limit either way
constexpr double kStillMedia = -1.0;

struct ClipLocation {
    int track = -1;
    int clip = -1;
    explicit operator bool() const { return track >= 0 && clip >= 0; }
};

ClipLocation findClip(const std::vector<TimelineTrack>& tracks, const std::string& clipId);
const ProjectClip* clipById(const std::vector<TimelineTrack>& tracks, const std::string& clipId);

// borrowed clip addresses are valid only until the track is edited
struct TransitionCut {
    const ProjectClip* left = nullptr;
    const ProjectClip* right = nullptr;
    double time() const { return right->timelineStart; }
    explicit operator bool() const { return left && right; }
};
std::vector<TransitionCut> transitionCuts(const TimelineTrack& track);
TransitionCut nearestTransitionCut(const TimelineTrack& track, double time, const ProjectClip* touching = nullptr);

// `ids` plus every clip sharing a link group with one of them
ClipIdSet expandLinked(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
// drops ids that no longer exist (after undo, delete, project load)
ClipIdSet existingOnly(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
bool anyOnLockedTrack(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
std::vector<std::string> audibleClipsIn(const std::vector<TimelineTrack>& tracks, const ClipIdSet& selection);
bool isLinkedPair(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);

// clips whose span intersects [t0, t1] on tracks [firstTrack, lastTrack]
ClipIdSet clipsInRange(const std::vector<TimelineTrack>& tracks, int firstTrack, int lastTrack, double t0, double t1);

// largest |delta| <= |requested| keeping every clip at timelineStart >= 0
double clampMoveDelta(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, double requested);

struct MoveTarget {
    std::string id;
    int fromTrack;
    int toTrack;  // final row, including any newly inserted video tracks
    TimelineTrackType type;
};
struct MoveResult {
    bool ok = false;
    std::string error;      // why the move was rejected (tracks unchanged)
    double appliedDelta = 0.0;
    int newVideoTracks = 0;
    int newAudioTracks = 0;
};
// count track steps within each track type. reject the entire move if any clip cannot move
MoveResult planMove(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids,
                    double deltaTime, int trackSteps, std::vector<MoveTarget>& targets);
MoveResult moveClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, double deltaTime, int trackSteps);

// removes the clips and transitions attached to them. returns how many
// clips were removed. callers check locks first
int deleteClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);

struct ClipboardClip {
    ProjectClip clip;
    int trackIndex = 0;
    TimelineTrackType trackType = TimelineTrackType::Video;
    int trackId = -1;
    int lane = 0;
};
struct ClipboardTransition {
    ProjectTransition transition;       // both clips are in the clipboard
};
struct Clipboard {
    std::vector<ClipboardClip> clips;   // ordered by timelineStart
    std::vector<ClipboardTransition> transitions;
    double earliestStart = 0.0;
    bool empty() const { return clips.empty(); }
};
Clipboard copyClips(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
bool hasTargets(const std::vector<TimelineTrack>& tracks);
int firstTarget(const std::vector<TimelineTrack>& tracks, TimelineTrackType type);
bool routeClipboard(const std::vector<TimelineTrack>& tracks, Clipboard& clipboard, std::string& error);
// remap clip, effect, mask and link IDs together on paste
ClipIdSet pasteClips(std::vector<TimelineTrack>& tracks, const Clipboard& clipboard, double atTime,
                     std::string* primary = nullptr);
ClipIdSet duplicateAtDrop(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids,
                          double deltaTime, int trackSteps, std::string& primary);
// copy + paste right after the selection's end
ClipIdSet duplicateClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
// open space on destination and unlocked sync-locked tracks before pasting
ClipIdSet pasteInsertClips(std::vector<TimelineTrack>& tracks, const Clipboard& clipboard, double atTime);

// trims share the tightest delta limit. include linked partners explicitly
enum class TrimEdge { Left, Right };
struct TrimResult {
    bool ok = false;
    std::string error;
    double appliedDelta = 0.0;
};
TrimResult trimClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, TrimEdge edge, double delta,
                     const std::function<double(const ProjectClip&)>& mediaDuration, double minDuration = 1.0 / 30.0);

// preserve the source span and remap timeline-based effect keys through content time.
// ripple by the change in each linked group's end time
struct SpeedResult {
    bool ok = false;
    std::string error;
};
SpeedResult setClipSpeeds(std::vector<TimelineTrack>& tracks, const std::map<std::string, ClipSpeed>& speeds,
                          bool ripple, double minDuration = 1.0 / 30.0);

// link: at least two clips, at least one on a video track and one on an
// audio track, not already all in one link group
bool canLink(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
bool canUnlink(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
// puts the clips in one new link group (leaving any previous groups)
std::string linkClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
// removes the clips (and their partners) from their link groups
void unlinkClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
// clears link ids that no other clip shares
void normalizeLinks(std::vector<TimelineTrack>& tracks);

std::string uniqueClipId(const std::vector<TimelineTrack>& tracks, const std::string& base);
void sortTrack(TimelineTrack& track);

// unlocked tracks with sync lock follow ripple edits on other tracks

struct RippleResult {
    bool ok = false;
    std::string error;      // why nothing changed
    double closed = 0.0;    // seconds removed from the timeline (ripple edits)
    int clipsRemoved = 0;
    std::string clip;       // the clip an edit created (frame holds)
};

// the [start, end) spans of the clips, merged where they touch or overlap
std::vector<std::pair<double, double>> mergedSpans(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);

// reject the delete if closing the gap would overlap another clip
RippleResult rippleDeleteClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);

// trailing space after the last clip is not a gap
bool gapAt(const std::vector<TimelineTrack>& tracks, int trackIndex, double time, double& gapStart, double& gapEnd);
double adjacentGap(const TimelineTrack& track, double time, int direction);

// ripple delete of a gap: closes [gapStart, gapEnd) on that track and on
// every unlocked sync-locked track. each of them must be empty there
RippleResult rippleDeleteGap(std::vector<TimelineTrack>& tracks, int trackIndex, double gapStart, double gapEnd);

// lift leaves a gap on unlocked tracks
RippleResult liftRange(std::vector<TimelineTrack>& tracks, double t0, double t1);

// extract: removes [t0, t1) from every unlocked sync-locked track, and from
// the unlocked tracks in `alsoTracks`, then closes the gap
RippleResult extractRange(std::vector<TimelineTrack>& tracks, double t0, double t1, const std::set<int>& alsoTracks = {});

// trim from the latest start or to the earliest end of the clips under the playhead
RippleResult rippleTrimToTime(std::vector<TimelineTrack>& tracks, const ClipIdSet& clips, double time, bool trimStart);

// an empty filter includes all unlocked tracks. returns the number of cuts
int addEdit(std::vector<TimelineTrack>& tracks, double time,
            const std::function<bool(int trackIndex)>& include = {}, SplitIds* rightIds = nullptr);

// sorted, unique clip edges (starts and ends) on the tracks `include` accepts
std::vector<double> editPoints(const std::vector<TimelineTrack>& tracks, const std::function<bool(int trackIndex)>& include = {});
// the nearest edit point before / after `time` (more than half a frame
// away), or NaN when there is none
double previousEditPoint(const std::vector<double>& points, double time);
double nextEditPoint(const std::vector<double>& points, double time);

// enable / disable clips. a disabled clip is
// neither shown nor heard. returns how many clips changed
int setClipsEnabled(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, bool enabled);

// a left ripple trim changes the in-point without moving the clip start
TrimResult rippleTrim(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, TrimEdge edge, double delta,
                      const std::function<double(const ProjectClip&)>& mediaDuration, double minDuration = 1.0 / 30.0);
// roll falls back to a trim at an exposed edge
TrimResult rollEdit(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, TrimEdge edge, double delta,
                    const std::function<double(const ProjectClip&)>& mediaDuration, double minDuration = 1.0 / 30.0);
// slip changes the footage without changing the timeline range
TrimResult slipClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, double delta,
                     const std::function<double(const ProjectClip&)>& mediaDuration);
// slide trims adjacent clips without moving the outer edit points
TrimResult slideClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, double delta,
                      const std::function<double(const ProjectClip&)>& mediaDuration, double minDuration = 1.0 / 30.0);

// scale all ramp speeds together to preserve the source span
TrimResult rateStretch(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, TrimEdge edge, double delta,
                       double minDuration = 1.0 / 30.0);

// add freezes the rest of the clip. insert creates time for a new hold
RippleResult addFrameHold(std::vector<TimelineTrack>& tracks, const std::string& clipId, double time);
RippleResult insertFrameHold(std::vector<TimelineTrack>& tracks, const std::string& clipId, double time, double length);
// insert opens space for the longest clip. overwrite replaces only each destination range
struct PlacedClip {
    int track = -1;
    ProjectClip clip;
};
RippleResult insertClips(std::vector<TimelineTrack>& tracks, double time, const std::vector<PlacedClip>& clips);
RippleResult overwriteClips(std::vector<TimelineTrack>& tracks, double time, const std::vector<PlacedClip>& clips);
RippleResult replaceSource(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, const MediaItem& media,
                           double in, double out);

// split clips crossing the insertion point before moving later footage
void insertTime(std::vector<TimelineTrack>& tracks, double time, double length, const std::set<int>& trackSet);

// group duplicate-frame stripes by source media
struct DuplicateRange {
    double start = 0.0;
    double end = 0.0;
    int group = 0;
};
std::map<std::string, std::vector<DuplicateRange>> duplicateFrames(const std::vector<TimelineTrack>& tracks);

// keep at least one track of each existing type
int deleteEmptyTracks(std::vector<TimelineTrack>& tracks);

// groups share selection, not linked trim behaviour
bool canGroup(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
bool canUngroup(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
std::string groupClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
void ungroupClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
ClipIdSet expandGroups(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
// clears group ids that no other clip shares
void normalizeGroups(std::vector<TimelineTrack>& tracks);

// set gain relative to the loudest key. return the actual dB change after clamping
double clipLevelDb(const ProjectClip& clip);
double adjustClipGain(ProjectClip& clip, double deltaDb);
double setClipGain(ProjectClip& clip, double db);

// paste attributes / remove attributes
struct ClipAttributes {
    bool effects = false;   // the clip's effects, with their keyframes
    bool masks = false;     // masks (and the effects' references to them)
    bool volume = false;    // clip volume, volume keyframes and fades
    bool speed = false;     // speed / time remapping
    bool motion = false;    // position, scale, rotation, anchor point (and keyframes)
    bool opacity = false;   // opacity (and keyframes) and blend mode
    bool any() const { return effects || masks || volume || speed || motion || opacity; }
};
void appendEffectStack(std::vector<AppliedEffect>& destination, std::vector<ClipMask>& masks,
                       const std::vector<AppliedEffect>& source, const std::vector<ClipMask>& shapes,
                       double keyShift, bool allMasks);
// append effects and masks; replace volume and speed. speed changes ripple
RippleResult pasteAttributes(std::vector<TimelineTrack>& tracks, const ProjectClip& source,
                             const ClipIdSet& targets, const ClipAttributes& what, double minDuration = 1.0 / 30.0);
RippleResult removeAttributes(std::vector<TimelineTrack>& tracks, const ClipIdSet& targets,
                              const ClipAttributes& what, double minDuration = 1.0 / 30.0);

} // namespace TimelineEdit

#endif
