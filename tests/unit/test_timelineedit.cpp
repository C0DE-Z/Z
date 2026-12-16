// Timeline editing model: linked selection, group moves, delete, copy/paste,
// duplicate, link/unlink and their persistence.
#include "core/project.h"
#include "core/timecode.h"
#include "core/captions.h"
#include "core/edl.h"
#include "core/timelineedit.h"
#include <QCoreApplication>
#include <cmath>
#include <cstdio>

namespace {
int failures = 0;
void check(bool condition, const char* what) {
    std::printf("%s %s\n", condition ? "ok:  " : "FAIL:", what);
    if (!condition) ++failures;
}

ProjectClip clip(const std::string& id, double start, double duration, const std::string& link = {}) {
    ProjectClip c;
    c.id = id;
    c.mediaId = "media";
    c.filePath = "media.mp4";
    c.timelineStart = start;
    c.sourceStart = 0.0;
    c.sourceDuration = duration;
    c.linkId = link;
    return c;
}

TimelineTrack track(int id, TimelineTrackType type) {
    TimelineTrack t;
    t.id = id;
    t.type = type;
    t.name = (type == TimelineTrackType::Audio ? "Audio " : "Video ") + std::to_string(id);
    return t;
}

// V1: v1 [0,4) linked to a1, v2 [5,7)   V2: (empty)   A1: a1 [0,4)   A2: a2 [10,12)
std::vector<TimelineTrack> sample() {
    std::vector<TimelineTrack> tracks;
    tracks.push_back(track(1, TimelineTrackType::Video));
    tracks.push_back(track(2, TimelineTrackType::Video));
    tracks.push_back(track(3, TimelineTrackType::Audio));
    tracks.push_back(track(4, TimelineTrackType::Audio));
    tracks[0].clips = {clip("v1", 0, 4, "L1"), clip("v2", 5, 2)};
    tracks[2].clips = {clip("a1", 0, 4, "L1")};
    tracks[3].clips = {clip("a2", 10, 2)};
    return tracks;
}

double startOf(const std::vector<TimelineTrack>& tracks, const std::string& id) {
    const ProjectClip* c = TimelineEdit::clipById(tracks, id);
    return c ? c->timelineStart : -1.0;
}
int trackOf(const std::vector<TimelineTrack>& tracks, const std::string& id) {
    return TimelineEdit::findClip(tracks, id).track;
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    using namespace TimelineEdit;
    {
        // Duplicate frame markers: footage shown by more than one video clip.
        std::vector<TimelineTrack> tracks;
        tracks.push_back(track(1, TimelineTrackType::Video));
        tracks.push_back(track(2, TimelineTrackType::Video));
        tracks.push_back(track(3, TimelineTrackType::Audio));
        ProjectClip a = clip("da", 0.0, 4.0);
        a.mediaId = "m";
        ProjectClip b = clip("db", 10.0, 4.0);
        b.mediaId = "m";
        b.sourceStart = 2.0;     // source 2..6: frames 2..4 repeat a's
        ProjectClip fast = clip("dc", 20.0, 1.0);
        fast.mediaId = "m";
        fast.sourceStart = 5.0;  // source 5..7 at 2x: frames 5..6 repeat b's
        fast.speed.speed = 2.0;
        ProjectClip other = clip("dd", 30.0, 4.0);
        other.mediaId = "n";
        ProjectClip sound = clip("de", 0.0, 4.0);
        sound.mediaId = "m";
        tracks[0].clips = {a, fast};
        tracks[1].clips = {b, other};
        tracks[2].clips = {sound};
        const auto dups = TimelineEdit::duplicateFrames(tracks);
        const auto rangeOf = [&](const std::string& id, size_t i, double& s, double& e) {
            const auto it = dups.find(id);
            if (it == dups.end() || i >= it->second.size()) return false;
            s = it->second[i].start;
            e = it->second[i].end;
            return true;
        };
        double s = 0.0;
        double e = 0.0;
        check(rangeOf("da", 0, s, e) && std::abs(s - 2.0) < 1e-9 && std::abs(e - 4.0) < 1e-9 && dups.at("da").size() == 1,
              "duplicate frames: a's frames 2..4 are repeated (timeline 2..4)");
        double s2 = 0.0;
        double e2 = 0.0;
        check(rangeOf("db", 0, s, e) && std::abs(s - 10.0) < 1e-9 && std::abs(e - 12.0) < 1e-9 &&
                  rangeOf("db", 1, s2, e2) && std::abs(s2 - 13.0) < 1e-9 && std::abs(e2 - 14.0) < 1e-9,
              "b repeats a's frames (10..12) and the fast clip's (13..14)");
        check(rangeOf("dc", 0, s, e) && std::abs(s - 20.0) < 1e-9 && std::abs(e - 20.5) < 1e-9,
              "a 2x clip maps the repeated source back through its speed (20.0..20.5)");
        check(!dups.count("dd") && !dups.count("de"), "other media and audio clips are not marked");
    }
    {
        std::vector<TimelineTrack> tracks;
        tracks.push_back(track(1, TimelineTrackType::Video));
        tracks.push_back(track(2, TimelineTrackType::Video));
        tracks.push_back(track(3, TimelineTrackType::Video));
        tracks.push_back(track(4, TimelineTrackType::Audio));
        tracks.push_back(track(5, TimelineTrackType::Audio));
        tracks[0].clips = {clip("x", 0.0, 1.0)};
        tracks[2].locked = true;
        const int removed = TimelineEdit::deleteEmptyTracks(tracks);
        check(removed == 2 && tracks.size() == 3 && tracks[0].id == 1 && tracks[1].id == 3 && tracks[2].id == 4,
              "Delete Empty Tracks: empty unlocked tracks go, a locked one stays, one audio track is kept");
    }
    {
        // EDL (CMX 3600): one video track and the audio tracks, cut events
        // in record order, M2 motion for speed, reel AX with clip names.
        std::vector<TimelineTrack> tracks;
        tracks.push_back(track(1, TimelineTrackType::Video));
        tracks.push_back(track(2, TimelineTrackType::Audio));
        ProjectClip first = clip("e1", 0.0, 2.0);
        first.filePath = "C:/media/interview.mp4";
        first.sourceStart = 10.0;
        ProjectClip fast = clip("e2", 2.0, 1.0);
        fast.filePath = "C:/media/broll.mov";
        fast.sourceStart = 4.0;
        fast.speed.speed = 2.0;
        ProjectClip title = clip("e3", 3.0, 1.0);
        title.generator = "text";
        tracks[0].clips = {first, fast, title};
        ProjectClip sound = clip("e4", 0.48, 2.52);
        sound.filePath = "C:/media/music.wav";
        sound.sourceStart = 1.0;
        tracks[1].clips = {sound};
        ProjectTransition dissolve;
        dissolve.pluginId = "cross_dissolve";
        dissolve.leftClipId = "e1";
        dissolve.rightClipId = "e2";
        dissolve.duration = 0.5;
        dissolve.cutTime = 2.0;
        tracks[0].transitions = {dissolve};
        Edl::Options options;
        options.title = "Test Cut";
        options.fps = 25.0;
        const Edl::Result edl = Edl::exportCmx3600(tracks, options);
        const QStringList lines = edl.text.split("\r\n");
        std::printf("%s\n", qPrintable(edl.text));
        check(edl.events == 3 && lines.value(0) == "TITLE: Test Cut" && lines.value(1) == "FCM: NON-DROP FRAME",
              "EDL header and three events (the title is left out)");
        check(lines.value(3) == "001  AX       V     C        00:00:10:00 00:00:12:00 00:00:00:00 00:00:02:00",
              "event 1: video cut with source and record timecode");
        check(lines.value(4) == "* FROM CLIP NAME: interview.mp4" && lines.value(5) == "* SOURCE FILE: C:/media/interview.mp4",
              "clip name and source file comments");
        check(lines.value(6).startsWith("* TRANSITION: ") && lines.value(6).contains("0.50 s at 00:00:02:00"),
              "the transition is noted");
        check(lines.value(8) == "002  AX       A     C        00:00:01:00 00:00:03:13 00:00:00:12 00:00:03:00",
              "event 2: the audio clip, in record order");
        check(lines.value(12) == "003  AX       V     C        00:00:04:00 00:00:05:00 00:00:02:00 00:00:03:00" &&
              lines.value(13) == "M2   AX       050.0                00:00:04:00",
              "event 3: 2x speed as an M2 line (50 fps at 25)");
        check(edl.notes.join(" ").contains("generated clip"), "left-out generated clips are reported");
        check(Edl::timecode(3661.5, 30) == "01:01:01:15", "timecode formatting");
    }

    {
        auto tracks = sample();
        const auto group = expandLinked(tracks, {"v1"});
        check(group == ClipIdSet({"v1", "a1"}), "selecting a linked clip selects its partner");
        check(expandLinked(tracks, {"v2"}) == ClipIdSet({"v2"}), "unlinked clips select alone");
        check(clipsInRange(tracks, 0, 3, 4.5, 11) == ClipIdSet({"v2", "a2"}), "range selection across tracks");
    }
    {
        auto tracks = sample();
        const auto result = moveClips(tracks, expandLinked(tracks, {"a1"}), 2.5, 0);
        check(result.ok && std::abs(startOf(tracks, "v1") - 2.5) < 1e-9 && std::abs(startOf(tracks, "a1") - 2.5) < 1e-9,
              "moving one side of a linked pair moves both, in sync");
    }
    {
        auto tracks = sample();
        const ClipIdSet selection = {"v1", "a1", "v2", "a2"};
        moveClips(tracks, selection, 1.0, 0);
        check(std::abs(startOf(tracks, "v2") - startOf(tracks, "v1") - 5.0) < 1e-9 &&
              std::abs(startOf(tracks, "a2") - startOf(tracks, "a1") - 10.0) < 1e-9, "group move keeps relative spacing");
        const auto clamped = moveClips(tracks, selection, -10.0, 0);
        check(clamped.ok && std::abs(startOf(tracks, "v1")) < 1e-9 && std::abs(startOf(tracks, "v2") - 5.0) < 1e-9,
              "group move clamps at time zero without collapsing spacing");
    }
    {
        auto tracks = sample();
        const auto result = moveClips(tracks, {"v1", "a1"}, 0.0, 1);
        check(result.ok && trackOf(tracks, "v1") == 1 && trackOf(tracks, "a1") == 3,
              "track moves step through tracks of each clip's own type");
        const auto created = moveClips(tracks, {"v1", "a1"}, 0.0, 1);
        check(created.ok && tracks.size() == 6 && tracks[trackOf(tracks, "v1")].type == TimelineTrackType::Video &&
              tracks[trackOf(tracks, "a1")].type == TimelineTrackType::Audio, "moving past the last track creates one of the right type");
        const auto invalid = moveClips(tracks, {"v2"}, 0.0, -5);
        check(!invalid.ok && trackOf(tracks, "v2") == 0, "impossible track move is rejected without changes");
    }
    {
        auto tracks = sample();
        tracks[2].locked = true;
        const auto result = moveClips(tracks, expandLinked(tracks, {"v1"}), 1.0, 0);
        check(!result.ok && std::abs(startOf(tracks, "v1")) < 1e-9, "a linked partner on a locked track blocks the move");
        tracks[2].locked = false;
        tracks[1].locked = true;
        const auto destination = moveClips(tracks, {"v2"}, 0.0, 1);
        check(!destination.ok && trackOf(tracks, "v2") == 0, "a locked destination track blocks the move");
    }
    {
        auto tracks = sample();
        ProjectTransition transition;
        transition.leftClipId = "v1";
        transition.rightClipId = "v2";
        tracks[0].transitions.push_back(transition);
        const int removed = deleteClips(tracks, expandLinked(tracks, {"v1"}));
        check(removed == 2 && !clipById(tracks, "v1") && !clipById(tracks, "a1"), "deleting a linked clip deletes the pair");
        check(tracks[0].transitions.empty(), "transitions attached to deleted clips are removed");
    }
    {
        auto tracks = sample();
        const Clipboard clipboard = copyClips(tracks, expandLinked(tracks, {"v1"}));
        const auto pasted = pasteClips(tracks, clipboard, 20.0);
        check(pasted.size() == 2, "paste creates new clips");
        std::string pastedLink;
        bool newIds = true;
        bool timesOk = true;
        for (const auto& id : pasted) {
            newIds = newIds && id != "v1" && id != "a1";
            const ProjectClip* c = clipById(tracks, id);
            timesOk = timesOk && std::abs(c->timelineStart - 20.0) < 1e-9;
            pastedLink = c->linkId;
        }
        check(newIds && timesOk, "pasted clips get new ids at the playhead");
        check(!pastedLink.empty() && pastedLink != "L1" && expandLinked(tracks, {*pasted.begin()}) == pasted,
              "pasted pair is linked to each other, not to the originals");
        check(expandLinked(tracks, {"v1"}) == ClipIdSet({"v1", "a1"}), "originals keep their own link");
        bool typesOk = true;
        for (const auto& id : pasted) {
            const auto at = findClip(tracks, id);
            const bool isAudio = clipById(tracks, id)->name.empty() && id.rfind("a1", 0) == 0;
            (void)isAudio;
            typesOk = typesOk && (id.rfind("a1", 0) == 0 ? tracks[at.track].type == TimelineTrackType::Audio
                                                        : tracks[at.track].type == TimelineTrackType::Video);
        }
        check(typesOk, "pasted audio lands on audio tracks and video on video tracks");
    }
    {
        auto tracks = sample();
        const auto copies = duplicateClips(tracks, {"v2"});
        check(copies.size() == 1 && std::abs(startOf(tracks, *copies.begin()) - 7.0) < 1e-9, "duplicate is placed after the selection");
    }
    {
        auto tracks = sample();
        check(!canLink(tracks, {"v1", "a1"}), "an existing pair can't be linked again");
        check(canUnlink(tracks, {"v1"}), "linked clip can be unlinked");
        unlinkClips(tracks, {"v1"});
        check(expandLinked(tracks, {"v1"}) == ClipIdSet({"v1"}) && clipById(tracks, "a1")->linkId.empty(),
              "unlinking frees both clips");
        check(!canLink(tracks, {"v1", "v2"}), "two video clips can't be linked");
        check(canLink(tracks, {"v2", "a2"}), "a video and an audio clip can be linked even when not adjacent");
        linkClips(tracks, {"v2", "a2"});
        check(expandLinked(tracks, {"a2"}) == ClipIdSet({"v2", "a2"}), "relinked clips select together");

        // Links survive save/load.
        Project::instance().getTracks() = tracks;
        Project::instance().fromJson(Project::instance().toJson());
        check(expandLinked(Project::instance().getTracks(), {"v2"}) == ClipIdSet({"v2", "a2"}), "link groups persist through save/load");
        Project::instance().clear();
    }
    {
        auto tracks = sample();
        tracks[0].clips[1].linkId = "orphan";
        normalizeLinks(tracks);
        check(clipById(tracks, "v2")->linkId.empty(), "single-member link groups are cleared");
        check(!expandLinked(tracks, {"v1"}).count("v2"), "same media file never implies a link");
    }
    {
        // Linked trimming: left edge moves start and in-point together for both sides.
        auto tracks = sample();
        tracks[0].clips[0].sourceStart = 1.0;
        tracks[2].clips[0].sourceStart = 1.0;
        const auto media = [](const ProjectClip&) { return 10.0; };
        auto r = trimClips(tracks, expandLinked(tracks, {"v1"}), TrimEdge::Left, 0.5, media);
        const ProjectClip* v = clipById(tracks, "v1");
        const ProjectClip* au = clipById(tracks, "a1");
        check(r.ok && std::abs(v->timelineStart - 0.5) < 1e-9 && std::abs(v->sourceStart - 1.5) < 1e-9 && std::abs(v->sourceDuration - 3.5) < 1e-9 &&
              std::abs(au->timelineStart - 0.5) < 1e-9 && std::abs(au->sourceStart - 1.5) < 1e-9, "linked left trim keeps both sides in sync");
        r = trimClips(tracks, expandLinked(tracks, {"a1"}), TrimEdge::Left, -5.0, media);
        check(r.ok && std::abs(r.appliedDelta + 0.5) < 1e-9 && std::abs(clipById(tracks, "v1")->timelineStart) < 1e-9,
              "left trim stops at the timeline start / media in-point");
        r = trimClips(tracks, {"v1", "a1"}, TrimEdge::Right, 100.0, media);
        check(r.ok && std::abs(clipById(tracks, "v1")->sourceStart + clipById(tracks, "v1")->sourceDuration - 10.0) < 1e-9,
              "right trim stops at the end of the media");
        r = trimClips(tracks, {"v1"}, TrimEdge::Right, -100.0, media);
        check(r.ok && clipById(tracks, "v1")->sourceDuration >= 1.0 / 30.0 - 1e-9, "a clip can't be trimmed to nothing");
        tracks[2].locked = true;
        r = trimClips(tracks, {"v1", "a1"}, TrimEdge::Right, 0.1, media);
        check(!r.ok, "locked partner blocks the trim");
    }
    {
        // Copy/paste carries transitions between copied clips.
        auto tracks = sample();
        tracks[0].clips[1].timelineStart = 4.0;
        ProjectTransition t;
        t.id = "t";
        t.pluginId = "cross_dissolve";
        t.leftClipId = "v1";
        t.rightClipId = "v2";
        t.cutTime = 4.0;
        tracks[0].transitions.push_back(t);
        const auto pasted = pasteClips(tracks, copyClips(tracks, {"v1", "v2"}), 20.0);
        bool found = false;
        for (const auto& tr : tracks[0].transitions) {
            if (tr.id != "t" && pasted.count(tr.leftClipId) && pasted.count(tr.rightClipId) && std::abs(tr.cutTime - 24.0) < 1e-9) found = true;
        }
        check(found, "pasted clips keep their transition, remapped and moved");
        const auto alone = pasteClips(tracks, copyClips(tracks, {"v1"}), 40.0);
        check(tracks[0].transitions.size() == 2, "a transition is only copied with both of its clips");
    }
    // ------------------------------------------------------------------
    // Premiere-style ripple and range edits.
    const auto near = [](double a, double b) { return std::abs(a - b) < 1e-6; };
    {
        // Ripple Delete closes the gap on the clips' tracks and every
        // sync-locked track.
        auto tracks = sample();
        const auto r = rippleDeleteClips(tracks, {"v1", "a1"});
        check(r.ok && r.clipsRemoved == 2 && near(r.closed, 4.0), "ripple delete removes the clips and closes their time");
        check(near(startOf(tracks, "v2"), 1.0) && near(startOf(tracks, "a2"), 6.0),
              "later clips on the same and sync-locked tracks move up together");
    }
    {
        // A sync-locked track with a clip inside the removed time blocks the
        // ripple (it would be overlapped); turning its Sync Lock off or locking
        // it leaves it in place instead.
        auto tracks = sample();
        tracks[3].clips.push_back(clip("music", 0.0, 20.0));
        const auto before = tracks[3].clips.size();
        auto r = rippleDeleteClips(tracks, {"v1", "a1"});
        check(!r.ok && r.error.find("Audio 4") != std::string::npos && clipById(tracks, "v1") && near(startOf(tracks, "v2"), 5.0),
              "ripple delete is refused when a sync-locked track has a clip in that time (nothing changes)");
        tracks[3].syncLocked = false;
        r = rippleDeleteClips(tracks, {"v1", "a1"});
        check(r.ok && near(startOf(tracks, "v2"), 1.0) && near(startOf(tracks, "music"), 0.0) && near(startOf(tracks, "a2"), 10.0) &&
              tracks[3].clips.size() == before, "with Sync Lock off the track stays where it is");
        auto locked = sample();
        locked[3].clips.push_back(clip("music", 0.0, 20.0));
        locked[3].locked = true;
        r = rippleDeleteClips(locked, {"v1", "a1"});
        check(r.ok && near(startOf(locked, "music"), 0.0), "locked tracks never move");
        r = rippleDeleteClips(locked, {"music"});
        check(!r.ok, "a clip on a locked track can't be ripple deleted");
    }
    {
        // Gaps.
        auto tracks = sample();
        double g0 = 0.0;
        double g1 = 0.0;
        check(gapAt(tracks, 0, 4.5, g0, g1) && near(g0, 4.0) && near(g1, 5.0), "the gap between two clips is found");
        check(!gapAt(tracks, 0, 2.0, g0, g1) && !gapAt(tracks, 0, 9.0, g0, g1), "no gap on a clip or after the last clip");
        check(gapAt(tracks, 3, 3.0, g0, g1) && near(g0, 0.0) && near(g1, 10.0), "the gap before a track's first clip starts at 0");
        const auto r = rippleDeleteGap(tracks, 0, 4.0, 5.0);
        check(r.ok && near(startOf(tracks, "v2"), 4.0) && near(startOf(tracks, "a2"), 9.0) && near(startOf(tracks, "a1"), 0.0),
              "ripple deleting a gap pulls later clips (and sync-locked tracks) back");
        auto blocked = sample();
        blocked[2].clips.push_back(clip("a3", 4.0, 1.0));
        check(!rippleDeleteGap(blocked, 0, 4.0, 5.0).ok && near(startOf(blocked, "v2"), 5.0),
              "a gap is only closed when the sync-locked tracks are empty there too");
    }
    {
        // Lift leaves a gap; both sides of a cut clip keep their footage and
        // the right halves of a linked pair stay linked to each other.
        auto tracks = sample();
        const auto r = liftRange(tracks, 1.0, 2.0);
        check(r.ok && r.clipsRemoved == 2, "lift removes the range from every unlocked track");
        const ProjectClip* left = clipById(tracks, "v1");
        check(left && near(left->sourceDuration, 1.0), "lift: the clip before the range ends at the In point");
        const ProjectClip* right = nullptr;
        for (const auto& c : tracks[0].clips) if (near(c.timelineStart, 2.0)) right = &c;
        check(right && near(right->sourceStart, 2.0) && near(right->sourceDuration, 2.0), "lift: the clip after the range keeps its footage and place");
        check(right && expandLinked(tracks, {right->id}).size() == 2 && left && expandLinked(tracks, {left->id}).size() == 2,
              "lift: both halves stay linked to their audio");
        check(near(startOf(tracks, "v2"), 5.0), "lift moves nothing");
    }
    {
        auto tracks = sample();
        const auto r = extractRange(tracks, 1.0, 2.0);
        check(r.ok && near(r.closed, 1.0), "extract removes the range");
        const ProjectClip* right = nullptr;
        for (const auto& c : tracks[0].clips) if (near(c.timelineStart, 1.0)) right = &c;
        check(right && near(right->sourceStart, 2.0) && near(startOf(tracks, "v2"), 4.0) && near(startOf(tracks, "a2"), 9.0),
              "extract closes the gap on every sync-locked track");
        auto noSync = sample();
        noSync[3].syncLocked = false;
        extractRange(noSync, 1.0, 2.0);
        check(near(startOf(noSync, "a2"), 10.0), "extract leaves tracks with Sync Lock off alone");
    }
    {
        // Q / W: ripple trim the clip under the playhead to it.
        auto tracks = sample();
        auto r = rippleTrimToTime(tracks, {"v1", "a1"}, 1.5, true);
        const ProjectClip* v = clipById(tracks, "v1");
        check(r.ok && near(r.closed, 1.5), "Q removes from the clip start to the playhead");
        bool trimmedStart = false;
        for (const auto& c : tracks[0].clips) {
            if (near(c.timelineStart, 0.0) && near(c.sourceStart, 1.5) && near(c.sourceDuration, 2.5)) trimmedStart = true;
        }
        check(trimmedStart && !v && near(startOf(tracks, "v2"), 3.5), "Q: the clip now starts at the playhead's frame, later clips move up");
        auto w = sample();
        r = rippleTrimToTime(w, {"v1", "a1"}, 1.0, false);
        check(r.ok && near(clipById(w, "v1")->sourceDuration, 1.0) && near(startOf(w, "v2"), 2.0) && near(startOf(w, "a2"), 7.0),
              "W removes from the playhead to the clip end");
        check(!rippleTrimToTime(w, {"v2"}, 9.0, true).ok, "Q/W need the playhead over the clip");
    }
    {
        // Add Edit (Ctrl+Shift+K) and the razor: both halves keep their
        // effects (new instance ids) and a transition at the clip's end
        // follows the right half.
        auto tracks = sample();
        tracks[0].clips[0].useClipEffects = true;
        AppliedEffect fx;
        fx.instanceId = "fx";
        fx.pluginId = "vhs";
        tracks[0].clips[0].effects.push_back(fx);
        tracks[0].clips[1].timelineStart = 4.0;
        ProjectTransition t;
        t.id = "t";
        t.pluginId = "cross_dissolve";
        t.leftClipId = "v1";
        t.rightClipId = "v2";
        t.cutTime = 4.0;
        tracks[0].transitions.push_back(t);
        tracks[3].locked = true;
        tracks[3].clips[0].timelineStart = 1.0;
        const int cuts = addEdit(tracks, 2.0);
        check(cuts == 2, "add edit cuts every unlocked clip under the playhead (not locked tracks)");
        const ProjectClip* rightV = nullptr;
        for (const auto& c : tracks[0].clips) if (near(c.timelineStart, 2.0)) rightV = &c;
        check(rightV && rightV->effects.size() == 1 && rightV->effects[0].instanceId != "fx" &&
              clipById(tracks, "v1")->effects.size() == 1, "both halves of a cut keep the clip's effects");
        check(rightV && tracks[0].transitions.size() == 1 && tracks[0].transitions[0].leftClipId == rightV->id,
              "a transition at the clip's end follows the right half");
        check(rightV && expandLinked(tracks, {rightV->id}).size() == 2, "the right halves of a linked pair are linked");
        check(near(startOf(tracks, "a2"), 1.0) && tracks[3].clips.size() == 1, "locked tracks are not cut");
    }
    {
        const auto points = editPoints(sample());
        check(points.size() == 6 && near(points[2], 5.0), "edit points are every clip start and end");
        check(near(previousEditPoint(points, 4.5), 4.0) && near(nextEditPoint(points, 4.5), 5.0), "previous / next edit point");
        check(near(previousEditPoint(points, 4.0), 0.0) && near(nextEditPoint(points, 4.0), 5.0), "from an edit point to the next one");
        check(std::isnan(nextEditPoint(points, 12.0)), "no edit point after the end");
    }
    {
        // Enable / disable, Sync Lock: persisted.
        auto tracks = sample();
        check(setClipsEnabled(tracks, {"v1", "a1"}, false) == 2 && !clipById(tracks, "v1")->enabled, "clips can be disabled");
        tracks[1].syncLocked = false;
        Project::instance().getTracks() = tracks;
        const QJsonObject json = Project::instance().toJson();
        Project::instance().fromJson(json);
        const auto& loaded = Project::instance().getTracks();
        check(!clipById(loaded, "v1")->enabled && clipById(loaded, "v2")->enabled, "disabled clips stay disabled after save/load");
        check(!loaded[1].syncLocked && loaded[0].syncLocked, "Sync Lock persists (on by default)");
        Project::instance().clear();
    }
    {
        // Moving a clip carries its own effect keyframes (they run on
        // timeline time).
        auto tracks = sample();
        ProjectClip& v = tracks[0].clips[1];
        v.useClipEffects = true;
        AppliedEffect fx;
        fx.instanceId = "fx";
        fx.pluginId = "glow";
        ShaderParameter p;
        p.name = "amount";
        p.curve.insertKeyframe(5.5, 0.2);
        p.curve.insertKeyframe(6.5, 0.8);
        fx.parameters.push_back(p);
        v.effects.push_back(fx);
        moveClips(tracks, {"v2"}, 3.0, 0);
        const auto& keys = clipById(tracks, "v2")->effects[0].parameters[0].curve.getKeyframes();
        check(near(keys[0].time, 8.5) && near(keys[1].time, 9.5), "a moved clip's effect keyframes move with it");
    }
    {
        // Paste Attributes: effects (with the masks they use), volume and
        // speed, at the same place relative to the clip.
        auto tracks = sample();
        ProjectClip& source = tracks[0].clips[0]; // v1 [0, 4)
        source.useClipEffects = true;
        ClipMask mask;
        mask.id = "m1";
        source.masks.push_back(mask);
        ClipMask unused;
        unused.id = "m2";
        source.masks.push_back(unused);
        AppliedEffect fx;
        fx.instanceId = "fx";
        fx.pluginId = "glow";
        fx.maskRefs = {{"m1", true}};
        ShaderParameter p;
        p.name = "amount";
        p.curve.insertKeyframe(1.0, 0.5);
        fx.parameters.push_back(p);
        source.effects.push_back(fx);
        source.volume = 0.5;
        source.gainKeys = {{0.5, -6.0, false}};
        source.fadeIn = 0.25;
        source.speed.speed = 2.0;
        const ProjectClip sourceCopy = source;
        ClipAttributes what;
        what.effects = true;
        what.volume = true;
        what.speed = true;
        auto r = pasteAttributes(tracks, sourceCopy, {"v2"}, what);
        const ProjectClip* target = clipById(tracks, "v2");
        check(r.ok && target->effects.size() == 1 && target->effects[0].instanceId != "fx", "effects are pasted with new ids");
        check(near(target->effects[0].parameters[0].curve.getKeyframes()[0].time, 6.0),
              "effect keyframes keep their place relative to the clip start");
        check(target->masks.size() == 1 && target->effects[0].maskRefs.size() == 1 &&
              target->effects[0].maskRefs[0].maskId == target->masks[0].id && target->effects[0].maskRefs[0].outside,
              "the masks an effect uses come with it, and its references follow");
        check(near(target->volume, 0.5) && target->gainKeys.size() == 1 && near(target->gainKeys[0].sourceTime, 0.5) &&
              near(target->fadeIn, 0.25), "volume, keyframes and fades are pasted");
        check(near(target->speed.speed, 2.0) && near(target->sourceDuration, 1.0), "speed is pasted and the duration follows");
        r = removeAttributes(tracks, {"v2"}, what);
        target = clipById(tracks, "v2");
        check(r.ok && target->effects.empty() && target->gainKeys.empty() && near(target->volume, 1.0) &&
              target->speed.isIdentity() && near(target->sourceDuration, 2.0), "remove attributes restores the defaults");
        tracks[0].locked = true;
        check(!pasteAttributes(tracks, sourceCopy, {"v2"}, what).ok, "paste attributes respects locked tracks");
    }

    // ------------------------------------------------------------------
    // Trim tools.
    const auto media10 = [](const ProjectClip&) { return 10.0; };
    {
        // Ripple Edit, right edge: v1 (and a1) shorten by 1 s; everything
        // after moves up, nothing overlaps.
        auto tracks = sample(); // v1 [0,4) L1 a1; v2 [5,7); a2 [10,12)
        auto r = rippleTrim(tracks, {"v1", "a1"}, TrimEdge::Right, -1.0, media10);
        check(r.ok && near(clipById(tracks, "v1")->sourceDuration, 3.0) && near(startOf(tracks, "v2"), 4.0) &&
              near(startOf(tracks, "a2"), 9.0), "ripple trim (right edge) moves later clips by the change");
        r = rippleTrim(tracks, {"v1", "a1"}, TrimEdge::Right, 2.0, media10);
        check(r.ok && near(clipById(tracks, "v1")->sourceDuration, 5.0) && near(startOf(tracks, "v2"), 6.0),
              "ripple trim can lengthen too");
        // Left edge: the start stays, the in-point moves; later clips move up.
        auto left = sample();
        r = rippleTrim(left, {"v1", "a1"}, TrimEdge::Left, 1.5, media10);
        const ProjectClip* v = clipById(left, "v1");
        check(r.ok && near(v->timelineStart, 0.0) && near(v->sourceStart, 1.5) && near(v->sourceDuration, 2.5) &&
              near(startOf(left, "v2"), 3.5), "ripple trim (left edge) keeps the start and changes the in-point");
        // A clip on a sync-locked track in the way limits the shortening.
        auto blocked = sample();
        blocked[3].clips[0].timelineStart = 5.0;          // A2: a2 [5, 7)
        blocked[3].clips.push_back(clip("fx", 3.0, 1.5)); // A2: fx [3, 4.5) spans the edit point
        r = rippleTrim(blocked, {"v1", "a1"}, TrimEdge::Right, -2.0, media10);
        check(r.ok && near(r.appliedDelta, -0.5) && near(startOf(blocked, "a2"), 4.5) && near(startOf(blocked, "fx"), 3.0),
              "ripple trim never pulls a sync-locked clip into another one (limited to the room there)");
    }
    {
        // Rolling Edit: the cut between v1 and v2 moves; the overall length doesn't.
        auto tracks = sample();
        tracks[0].clips[1].timelineStart = 4.0; // v1 [0,4) | v2 [4,6)
        tracks[0].clips[1].sourceStart = 3.0;
        auto r = rollEdit(tracks, {"v1"}, TrimEdge::Right, 0.5, media10);
        const ProjectClip* v1 = clipById(tracks, "v1");
        const ProjectClip* v2 = clipById(tracks, "v2");
        check(r.ok && near(v1->sourceDuration, 4.5) && near(v2->timelineStart, 4.5) && near(v2->sourceStart, 3.5) &&
              near(v2->sourceDuration, 1.5) && near(v2->timelineStart + v2->sourceDuration, 6.0),
              "rolling edit moves the cut: one clip longer, the other shorter, the end unchanged");
        r = rollEdit(tracks, {"v2"}, TrimEdge::Left, -10.0, media10);
        check(r.ok && near(clipById(tracks, "v2")->sourceStart, 0.0) && near(clipById(tracks, "v1")->sourceDuration, 1.0),
              "rolling edit stops at the neighbour's media");
    }
    {
        // Slip: same place and length, other footage.
        auto tracks = sample();
        tracks[0].clips[1].sourceStart = 2.0; // v2 [5,7) plays 2..4
        ClipMask mask;
        mask.id = "m";
        mask.posXCurve.insertKeyframe(0.5, 0.2);
        tracks[0].clips[1].masks.push_back(mask);
        auto r = slipClips(tracks, {"v2"}, 1.0, media10); // drag right: earlier footage
        const ProjectClip* v2 = clipById(tracks, "v2");
        check(r.ok && near(v2->timelineStart, 5.0) && near(v2->sourceDuration, 2.0) && near(v2->sourceStart, 1.0),
              "slip shows earlier footage without moving or resizing the clip");
        check(near(v2->masks[0].posXCurve.getKeyframes()[0].time, 1.5), "slipped masks stay on their footage");
        r = slipClips(tracks, {"v2"}, 5.0, media10);
        check(r.ok && near(clipById(tracks, "v2")->sourceStart, 0.0), "slip stops at the start of the media");
        r = slipClips(tracks, {"v2"}, -20.0, media10);
        check(r.ok && near(clipById(tracks, "v2")->sourceStart, 8.0), "slip stops at the end of the media");
    }
    {
        // Slide: v2 moves between v1 and v3; they absorb the change.
        auto tracks = sample();
        tracks[0].clips[1].timelineStart = 4.0;               // v1 [0,4) | v2 [4,6) | v3 [6,9)
        tracks[0].clips[1].sourceStart = 4.0;
        tracks[0].clips.push_back(clip("v3", 6.0, 3.0));
        tracks[0].clips.back().sourceStart = 2.0;
        auto r = slideClips(tracks, {"v2"}, 1.0, media10);
        check(r.ok && near(startOf(tracks, "v2"), 5.0) && near(clipById(tracks, "v2")->sourceStart, 4.0) &&
              near(clipById(tracks, "v1")->sourceDuration, 5.0) && near(startOf(tracks, "v3"), 7.0) &&
              near(clipById(tracks, "v3")->sourceStart, 3.0) && near(clipById(tracks, "v3")->sourceDuration, 2.0),
              "slide moves the clip; the clip before gets longer, the one after shorter");
        r = slideClips(tracks, {"v2"}, 10.0, media10);
        check(r.ok && near(clipById(tracks, "v3")->sourceDuration, 1.0 / 30.0), "slide stops before the next clip vanishes");
    }
    {
        // Frame holds.
        ClipSpeed hold;
        hold.hold = true;
        const ClipTimeMap map(2.5, 4.0, hold);
        check(map.hold() && near(map.sourceAt(0.0), 2.5) && near(map.sourceAt(3.9), 2.5) && near(map.sourceSpan(), 0.0),
              "a frame hold shows one frame for its whole length");
        auto tracks = sample();
        tracks[0].clips[0].sourceStart = 1.0; // v1 [0,4) plays 1..5
        auto r = addFrameHold(tracks, "v1", 1.5);
        const ProjectClip* held = clipById(tracks, r.clip);
        check(r.ok && held && held->speed.hold && near(held->timelineStart, 1.5) && near(held->sourceStart, 2.5) &&
              near(held->sourceDuration, 2.5), "Add Frame Hold: from the playhead on, the clip holds that frame");
        check(near(clipById(tracks, "a1")->sourceDuration, 4.0) && held->linkId.empty() &&
              expandLinked(tracks, {"v1"}).count("a1"), "the linked audio keeps playing (not cut)");
        Project::instance().getTracks() = tracks;
        Project::instance().fromJson(Project::instance().toJson());
        check(clipById(Project::instance().getTracks(), r.clip)->speed.hold, "frame holds survive save/load");
        Project::instance().clear();
        auto trims = tracks;
        const auto t = trimClips(trims, {r.clip}, TrimEdge::Right, 20.0, media10);
        check(t.ok && near(clipById(trims, r.clip)->sourceDuration, 22.5), "a frame hold can be stretched to any length");

        auto insert = sample();
        r = insertFrameHold(insert, "v1", 1.0, 2.0);
        held = clipById(insert, r.clip);
        check(r.ok && held && held->speed.hold && near(held->timelineStart, 1.0) && near(held->sourceDuration, 2.0) &&
              near(held->sourceStart, 1.0), "Insert Frame Hold Segment adds a still of the frame at the playhead");
        check(near(startOf(insert, "v2"), 7.0) && near(startOf(insert, "a2"), 12.0) && insert[2].clips.size() == 2,
              "later clips (and sync-locked tracks) move later by the hold's length");
        check(!addFrameHold(insert, "a1", 0.5).ok, "audio clips can't hold a frame");
    }
    {
        // Groups.
        auto tracks = sample();
        check(canGroup(tracks, {"v2", "a2"}) && !canGroup(tracks, {"v2"}), "two or more clips can be grouped");
        groupClips(tracks, {"v2", "a2"});
        check(expandGroups(tracks, {"a2"}) == ClipIdSet({"v2", "a2"}), "selecting one grouped clip selects the group");
        check(expandLinked(tracks, {"v2"}) == ClipIdSet({"v2"}), "a group is not a link (they don't trim together)");
        const auto pasted = pasteClips(tracks, copyClips(tracks, {"v2", "a2"}), 20.0);
        check(expandGroups(tracks, {*pasted.begin()}) == pasted, "pasted clips form their own group");
        deleteClips(tracks, {"a2"});
        check(clipById(tracks, "v2")->groupId.empty(), "a group of one dissolves");
        groupClips(tracks, {"v1", "v2"});
        ungroupClips(tracks, {"v1"});
        check(clipById(tracks, "v1")->groupId.empty() && clipById(tracks, "v2")->groupId.empty(), "ungroup");
    }
    {
        // Source edits: Insert (",") and Overwrite (".").
        auto tracks = sample();
        ProjectClip source = clip("s", 0.0, 1.5);
        source.sourceStart = 2.0;
        source.linkId = "LS";
        ProjectClip sourceAudio = source;
        sourceAudio.id = "s_a";
        std::vector<PlacedClip> placed{{0, source}, {2, sourceAudio}};
        auto inserted = tracks;
        auto r = insertClips(inserted, 2.0, placed);
        const ProjectClip* v1Right = nullptr;
        for (const auto& c : inserted[0].clips) {
            if (c.id != "v1" && c.id != "s" && c.id != "v2") v1Right = &c;
        }
        check(r.ok && r.clip == "s" && near(startOf(inserted, "s"), 2.0) && near(startOf(inserted, "s_a"), 2.0),
              "insert places the source clips at the playhead on their tracks");
        check(near(clipById(inserted, "v1")->sourceDuration, 2.0) && v1Right && near(v1Right->timelineStart, 3.5) &&
                  near(v1Right->sourceStart, 2.0), "insert cuts the clip under the playhead and moves its rest right");
        check(near(startOf(inserted, "v2"), 6.5) && near(startOf(inserted, "a2"), 11.5),
              "later clips, and sync-locked tracks, move right by the inserted length");
        check(clipById(inserted, "s")->linkId == clipById(inserted, "s_a")->linkId, "the inserted pair stays linked");

        auto overwritten = tracks;
        r = overwriteClips(overwritten, 1.0, placed);
        check(r.ok && near(startOf(overwritten, "s"), 1.0) && near(startOf(overwritten, "v2"), 5.0) &&
                  near(startOf(overwritten, "a2"), 10.0), "overwrite moves nothing");
        double covered = 0.0;
        for (const auto& c : overwritten[0].clips) {
            if (c.id == "s") continue;
            const double overlap = std::min(c.timelineStart + c.sourceDuration, 2.5) - std::max(c.timelineStart, 1.0);
            covered += std::max(0.0, overlap);
        }
        check(near(covered, 0.0) && near(clipById(overwritten, "v1")->sourceDuration, 1.0),
              "overwrite replaces what was under the source range");
        const ProjectClip* tail = nullptr;
        const ProjectClip* audioTail = nullptr;
        for (const auto& c : overwritten[0].clips) {
            if (near(c.timelineStart, 2.5)) tail = &c;
        }
        for (const auto& c : overwritten[2].clips) {
            if (near(c.timelineStart, 2.5)) audioTail = &c;
        }
        check(tail && near(tail->sourceStart, 2.5) && near(tail->sourceDuration, 1.5) && audioTail &&
                  !tail->linkId.empty() && tail->linkId == audioTail->linkId,
              "the rest of the overwritten clip keeps its footage, and its audio stays linked");

        auto locked = tracks;
        locked[0].locked = true;
        check(!insertClips(locked, 1.0, placed).ok && !overwriteClips(locked, 1.0, placed).ok &&
                  locked[0].clips.size() == 2, "a locked target track refuses source edits");
        ProjectClip empty = source;
        empty.sourceDuration = 0.0;
        check(!insertClips(tracks, 1.0, {{0, empty}}).ok, "an empty source range is refused");
    }
    {
        // SubRip captions.
        QString warning;
        const auto cues = Captions::parseSrt(QString::fromUtf8("\xEF\xBB\xBF" "1\r\n00:00:01,000 --> 00:00:02,500\r\n<i>Hello</i> there\r\n\r\n"
                                                             "00:00:03.25 --> 00:00:04,000 X1:10 X2:20\nTwo\nlines\n2\n"
                                                             "00:01:00,000 --> 00:00:59,000\nbad\n\n3\n01:00:00,5 --> 01:00:01,000\nLast"),
                                             &warning);
        check(cues.size() == 3 && near(cues[0].start, 1.0) && near(cues[0].end, 2.5) && cues[0].text == "Hello there",
              "SRT: CRLF, byte-order mark and tags");
        check(near(cues[1].start, 3.25) && cues[1].text == "Two\nlines", "SRT: '.' decimals, settings after the times, no blank line");
        check(near(cues[2].start, 3600.5) && cues[2].text == "Last" && warning.contains("skipped"), "SRT: an invalid cue is skipped");
        const QString written = Captions::formatSrt(cues);
        check(written.startsWith("1\n00:00:01,000 --> 00:00:02,500\nHello there\n\n2\n00:00:03,250"), "SRT is written in the standard form");
        check(Captions::parseSrt(written).size() == 3, "written captions read back");
    }
    {
        // Rate Stretch.
        auto tracks = sample();
        auto r = rateStretch(tracks, {"v1", "a1"}, TrimEdge::Right, 2.0);
        const ProjectClip* v1 = clipById(tracks, "v1");
        const ProjectClip* a1 = clipById(tracks, "a1");
        check(r.ok && near(r.appliedDelta, 1.0) && near(v1->sourceDuration, 5.0) && near(v1->speed.speed, 0.8) &&
                  near(v1->timeMap().sourceSpan(), 4.0) && near(a1->sourceDuration, 5.0),
              "rate stretch slows the clip (and its linked audio) up to the next clip");
        auto faster = sample();
        r = rateStretch(faster, {"v1"}, TrimEdge::Right, -2.0);
        check(r.ok && near(clipById(faster, "v1")->sourceDuration, 2.0) && near(clipById(faster, "v1")->speed.speed, 2.0),
              "dragging the end in speeds the clip up (same footage)");
        auto left = sample();
        r = rateStretch(left, {"v2"}, TrimEdge::Left, -3.0);
        const ProjectClip* v2 = clipById(left, "v2");
        check(r.ok && near(v2->timelineStart, 4.0) && near(v2->timelineStart + v2->sourceDuration, 7.0) &&
                  near(v2->speed.speed, 2.0 / 3.0), "the left edge stretches back to the previous clip; the end stays");
        auto held = sample();
        held[0].clips[1].speed.hold = true;
        check(!rateStretch(held, {"v2"}, TrimEdge::Right, 1.0).ok, "a frame hold can't be rate stretched");
    }
    {
        // Audio Gain.
        ProjectClip c = clip("g", 0.0, 2.0);
        check(near(adjustClipGain(c, -6.0), -6.0) && near(clipLevelDb(c), -6.0), "adjust gain moves the clip volume");
        check(near(setClipGain(c, 3.0), 9.0) && near(clipLevelDb(c), 3.0), "set gain");
        check(near(adjustClipGain(c, 20.0), 9.0) && near(clipLevelDb(c), 12.0), "gain is limited to +12 dB");
        c.gainKeys = {{0.0, -10.0, false}, {1.0, -4.0, false}};
        adjustClipGain(c, 2.0);
        check(near(c.gainKeys[0].gainDb, -8.0) && near(c.gainKeys[1].gainDb, -2.0) && near(clipLevelDb(c), -2.0),
              "with keyframes, gain moves every key (the level is the loudest key)");
    }
    {
        // Typed timecodes.
        double t = -1.0;
        check(Timecode::parse("00:00:05:12", 30.0, 0.0, t) && near(t, 5.4), "HH:MM:SS:FF");
        check(Timecode::parse("512", 30.0, 0.0, t) && near(t, 5.4), "digits fill from the right (5 s 12 frames)");
        check(Timecode::parse("1:02.5", 30.0, 0.0, t) && near(t, 62.5), "minutes:seconds.decimals");
        check(Timecode::parse("2.5s", 30.0, 0.0, t) && near(t, 2.5), "seconds with s");
        check(Timecode::parse("+15", 30.0, 10.0, t) && near(t, 10.5), "+frames from the current time");
        check(Timecode::parse("-1:00", 25.0, 10.0, t) && near(t, 9.0), "-timecode from the current time");
        check(!Timecode::parse("abc", 30.0, 0.0, t) && !Timecode::parse("", 30.0, 0.0, t), "rubbish is refused");
    }

    std::printf(failures ? "%d FAILURE(S)\n" : "All timeline edit tests passed\n", failures);
    return failures ? 1 : 0;
}
