// Timeline editing model: linked selection, group moves, delete, copy/paste,
// duplicate, link/unlink and their persistence.
#include "core/project.h"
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
    std::printf(failures ? "%d FAILURE(S)\n" : "All timeline edit tests passed\n", failures);
    return failures ? 1 : 0;
}
