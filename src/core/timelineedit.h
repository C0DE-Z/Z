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

struct ClipLocation {
    int track = -1;
    int clip = -1;
    explicit operator bool() const { return track >= 0 && clip >= 0; }
};

ClipLocation findClip(const std::vector<TimelineTrack>& tracks, const std::string& clipId);
const ProjectClip* clipById(const std::vector<TimelineTrack>& tracks, const std::string& clipId);

// `ids` plus every clip sharing a link group with one of them.
ClipIdSet expandLinked(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
// Drops ids that no longer exist (after undo, delete, project load).
ClipIdSet existingOnly(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
bool anyOnLockedTrack(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);

// Clips whose span intersects [t0, t1] on tracks [firstTrack, lastTrack].
ClipIdSet clipsInRange(const std::vector<TimelineTrack>& tracks, int firstTrack, int lastTrack, double t0, double t1);

// Largest |delta| <= |requested| keeping every clip at timelineStart >= 0.
double clampMoveDelta(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, double requested);

struct MoveResult {
    bool ok = false;
    std::string error;      // why the move was rejected (tracks unchanged)
    double appliedDelta = 0.0;
};
// Moves all `ids` by `deltaTime` and `trackSteps` tracks *of the same type*
// (so audio stays on audio tracks and video on video tracks; relative
// spacing and track distances are preserved). A step past the last track of
// a type creates one new track of that type. Rejected without changes when
// a source or destination track is locked or a destination doesn't exist.
MoveResult moveClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, double deltaTime, int trackSteps);

// Removes the clips and transitions attached to them. Returns how many
// clips were removed. Callers check locks first.
int deleteClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);

struct ClipboardClip {
    ProjectClip clip;
    int trackIndex = 0;
    TimelineTrackType trackType = TimelineTrackType::Video;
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
// Pastes with the clipboard's earliest clip at `atTime`, preserving relative
// times and track distances. Every clip gets a new id, new effect and mask
// ids, and link groups get new ids (pasted pairs stay linked to each other,
// never to the originals). Clips go to their original track when it exists,
// has the same type and is unlocked, otherwise to the next suitable track
// (a new one if needed). Returns the new clip ids.
ClipIdSet pasteClips(std::vector<TimelineTrack>& tracks, const Clipboard& clipboard, double atTime);
// Copy + paste right after the selection's end.
ClipIdSet duplicateClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
// Premiere's Paste Insert (Ctrl+Shift+V): first opens room as long as the
// clipboard at `atTime` on the destination tracks and every unlocked
// sync-locked track (clips crossing `atTime` are cut, later ones move right),
// then pastes into it, so nothing is overwritten.
ClipIdSet pasteInsertClips(std::vector<TimelineTrack>& tracks, const Clipboard& clipboard, double atTime);

// Trims clip edges by `delta` seconds (positive = later). Left edges move
// the in-point and the clip start together; right edges move the out-point.
// The delta is limited so that no clip becomes shorter than `minDuration`,
// starts before 0 s or reads outside its media (`mediaDuration` returns the
// source length in seconds, <= 0 if unknown). Linked clips are trimmed by
// the caller passing the expanded set. Rejected if any clip is locked.
enum class TrimEdge { Left, Right };
struct TrimResult {
    bool ok = false;
    std::string error;
    double appliedDelta = 0.0;
};
TrimResult trimClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, TrimEdge edge, double delta,
                     const std::function<double(const ProjectClip&)>& mediaDuration, double minDuration = 1.0 / 30.0);

// Retiming. Gives each clip in `speeds` its new speed while keeping the
// source range it plays, so its timeline duration follows from the speed
// (ClipTime::durationForSpan). Callers decide which linked partners follow.
// Clips that share a link group are treated as one edit: with `ripple`, every
// later clip on the edit's tracks (and the link partners of those clips) moves
// by the largest change of the group's end, so nothing overlaps and later
// linked pairs stay together. Without ripple the change is rejected when a
// clip would run into the next clip on its track. Masks, scans and gain keys
// need no change (they run on content or source time); keyframes of the
// clip's own effects run on timeline time and are remapped through content
// time so they stay on the same footage. Rejected if a clip is locked.
struct SpeedResult {
    bool ok = false;
    std::string error;
};
SpeedResult setClipSpeeds(std::vector<TimelineTrack>& tracks, const std::map<std::string, ClipSpeed>& speeds,
                          bool ripple, double minDuration = 1.0 / 30.0);

// Link: at least two clips, at least one on a video track and one on an
// audio track, not already all in one link group.
bool canLink(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
bool canUnlink(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
// Puts the clips in one new link group (leaving any previous groups).
std::string linkClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
// Removes the clips (and their partners) from their link groups.
void unlinkClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
// Clears link ids that no other clip shares.
void normalizeLinks(std::vector<TimelineTrack>& tracks);

std::string uniqueClipId(const std::vector<TimelineTrack>& tracks, const std::string& base);
void sortTrack(TimelineTrack& track);

// ---------------------------------------------------------------------------
// Premiere-style ripple and range edits.
//
// Locked tracks never change. A track with Sync Lock on (the default) follows
// ripple edits made on other tracks: the material after the edit shifts by the
// same amount, so it stays in sync. With Sync Lock off a track only changes
// when the edit is made on that track itself. Clips keep their own effect
// keyframes (which run on timeline time) when they shift.

struct RippleResult {
    bool ok = false;
    std::string error;      // why nothing changed
    double closed = 0.0;    // seconds removed from the timeline (ripple edits)
    int clipsRemoved = 0;
    std::string clip;       // the clip an edit created (frame holds)
};

// The [start, end) spans of the clips, merged where they touch or overlap.
std::vector<std::pair<double, double>> mergedSpans(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);

// Ripple Delete: removes the clips and closes the time they occupied on their
// own tracks and on every unlocked sync-locked track. Rejected (nothing
// changes) when a clip is on a locked track or another clip on one of those
// tracks lies inside the removed time, which closing it would overlap.
RippleResult rippleDeleteClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);

// The empty stretch of track `trackIndex` that contains `time`: from the end
// of the previous clip (or 0) to the start of the next clip. False when
// `time` is on a clip or after the track's last clip.
bool gapAt(const std::vector<TimelineTrack>& tracks, int trackIndex, double time, double& gapStart, double& gapEnd);

// Ripple Delete of a gap: closes [gapStart, gapEnd) on that track and on
// every unlocked sync-locked track. Each of them must be empty there.
RippleResult rippleDeleteGap(std::vector<TimelineTrack>& tracks, int trackIndex, double gapStart, double gapEnd);

// Lift: removes [t0, t1) from every unlocked track, leaving a gap. Clips that
// cross the range are split at its ends; the parts inside are removed.
RippleResult liftRange(std::vector<TimelineTrack>& tracks, double t0, double t1);

// Extract: removes [t0, t1) from every unlocked sync-locked track, and from
// the unlocked tracks in `alsoTracks`, then closes the gap.
RippleResult extractRange(std::vector<TimelineTrack>& tracks, double t0, double t1, const std::set<int>& alsoTracks = {});

// Ripple Trim Previous / Next Edit to Playhead (Premiere's Q and W) for the
// clips under `time`: with `trimStart`, removes from the latest of their
// starts to `time`, otherwise from `time` to the earliest of their ends. The
// range is extracted from their tracks and every unlocked sync-locked track.
RippleResult rippleTrimToTime(std::vector<TimelineTrack>& tracks, const ClipIdSet& clips, double time, bool trimStart);

// Add Edit: cuts every clip under `time` on the unlocked tracks `include`
// accepts (all unlocked tracks when empty). Returns the number of cuts.
int addEdit(std::vector<TimelineTrack>& tracks, double time, const std::function<bool(int trackIndex)>& include = {});

// Sorted, unique clip edges (starts and ends) on the tracks `include` accepts.
std::vector<double> editPoints(const std::vector<TimelineTrack>& tracks, const std::function<bool(int trackIndex)>& include = {});
// The nearest edit point before / after `time` (more than half a frame
// away), or NaN when there is none.
double previousEditPoint(const std::vector<double>& points, double time);
double nextEditPoint(const std::vector<double>& points, double time);

// Enable / disable clips (Premiere's Clip > Enable). A disabled clip is
// neither shown nor heard. Returns how many clips changed.
int setClipsEnabled(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, bool enabled);

// ---------------------------------------------------------------------------
// Trim tools (Premiere's Ripple Edit, Rolling Edit, Slip and Slide). `ids`
// are the dragged clips with their linked partners; every result is limited
// by the media (a frame hold has no limit) and `minDuration`.

// Ripple Edit (B): trims the clips' edge by `delta` and moves everything
// after the edit, on their tracks and every unlocked sync-locked track, by
// the change in length, so no gap opens or closes. A left-edge ripple keeps
// the clip's start and changes its in-point. Shortening is also limited by
// the room on sync-locked tracks (a clip there is never overlapped).
TrimResult rippleTrim(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, TrimEdge edge, double delta,
                      const std::function<double(const ProjectClip&)>& mediaDuration, double minDuration = 1.0 / 30.0);
// Rolling Edit (N): moves the edit point between the clips' `edge` and the
// clips that meet them there, so one side gets longer and the other shorter
// and nothing else moves. A clip with no neighbour at that edge is trimmed.
TrimResult rollEdit(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, TrimEdge edge, double delta,
                    const std::function<double(const ProjectClip&)>& mediaDuration, double minDuration = 1.0 / 30.0);
// Slip (Y): shows earlier or later footage in the same clips without moving
// or resizing them: the footage moves `delta` timeline seconds (right =
// earlier footage). Masks and volume keys stay on their footage.
TrimResult slipClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, double delta,
                     const std::function<double(const ProjectClip&)>& mediaDuration);
// Slide (U): moves the clips by `delta`; the clips that meet them get longer
// on one side and shorter on the other, so the overall length is unchanged.
// Without a neighbour the move is limited by the next clip (no overlaps).
TrimResult slideClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, double delta,
                      const std::function<double(const ProjectClip&)>& mediaDuration, double minDuration = 1.0 / 30.0);

// Rate Stretch (R): drags the clips' `edge` by `delta` and changes their
// speed so they play the same footage over the new length (a speed ramp
// keeps its shape: all its speeds scale together). The other edge stays; the
// clips never run into their neighbours and stay within the speed limits.
TrimResult rateStretch(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, TrimEdge edge, double delta,
                       double minDuration = 1.0 / 30.0);

// Frame holds (Premiere's Add Frame Hold / Insert Frame Hold Segment) on a
// video clip at `time`. Add: from `time` to its end the clip shows the frame
// at `time` (only that clip is cut; its linked audio keeps playing). Insert:
// a `length`-second hold of that frame is inserted at `time`; later material
// on its track and every unlocked sync-locked track moves later. `clip` in
// the result is the hold.
RippleResult addFrameHold(std::vector<TimelineTrack>& tracks, const std::string& clipId, double time);
RippleResult insertFrameHold(std::vector<TimelineTrack>& tracks, const std::string& clipId, double time, double length);
// Source edits (Premiere's Insert "," and Overwrite "."): each clip goes to
// the track given with it, starting at `time` (its timelineStart is set).
// Insert first opens room, as long as the longest clip, at `time` on those
// tracks and on every unlocked sync-locked track: clips crossing `time` are
// cut and everything later moves right. Overwrite clears [time, time + clip
// length) on each destination track only, cutting clips that cross the range
// ends. Rejected (nothing changes) when a destination track is missing or
// locked, or a clip is empty. `clip` in the result is the first placed clip.
struct PlacedClip {
    int track = -1;
    ProjectClip clip;
};
RippleResult insertClips(std::vector<TimelineTrack>& tracks, double time, const std::vector<PlacedClip>& clips);
RippleResult overwriteClips(std::vector<TimelineTrack>& tracks, double time, const std::vector<PlacedClip>& clips);

// Opens `length` seconds of empty time at `time` on the tracks in `trackSet`:
// clips crossing `time` are cut and everything from `time` on moves later.
void insertTime(std::vector<TimelineTrack>& tracks, double time, double length, const std::set<int>& trackSet);

// Premiere's duplicate frame markers: the parts of video clips that show
// source frames another video clip of the same media also shows. Per clip
// id, merged timeline ranges; `group` numbers the media (stripe colour).
struct DuplicateRange {
    double start = 0.0;
    double end = 0.0;
    int group = 0;
};
std::map<std::string, std::vector<DuplicateRange>> duplicateFrames(const std::vector<TimelineTrack>& tracks);

// Sequence > Delete Empty Tracks: removes unlocked tracks without clips,
// transitions or layer effects / masks, keeping at least one track of each
// type that had one. Returns how many were removed.
int deleteEmptyTracks(std::vector<TimelineTrack>& tracks);

// Groups (Premiere's Ctrl+G): clicking one clip of a group selects the whole
// group (Alt-click selects one), so it moves, copies and deletes together.
// Unlike links, groups don't trim together and can hold any clips.
bool canGroup(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
bool canUngroup(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
std::string groupClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
void ungroupClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
ClipIdSet expandGroups(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids);
// Clears group ids that no other clip shares.
void normalizeGroups(std::vector<TimelineTrack>& tracks);

// Audio Gain (Premiere's G). A clip's level is its static volume, or with
// volume keyframes the loudest key. Adjust moves the static volume and every
// key by `deltaDb`; Set moves them so that the level becomes `db`. Results
// stay within [-96, +12] dB. Both return the change actually applied (dB).
double clipLevelDb(const ProjectClip& clip);
double adjustClipGain(ProjectClip& clip, double deltaDb);
double setClipGain(ProjectClip& clip, double db);

// Paste Attributes / Remove Attributes (Premiere's Ctrl+Alt+V).
struct ClipAttributes {
    bool effects = false;   // the clip's effects, with their keyframes
    bool masks = false;     // masks (and the effects' references to them)
    bool volume = false;    // clip volume, volume keyframes and fades
    bool speed = false;     // speed / time remapping
    bool motion = false;    // Position, Scale, Rotation, Anchor Point (and keyframes)
    bool opacity = false;   // Opacity (and keyframes) and blend mode
    bool any() const { return effects || masks || volume || speed || motion || opacity; }
};
// Copies the chosen attributes of `source` to every clip in `targets`.
// Effects and masks are added after the target's own (with new ids);
// keyframes keep their position relative to the clip start; volume and
// speed replace the target's. A speed change ripples later clips (as Clip
// Speed / Duration does). Rejected when a target is on a locked track.
RippleResult pasteAttributes(std::vector<TimelineTrack>& tracks, const ProjectClip& source,
                             const ClipIdSet& targets, const ClipAttributes& what);
// Removes the chosen attributes: effects, masks, volume (back to 0 dB, no
// keyframes or fades) and speed (back to 100%, rippling later clips).
RippleResult removeAttributes(std::vector<TimelineTrack>& tracks, const ClipIdSet& targets, const ClipAttributes& what);

} // namespace TimelineEdit

#endif
