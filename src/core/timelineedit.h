#ifndef TIMELINEEDIT_H
#define TIMELINEEDIT_H

#include <functional>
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

} // namespace TimelineEdit

#endif
