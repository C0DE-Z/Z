#include "timelineedit.h"
#include "core/effectmasks.h"
#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <atomic>
#include <chrono>

namespace TimelineEdit {

ClipLocation findClip(const std::vector<TimelineTrack>& tracks, const std::string& clipId) {
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        const auto& clips = tracks[t].clips;
        for (int c = 0; c < static_cast<int>(clips.size()); ++c) {
            if (clips[c].id == clipId) return {t, c};
        }
    }
    return {};
}

const ProjectClip* clipById(const std::vector<TimelineTrack>& tracks, const std::string& clipId) {
    const ClipLocation at = findClip(tracks, clipId);
    return at ? &tracks[at.track].clips[at.clip] : nullptr;
}

std::vector<TransitionCut> transitionCuts(const TimelineTrack& track) {
    std::vector<TransitionCut> result;
    if (track.clips.size() < 2) return result;
    // position tolerance is for rounding only. a short gap isn't an edit point
    constexpr double tolerance = 1e-3;
    std::vector<const ProjectClip*> byStart;
    byStart.reserve(track.clips.size());
    for (const auto& clip : track.clips) byStart.push_back(&clip);
    const auto earlier = [](auto* a, auto* b) { return a->timelineStart < b->timelineStart; };
    if (!std::is_sorted(byStart.begin(), byStart.end(), earlier)) {
        std::stable_sort(byStart.begin(), byStart.end(), earlier);
    }
    result.reserve(byStart.size() - 1);
    for (const auto* left : byStart) {
        const double end = left->timelineStart + left->sourceDuration;
        auto next = std::lower_bound(byStart.begin(), byStart.end(), end - tolerance,
            [](auto* clip, double time) { return clip->timelineStart < time; });
        const ProjectClip* right = nullptr;
        for (; next != byStart.end() && (*next)->timelineStart <= end + tolerance; ++next) {
            if ((*next)->timelineStart <= left->timelineStart) continue;
            if (!right || std::abs((*next)->timelineStart - end) < std::abs(right->timelineStart - end)) right = *next;
        }
        if (right) result.push_back({left, right});
    }
    return result;
}

TransitionCut nearestTransitionCut(const TimelineTrack& track, double time, const ProjectClip* touching) {
    TransitionCut best;
    for (const auto& cut : transitionCuts(track)) {
        if (touching && cut.left != touching && cut.right != touching) continue;
        if (!best || std::abs(cut.time() - time) < std::abs(best.time() - time)) best = cut;
    }
    return best;
}

std::vector<std::string> audibleClipsIn(const std::vector<TimelineTrack>& tracks, const std::set<std::string>& selection) {
    const bool dedicatedAudio = std::any_of(tracks.begin(), tracks.end(),
        [](const TimelineTrack& track) { return track.type == TimelineTrackType::Audio; });
    std::vector<std::string> ids;
    for (const auto& track : tracks) {
        if (dedicatedAudio && track.type != TimelineTrackType::Audio) continue;
        for (const auto& clip : track.clips) {
            if (selection.count(clip.id) && clip.generator.empty()) ids.push_back(clip.id);
        }
    }
    return ids;
}

bool isLinkedPair(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    if (ids.size() != 2) return false;
    const auto first = findClip(tracks, *ids.begin());
    const auto second = findClip(tracks, *ids.rbegin());
    if (!first || !second || tracks[first.track].type == tracks[second.track].type) return false;
    const auto& link = tracks[first.track].clips[first.clip].linkId;
    return !link.empty() && link == tracks[second.track].clips[second.clip].linkId;
}

ClipIdSet expandLinked(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    std::set<std::string> links;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (ids.count(clip.id) && !clip.linkId.empty()) links.insert(clip.linkId);
        }
    }
    ClipIdSet result = existingOnly(tracks, ids);
    if (links.empty()) return result;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!clip.linkId.empty() && links.count(clip.linkId)) result.insert(clip.id);
        }
    }
    return result;
}

ClipIdSet existingOnly(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    ClipIdSet result;
    if (ids.empty()) return result;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (ids.count(clip.id)) result.insert(clip.id);
        }
    }
    return result;
}

bool anyOnLockedTrack(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    for (const auto& track : tracks) {
        if (!track.locked) continue;
        for (const auto& clip : track.clips) {
            if (ids.count(clip.id)) return true;
        }
    }
    return false;
}

ClipIdSet clipsInRange(const std::vector<TimelineTrack>& tracks, int firstTrack, int lastTrack, double t0, double t1) {
    if (firstTrack > lastTrack) std::swap(firstTrack, lastTrack);
    if (t0 > t1) std::swap(t0, t1);
    ClipIdSet result;
    for (int t = std::max(0, firstTrack); t <= lastTrack && t < static_cast<int>(tracks.size()); ++t) {
        for (const auto& clip : tracks[t].clips) {
            const double end = clip.timelineStart + clip.sourceDuration;
            if (end >= t0 && clip.timelineStart <= t1) result.insert(clip.id);
        }
    }
    return result;
}

double clampMoveDelta(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, double requested) {
    double earliest = std::numeric_limits<double>::max();
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (ids.count(clip.id)) earliest = std::min(earliest, clip.timelineStart);
        }
    }
    if (earliest == std::numeric_limits<double>::max()) return 0.0;
    return std::max(requested, -earliest);
}

void sortTrack(TimelineTrack& track) {
    const auto earlier = [](const ProjectClip& a, const ProjectClip& b) { return a.timelineStart < b.timelineStart; };
    if (!std::is_sorted(track.clips.begin(), track.clips.end(), earlier)) {
        std::stable_sort(track.clips.begin(), track.clips.end(), earlier);
    }
}

namespace {

bool idTaken(const std::vector<TimelineTrack>& tracks, const std::string& id) {
    return static_cast<bool>(findClip(tracks, id));
}

// new identities for a copied clip's effects and masks (the effects' mask
// references follow)
void reidentify(ProjectClip& clip, const std::string& suffix) {
    for (auto& effect : clip.effects) effect.instanceId += suffix;
    std::map<std::string, std::string> maskIds;
    for (auto& mask : clip.masks) {
        maskIds[mask.id] = mask.id + suffix;
        mask.id += suffix;
    }
    EffectMasks::renameMasks(clip.effects, maskIds);
}

// moves a clip on the timeline. the clip's own effect keyframes run on
// timeline time, so they move with it and stay on the same footage
void shiftClip(ProjectClip& clip, double delta) {
    if (std::abs(delta) < 1e-12) return;
    clip.timelineStart += delta;
    if (!clip.useClipEffects) return;
    for (auto& effect : clip.effects) {
        for (auto& parameter : effect.parameters) {
            for (auto& key : parameter.curve.getKeyframes()) key.time += delta;
        }
    }
}

std::string freshToken() {
    static std::atomic<unsigned> counter{0};
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::to_string(static_cast<unsigned long long>(now) % 1000000007ULL) + "_" + std::to_string(++counter);
}

} // namespace

std::string uniqueClipId(const std::vector<TimelineTrack>& tracks, const std::string& base) {
    if (!idTaken(tracks, base)) return base;
    for (int n = 2;; ++n) {
        const std::string candidate = base + "_" + std::to_string(n);
        if (!idTaken(tracks, candidate)) return candidate;
    }
}

MoveResult planMove(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids,
                    double deltaTime, int trackSteps, std::vector<MoveTarget>& targets) {
    targets.clear();
    if (ids.empty() || !std::isfinite(deltaTime)) return {false, "Nothing to move."};
    struct Band {
        std::vector<int> rows;
        int first = -1;
        int last = -1;
        int steps = 0;

        bool reaches(int distance) const {
            return first >= 0 && distance >= -first && distance <= static_cast<int>(rows.size()) - first;
        }
        int plan(int distance) {
            if (first < 0) return 0;
            // keep a shorter linked band together without creating skipped, empty lanes
            const int count = static_cast<int>(rows.size());
            steps = std::clamp(distance, -first, count - first);
            return std::max(0, last + steps + 1 - count);
        }
    } video, audio;
    double earliest = std::numeric_limits<double>::max();
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        const auto& track = tracks[t];
        auto& band = track.type == TimelineTrackType::Audio ? audio : video;
        const int lane = static_cast<int>(band.rows.size());
        band.rows.push_back(t);
        for (const auto& clip : track.clips) {
            if (!ids.count(clip.id)) continue;
            if (track.locked) return {false, "A selected clip is on a locked track."};
            if (band.first < 0) band.first = lane;
            band.last = lane;
            earliest = std::min(earliest, clip.timelineStart);
            targets.push_back({clip.id, t, lane, track.type});
        }
    }
    if (targets.size() != ids.size()) return {false, "The selection has changed."};
    if (!video.reaches(trackSteps) && !audio.reaches(trackSteps)) {
        return {false, "There is no track to move the clips to."};
    }
    MoveResult result;
    result.newVideoTracks = video.plan(trackSteps);
    result.newAudioTracks = audio.plan(trackSteps);
    const int audioStart = static_cast<int>(video.rows.size()) + result.newVideoTracks;
    for (auto& target : targets) {
        const bool isAudio = target.type == TimelineTrackType::Audio;
        const auto& band = isAudio ? audio : video;
        const int lane = target.toTrack + band.steps;
        if (lane < static_cast<int>(band.rows.size()) && tracks[band.rows[lane]].locked) {
            return {false, "The destination track is locked."};
        }
        target.toTrack = lane + (isAudio ? audioStart : 0);
    }
    result.ok = true;
    result.appliedDelta = std::max(deltaTime, -earliest);
    return result;
}

static void prepareMoveTracks(std::vector<TimelineTrack>& tracks, const MoveResult& result) {
    TrackLayout::group(tracks);
    for (int i = 0; i < result.newVideoTracks; ++i) TrackLayout::add(tracks, TimelineTrackType::Video);
    for (int i = 0; i < result.newAudioTracks; ++i) TrackLayout::add(tracks, TimelineTrackType::Audio);
}

MoveResult moveClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, double deltaTime, int trackSteps) {
    std::vector<MoveTarget> targets;
    auto result = planMove(tracks, ids, deltaTime, trackSteps, targets);
    if (!result.ok) return result;
    std::vector<int> destinations(tracks.size(), -1);
    for (const auto& target : targets) destinations[target.fromTrack] = target.toTrack;
    std::vector<std::pair<int, ProjectClip>> moving;
    std::vector<std::pair<int, ProjectTransition>> transitions;
    moving.reserve(targets.size());
    for (size_t t = 0; t < tracks.size(); ++t) {
        const int row = destinations[t];
        if (row < 0) continue;
        auto& track = tracks[t];
        const auto take = [row](auto& source, auto& out, auto selected) {
            auto keep = source.begin();
            for (auto it = source.begin(); it != source.end(); ++it) {
                if (selected(*it)) {
                    out.emplace_back(row, std::move(*it));
                } else {
                    if (keep != it) *keep = std::move(*it);
                    ++keep;
                }
            }
            source.erase(keep, source.end());
        };
        take(track.clips, moving, [&](const auto& clip) { return ids.count(clip.id); });
        take(track.transitions, transitions, [&](const auto& tr) {
            return ids.count(tr.leftClipId) || ids.count(tr.rightClipId);
        });
    }
    prepareMoveTracks(tracks, result);
    for (auto& [row, clip] : moving) {
        shiftClip(clip, result.appliedDelta);
        tracks[row].clips.push_back(std::move(clip));
    }
    for (int row : destinations) {
        if (row >= 0) sortTrack(tracks[row]);
    }
    for (auto& [row, tr] : transitions) {
        const ProjectClip* left = nullptr;
        const ProjectClip* right = nullptr;
        for (const auto& c : tracks[row].clips) {
            if (c.id == tr.leftClipId) left = &c;
            if (c.id == tr.rightClipId) right = &c;
        }
        if (!left || !right || std::abs(left->timelineStart + left->sourceDuration - right->timelineStart) > 0.35) continue;
        tr.cutTime = right->timelineStart;
        tracks[row].transitions.push_back(std::move(tr));
    }
    return result;
}

int deleteClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    int removed = 0;
    for (auto& track : tracks) {
        const auto before = track.clips.size();
        track.clips.erase(std::remove_if(track.clips.begin(), track.clips.end(),
            [&](const ProjectClip& c) { return ids.count(c.id) > 0; }), track.clips.end());
        removed += static_cast<int>(before - track.clips.size());
        track.transitions.erase(std::remove_if(track.transitions.begin(), track.transitions.end(),
            [&](const ProjectTransition& t) { return ids.count(t.leftClipId) || ids.count(t.rightClipId); }),
            track.transitions.end());
    }
    normalizeLinks(tracks);
    normalizeGroups(tracks);
    return removed;
}

Clipboard copyClips(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    Clipboard clipboard;
    int videos = 0, audios = 0;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        const int lane = tracks[t].type == TimelineTrackType::Audio ? audios++ : videos++;
        for (const auto& clip : tracks[t].clips) {
            if (!ids.count(clip.id)) continue;
            ClipboardClip entry;
            entry.clip = clip;
            if (entry.clip.mediaId.empty()) entry.clip.mediaId = clip.id;
            entry.trackIndex = t;
            entry.trackId = tracks[t].id;
            entry.lane = lane;
            entry.trackType = tracks[t].type;
            clipboard.clips.push_back(std::move(entry));
        }
    }
    std::stable_sort(clipboard.clips.begin(), clipboard.clips.end(), [](const ClipboardClip& a, const ClipboardClip& b) {
        return a.clip.timelineStart < b.clip.timelineStart;
    });
    // transitions travel with the clips when both of their clips are copied
    for (const auto& track : tracks) {
        for (const auto& transition : track.transitions) {
            if (ids.count(transition.leftClipId) && ids.count(transition.rightClipId)) {
                clipboard.transitions.push_back({transition});
            }
        }
    }
    clipboard.earliestStart = clipboard.clips.empty() ? 0.0 : clipboard.clips.front().clip.timelineStart;
    return clipboard;
}

bool hasTargets(const std::vector<TimelineTrack>& tracks) {
    return std::any_of(tracks.begin(), tracks.end(), [](const auto& track) { return track.targeted; });
}

int firstTarget(const std::vector<TimelineTrack>& tracks, TimelineTrackType type) {
    for (size_t i = 0; i < tracks.size(); ++i) {
        if (tracks[i].type == type && tracks[i].targeted) return int(i);
    }
    return -1;
}

bool routeClipboard(const std::vector<TimelineTrack>& tracks, Clipboard& clipboard, std::string& error) {
    error.clear();
    if (!hasTargets(tracks)) return true;
    std::map<int, int> rows;
    for (const auto type : {TimelineTrackType::Video, TimelineTrackType::Audio}) {
        std::set<int> sourceRows;
        for (const auto& entry : clipboard.clips) {
            if (entry.trackType == type) sourceRows.insert(entry.trackIndex);
        }
        auto source = sourceRows.begin();
        for (size_t row = 0; source != sourceRows.end() && row < tracks.size(); ++row) {
            const auto& track = tracks[row];
            if (!track.targeted || track.type != type) continue;
            if (track.locked) {
                error = "Can't paste: target '" + track.name + "' is locked.";
                return false;
            }
            rows.emplace(*source++, int(row));
        }
        if (source != sourceRows.end()) {
            error = type == TimelineTrackType::Video ? "Target more video tracks to paste all clips."
                                                     : "Target more audio tracks to paste all clips.";
            return false;
        }
    }
    for (auto& entry : clipboard.clips) entry.trackId = tracks[rows.at(entry.trackIndex)].id;
    return true;
}

namespace {
std::map<int, int> pasteDestinations(std::vector<TimelineTrack>& tracks, const Clipboard& clipboard) {
    TrackLayout::group(tracks);
    std::map<int, int> rows;
    for (const auto type : {TimelineTrackType::Video, TimelineTrackType::Audio}) {
        // clipboard entries are sorted by time, not by layer
        std::map<int, const ClipboardClip*> sources;
        for (const auto& entry : clipboard.clips) {
            if (entry.trackType == type) sources.try_emplace(entry.trackIndex, &entry);
        }
        const int first = type == TimelineTrackType::Audio ? TrackLayout::videoCount(tracks) : 0;
        std::vector<std::pair<int, int>> requested;
        for (const auto& [source, entry] : sources) {
            int row = TrackLayout::indexOf(tracks, entry->trackId);
            if (row < 0 || tracks[row].type != type) row = first + entry->lane;
            requested.emplace_back(row, source);
        }
        // stable destination IDs follow a track reorder. resolve any locked
        // or coincident requests in their current stacking order
        std::sort(requested.begin(), requested.end());
        int next = first;
        for (const auto& [desired, source] : requested) {
            int row = std::max(desired, next);
            while (row < static_cast<int>(tracks.size()) && tracks[row].type == type && tracks[row].locked) ++row;
            if (row >= static_cast<int>(tracks.size()) || tracks[row].type != type) row = TrackLayout::add(tracks, type);
            rows.emplace(source, row);
            next = row + 1;
        }
    }
    return rows;
}

ClipIdSet pasteOnRows(std::vector<TimelineTrack>& tracks, const Clipboard& clipboard, double atTime,
                      const std::map<int, int>& trackFor, std::string* primary) {
    ClipIdSet pasted;
    const std::string token = freshToken();
    std::map<std::string, std::string> linkIds;  // old group -> new group
    std::map<std::string, std::string> groupIds; // old clip group -> new clip group
    std::map<std::string, std::string> newIds;   // copied clip id -> pasted id
    std::map<std::string, int> pastedTrack;      // pasted id -> destination track
    for (const ClipboardClip& entry : clipboard.clips) {
        const int destination = trackFor.at(entry.trackIndex);
        ProjectClip clip = entry.clip;
        const std::string suffix = "_p" + token;
        clip.id = uniqueClipId(tracks, entry.clip.id + suffix);
        reidentify(clip, suffix);
        if (!clip.linkId.empty()) {
            auto& group = linkIds[clip.linkId];
            if (group.empty()) group = clip.linkId + "_p" + token;
            clip.linkId = group;
        }
        if (!clip.groupId.empty()) {
            auto& group = groupIds[clip.groupId];
            if (group.empty()) group = clip.groupId + "_p" + token;
            clip.groupId = group;
        }
        shiftClip(clip, std::max(0.0, atTime + (entry.clip.timelineStart - clipboard.earliestStart)) - clip.timelineStart);
        newIds[entry.clip.id] = clip.id;
        pastedTrack[clip.id] = destination;
        pasted.insert(clip.id);
        tracks[destination].clips.push_back(std::move(clip));
    }
    if (primary && newIds.count(*primary)) *primary = newIds.at(*primary);
    for (const ClipboardTransition& entry : clipboard.transitions) {
        const auto left = newIds.find(entry.transition.leftClipId);
        const auto right = newIds.find(entry.transition.rightClipId);
        if (left == newIds.end() || right == newIds.end()) continue;
        const int destination = pastedTrack[left->second];
        if (pastedTrack[right->second] != destination) continue;
        ProjectTransition transition = entry.transition;
        transition.id = entry.transition.id + "_p" + token;
        transition.leftClipId = left->second;
        transition.rightClipId = right->second;
        transition.cutTime = atTime + (entry.transition.cutTime - clipboard.earliestStart);
        tracks[destination].transitions.push_back(std::move(transition));
    }
    for (auto& track : tracks) sortTrack(track);
    normalizeLinks(tracks);
    normalizeGroups(tracks);
    return pasted;
}
} // namespace

ClipIdSet pasteClips(std::vector<TimelineTrack>& tracks, const Clipboard& clipboard, double atTime, std::string* primary) {
    if (clipboard.empty()) return {};
    const auto rows = pasteDestinations(tracks, clipboard);
    return pasteOnRows(tracks, clipboard, atTime, rows, primary);
}

namespace {

// reverse swaps the source limits. a frame hold or a still has no media limit
void edgeLimits(const ProjectClip& clip, TrimEdge edge, double media, double minDuration, bool keepStart,
                double& low, double& high) {
    const ClipTimeMap map = clip.timeMap();
    const double duration = clip.sourceDuration;
    if (edge == TrimEdge::Left) {
        if (!keepStart) low = std::max(low, -clip.timelineStart);
        high = std::min(high, duration - minDuration);
        if (map.hold() || media < 0.0) return;
        if (!map.reversed()) {
            low = std::max(low, map.forwardOffset(0.0));          // in-point >= 0
        } else if (media > 0.0) {
            low = std::max(low, duration - map.forwardOffset(media)); // range end <= media
        }
    } else {
        low = std::max(low, minDuration - duration);
        if (map.hold() || media < 0.0) return;
        if (!map.reversed()) {
            if (media > 0.0) high = std::min(high, map.forwardOffset(media) - duration);
        } else {
            high = std::min(high, -map.forwardOffset(0.0));        // in-point >= 0
        }
    }
}

// callers clamp the delta and update transitions
void applyEdgeTrim(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, TrimEdge edge, double d) {
    if (std::abs(d) < 1e-12) return;
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            if (!ids.count(clip.id)) continue;
            clip.pinGeneratorTiming();
            const ClipTimeMap map = clip.timeMap();
            double newSourceStart = clip.sourceStart;
            if (edge == TrimEdge::Left) {
                clip.timelineStart += d;
                clip.sourceDuration -= d;
                // forward: the new first frame becomes the in-point. reversed:
                // the left edge is the end of the range; the in-point stays
                if (!map.reversed()) newSourceStart = map.sourceAt(d);
            } else {
                clip.sourceDuration += d;
                // reversed: the right edge shows the in-point
                if (map.reversed()) newSourceStart = map.sourceAt(map.duration() + d);
            }
            const double shift = newSourceStart - clip.sourceStart;
            clip.sourceStart = newSourceStart;
            if (std::abs(shift) > 1e-12) retimeClipContent(clip, shift);
        }
    }
}

} // namespace

TrimResult trimClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, TrimEdge edge, double delta,
                     const std::function<double(const ProjectClip&)>& mediaDuration, double minDuration) {
    TrimResult result;
    const ClipIdSet existing = existingOnly(tracks, ids);
    if (existing.empty()) {
        result.error = "Nothing to trim.";
        return result;
    }
    if (anyOnLockedTrack(tracks, existing)) {
        result.error = "A clip to trim is on a locked track.";
        return result;
    }
    // one delta for all clips (linked partners stay in sync), limited by
    // the tightest clip
    double low = -std::numeric_limits<double>::max();
    double high = std::numeric_limits<double>::max();
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!existing.count(clip.id)) continue;
            edgeLimits(clip, edge, mediaDuration ? mediaDuration(clip) : 0.0, minDuration, false, low, high);
        }
    }
    if (low > high) {
        result.error = "The clips can't be trimmed together.";
        return result;
    }
    const double d = std::clamp(delta, low, high);
    applyEdgeTrim(tracks, existing, edge, d);
    for (auto& track : tracks) {
        // transitions at a trimmed edge follow it
        for (auto& transition : track.transitions) {
            if (edge == TrimEdge::Left && existing.count(transition.rightClipId)) transition.cutTime += d;
            if (edge == TrimEdge::Right && existing.count(transition.leftClipId)) transition.cutTime += d;
        }
        sortTrack(track);
    }
    result.ok = true;
    result.appliedDelta = d;
    return result;
}

ClipIdSet duplicateAtDrop(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids,
                          double deltaTime, int trackSteps, std::string& primary) {
    std::vector<MoveTarget> targets;
    const auto plan = planMove(tracks, ids, deltaTime, trackSteps, targets);
    if (!plan.ok || (trackSteps == 0 && std::abs(plan.appliedDelta) < 1e-9)) return {};
    auto clipboard = copyClips(tracks, ids);
    prepareMoveTracks(tracks, plan);
    std::map<int, int> destinations;
    for (const auto& target : targets) destinations[target.fromTrack] = tracks[target.toTrack].id;
    for (auto& entry : clipboard.clips) entry.trackId = destinations.at(entry.trackIndex);
    return pasteClips(tracks, clipboard, clipboard.earliestStart + plan.appliedDelta, &primary);
}

ClipIdSet duplicateClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    const Clipboard clipboard = copyClips(tracks, ids);
    if (clipboard.empty()) return {};
    double end = 0.0;
    for (const auto& entry : clipboard.clips) end = std::max(end, entry.clip.timelineStart + entry.clip.sourceDuration);
    return pasteClips(tracks, clipboard, end);
}

ClipIdSet pasteInsertClips(std::vector<TimelineTrack>& tracks, const Clipboard& clipboard, double atTime) {
    if (clipboard.empty()) return {};
    double length = 0.0;
    for (const auto& entry : clipboard.clips) {
        length = std::max(length, entry.clip.timelineStart + entry.clip.sourceDuration - clipboard.earliestStart);
    }
    std::set<int> room;
    const auto rows = pasteDestinations(tracks, clipboard);
    for (const auto& entry : rows) room.insert(entry.second);
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        const TimelineTrack& track = tracks[static_cast<size_t>(t)];
        if (track.syncLocked && !track.locked) room.insert(t);
    }
    if (length > 1e-9) insertTime(tracks, atTime, length, room);
    return pasteOnRows(tracks, clipboard, atTime, rows, nullptr);
}

namespace {
constexpr double kEditEps = 1e-6;

struct SpeedChange {
    ClipSpeed speed;
    double duration;
    double shift = 0.0;
};
using SpeedPlan = std::map<std::string, SpeedChange>;

// include unchanged link partners when measuring the old and new group edges.
// the event positions must all refer to the unedited timeline
void planSpeedRipple(const std::vector<TimelineTrack>& tracks, SpeedPlan& plan) {
    struct Boundary {
        std::set<size_t> rows;
        double before = 0.0;
        double after = 0.0;
    };
    std::map<std::string, Boundary> boundaries;
    const auto group = [](const ProjectClip& clip) {
        return clip.linkId.empty() ? "clip:" + clip.id : "link:" + clip.linkId;
    };
    for (size_t row = 0; row < tracks.size(); ++row) {
        for (const auto& clip : tracks[row].clips) {
            const auto change = plan.find(clip.id);
            if (change == plan.end() && clip.linkId.empty()) continue;
            auto& boundary = boundaries[group(clip)];
            boundary.rows.insert(row);
            boundary.before = std::max(boundary.before, clip.timelineStart + clip.sourceDuration);
            const double duration = change == plan.end() ? clip.sourceDuration : change->second.duration;
            boundary.after = std::max(boundary.after, clip.timelineStart + duration);
        }
    }
    // each row gets one cumulative displacement at a cut, even when two
    // overlapping clips end there. query it using the original clip starts
    std::vector<std::map<double, double>> shifts(tracks.size());
    for (const auto& [id, boundary] : boundaries) {
        const double delta = boundary.after - boundary.before;
        if (std::abs(delta) < kEditEps) continue;
        for (size_t row : boundary.rows) {
            auto [edge, inserted] = shifts[row].try_emplace(boundary.before, delta);
            if (!inserted) edge->second = std::max(edge->second, delta);
        }
    }
    std::map<std::string, double> linkedShifts;
    for (size_t row = 0; row < tracks.size(); ++row) {
        auto& edges = shifts[row];
        if (edges.empty()) continue;
        double total = 0.0;
        for (auto& [time, delta] : edges) {
            total += delta;
            delta = total;
        }
        for (const auto& clip : tracks[row].clips) {
            const auto next = edges.upper_bound(clip.timelineStart + kEditEps);
            if (next == edges.begin()) continue;
            const double shift = std::prev(next)->second;
            if (clip.linkId.empty()) {
                if (std::abs(shift) >= kEditEps) {
                    plan.try_emplace(clip.id, clip.speed, clip.sourceDuration).first->second.shift += shift;
                }
            } else {
                // shared followers need room for the longest edited row, not
                // the sum of the parallel edits. unedited rows don't vote
                auto [it, inserted] = linkedShifts.try_emplace(clip.linkId, shift);
                if (!inserted) it->second = std::max(it->second, shift);
            }
        }
    }
    if (linkedShifts.empty()) return;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            const auto it = linkedShifts.find(clip.linkId);
            if (it == linkedShifts.end() || std::abs(it->second) < kEditEps) continue;
            plan.try_emplace(clip.id, clip.speed, clip.sourceDuration).first->second.shift += it->second;
        }
    }
}

// existing overlaps are legal. cuts that were separate must not cross one another
bool speedEditFits(const TimelineTrack& track, const SpeedPlan& plan) {
    struct Edge { double oldTime, newTime; };
    std::vector<Edge> starts, ends;
    starts.reserve(track.clips.size());
    ends.reserve(track.clips.size());
    for (const auto& clip : track.clips) {
        const auto it = plan.find(clip.id);
        const double start = clip.timelineStart + (it == plan.end() ? 0.0 : it->second.shift);
        if (start < -kEditEps) return false;
        const double duration = it == plan.end() ? clip.sourceDuration : it->second.duration;
        starts.push_back({clip.timelineStart, start});
        ends.push_back({clip.timelineStart + clip.sourceDuration, start + duration});
    }
    const auto earlier = [](const Edge& a, const Edge& b) { return a.oldTime < b.oldTime; };
    std::sort(starts.begin(), starts.end(), earlier);
    std::sort(ends.begin(), ends.end(), earlier);
    auto end = ends.begin();
    double latest = 0.0;
    for (const auto& start : starts) {
        while (end != ends.end() && end->oldTime <= start.oldTime + kEditEps) {
            latest = std::max(latest, end->newTime);
            ++end;
        }
        if (latest > start.newTime + kEditEps) return false;
    }
    return true;
}

void applySpeedChange(ProjectClip& clip, const SpeedChange& change) {
    if (clip.speed != change.speed || clip.sourceDuration != change.duration) {
        const ClipTimeMap oldMap = clip.timeMap();
        if (change.speed.hold) clip.pinGeneratorTiming();
        clip.speed = change.speed;
        clip.sourceDuration = change.duration;
        const ClipTimeMap newMap = clip.timeMap();
        if (clip.useClipEffects) {
            for (auto& effect : clip.effects) {
                for (auto& parameter : effect.parameters) {
                    auto& keys = parameter.curve.getKeyframes();
                    for (auto& key : keys) {
                        const double local = key.time - clip.timelineStart;
                        if (local >= -kEditEps && local <= oldMap.duration() + kEditEps) {
                            key.time = clip.timelineStart + newMap.localAt(oldMap.sourceAt(local));
                        }
                    }
                    std::sort(keys.begin(), keys.end());
                }
            }
        }
        clip.fadeIn = std::min(clip.fadeIn, clip.sourceDuration + clip.fadeInOutside);
        clip.fadeOut = std::min(clip.fadeOut, clip.sourceDuration + clip.fadeOutOutside);
    }
    shiftClip(clip, std::max(change.shift, -clip.timelineStart));
}

SpeedResult editSpeeds(std::vector<TimelineTrack>& tracks, const std::map<std::string, ClipSpeed>& speeds,
                       bool ripple, double minDuration, double startShift) {
    SpeedPlan plan;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            const auto it = speeds.find(clip.id);
            if (it == speeds.end()) continue;
            if (track.locked) return {false, "A clip to retime is on a locked track."};
            const ClipSpeed speed = ClipTime::sanitized(it->second);
            // a hold plays no footage and keeps its timeline length
            const double duration = (speed.hold || clip.speed.hold) ? clip.sourceDuration
                : ClipTime::durationForSpan(clip.sourceStart, clip.sourceSpan(), speed);
            if (!std::isfinite(duration) || duration < minDuration - 1e-9) {
                return {false, "That speed would make a clip shorter than one frame."};
            }
            plan.emplace(clip.id, SpeedChange{speed, std::max(duration, minDuration), startShift});
        }
    }
    if (plan.empty()) return {false, "No clip to retime."};
    if (ripple) planSpeedRipple(tracks, plan);
    for (const auto& track : tracks) {
        const auto affected = [&](const ProjectClip& clip) { return plan.contains(clip.id); };
        if (std::none_of(track.clips.begin(), track.clips.end(), affected)) continue;
        if (track.locked) return {false, "Ripple would move a clip on a locked track. Unlock it or turn off Ripple."};
        if (!speedEditFits(track, plan)) {
            return {false, ripple ? "There is not enough room for the linked clips to ripple. Make space first."
                                  : "The speed change would overlap another clip. Turn on Ripple or make room first."};
        }
    }
    for (auto& track : tracks) {
        bool changed = false;
        std::map<std::string, double> newEnds;
        for (auto& clip : track.clips) {
            const auto it = plan.find(clip.id);
            if (it == plan.end()) continue;
            changed = true;
            applySpeedChange(clip, it->second);
            if (!track.transitions.empty()) newEnds.emplace(clip.id, clip.timelineStart + clip.sourceDuration);
        }
        for (auto& transition : track.transitions) {
            const auto end = newEnds.find(transition.leftClipId);
            if (end != newEnds.end()) transition.cutTime = end->second;
        }
        if (changed) sortTrack(track);
    }
    return {true, {}};
}
} // namespace

SpeedResult setClipSpeeds(std::vector<TimelineTrack>& tracks, const std::map<std::string, ClipSpeed>& speeds,
                          bool ripple, double minDuration) {
    return editSpeeds(tracks, speeds, ripple, minDuration, 0.0);
}

bool canLink(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    bool video = false;
    bool audio = false;
    int count = 0;
    std::set<std::string> groups;
    bool anyUnlinked = false;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!ids.count(clip.id)) continue;
            ++count;
            (track.type == TimelineTrackType::Audio ? audio : video) = true;
            if (clip.linkId.empty()) anyUnlinked = true;
            else groups.insert(clip.linkId);
        }
    }
    const bool alreadyOneGroup = !anyUnlinked && groups.size() == 1;
    return count >= 2 && video && audio && !alreadyOneGroup && !anyOnLockedTrack(tracks, expandLinked(tracks, ids));
}

bool canUnlink(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    if (anyOnLockedTrack(tracks, expandLinked(tracks, ids))) return false;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (ids.count(clip.id) && !clip.linkId.empty()) return true;
        }
    }
    return false;
}

std::string linkClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    if (!canLink(tracks, ids)) return {};
    const std::string group = "link_" + freshToken();
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            if (ids.count(clip.id)) clip.linkId = group;
        }
    }
    normalizeLinks(tracks);
    return group;
}

void unlinkClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    const ClipIdSet all = expandLinked(tracks, ids);
    if (anyOnLockedTrack(tracks, all)) return;
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            if (all.count(clip.id)) clip.linkId.clear();
        }
    }
}

void normalizeLinks(std::vector<TimelineTrack>& tracks) {
    std::map<std::string, int> members;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!clip.linkId.empty()) ++members[clip.linkId];
        }
    }
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            if (!clip.linkId.empty() && members[clip.linkId] < 2) clip.linkId.clear();
        }
    }
}

// ripple and range edits

namespace {

// clip edges closer than this to a range end are not split (see
// splitClipsAt), so they count as on the range end
constexpr double kRangeEps = 0.0011;

double clipEnd(const ProjectClip& clip) {
    return clip.timelineStart + clip.sourceDuration;
}

bool overlapsRange(const ProjectClip& clip, double t0, double t1) {
    return clip.timelineStart < t1 - kEditEps && clipEnd(clip) > t0 + kEditEps;
}

std::string trackLabel(const std::vector<TimelineTrack>& tracks, int index) {
    const TimelineTrack& track = tracks[static_cast<size_t>(index)];
    if (!track.name.empty()) return track.name;
    int number = 0;
    for (int t = 0; t <= index; ++t) number += tracks[static_cast<size_t>(t)].type == track.type ? 1 : 0;
    return (track.type == TimelineTrackType::Audio ? "A" : "V") + std::to_string(number);
}

// closes [from - length, from) on the track: everything starting at or after
// `from` moves earlier by `length`
void closeOnTrack(TimelineTrack& track, double from, double length) {
    for (auto& clip : track.clips) {
        if (clip.timelineStart >= from - kEditEps) shiftClip(clip, -length);
    }
    for (auto& transition : track.transitions) {
        if (transition.cutTime >= from - kEditEps) transition.cutTime -= length;
    }
    sortTrack(track);
}

// keep transitions only at cuts that still join two clips
void repairTransitions(TimelineTrack& track) {
    constexpr double kTolerance = 0.35;
    track.transitions.erase(std::remove_if(track.transitions.begin(), track.transitions.end(), [&](ProjectTransition& tr) {
        const ProjectClip* left = nullptr;
        const ProjectClip* right = nullptr;
        double bestLeft = kTolerance;
        double bestRight = kTolerance;
        for (const auto& clip : track.clips) {
            const double endDistance = std::abs(clipEnd(clip) - tr.cutTime);
            const double startDistance = std::abs(clip.timelineStart - tr.cutTime);
            if (endDistance <= bestLeft) {
                bestLeft = endDistance;
                left = &clip;
            }
            if (startDistance <= bestRight) {
                bestRight = startDistance;
                right = &clip;
            }
        }
        if (!left || !right || left == right) return true;
        tr.leftClipId = left->id;
        tr.rightClipId = right->id;
        return false;
    }), track.transitions.end());
}

// removes [t0, t1) from the tracks in `trackSet`: clips crossing the range
// ends are split there, the parts inside are deleted
int removeRange(std::vector<TimelineTrack>& tracks, double t0, double t1, const std::set<int>& trackSet) {
    const auto inSet = [&trackSet](int t) { return trackSet.count(t) > 0; };
    splitClipsAt(tracks, t1, inSet);
    splitClipsAt(tracks, t0, inSet);
    ClipIdSet inside;
    for (int t : trackSet) {
        for (const auto& clip : tracks[static_cast<size_t>(t)].clips) {
            if (clip.timelineStart >= t0 - kRangeEps && clipEnd(clip) <= t1 + kRangeEps) inside.insert(clip.id);
        }
    }
    return inside.empty() ? 0 : deleteClips(tracks, inside);
}

} // namespace

std::vector<std::pair<double, double>> mergedSpans(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    std::vector<std::pair<double, double>> spans;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (ids.count(clip.id)) spans.emplace_back(clip.timelineStart, clipEnd(clip));
        }
    }
    std::sort(spans.begin(), spans.end());
    std::vector<std::pair<double, double>> merged;
    for (const auto& span : spans) {
        if (!merged.empty() && span.first <= merged.back().second + kEditEps) {
            merged.back().second = std::max(merged.back().second, span.second);
        } else {
            merged.push_back(span);
        }
    }
    return merged;
}

RippleResult rippleDeleteClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    RippleResult result;
    const ClipIdSet existing = existingOnly(tracks, ids);
    if (existing.empty()) {
        result.error = "Select the clips to ripple delete.";
        return result;
    }
    if (anyOnLockedTrack(tracks, existing)) {
        result.error = "A selected clip is on a locked track. Unlock the track to edit it.";
        return result;
    }
    const auto spans = mergedSpans(tracks, existing);
    std::set<int> rippleTracks;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        const TimelineTrack& track = tracks[static_cast<size_t>(t)];
        if (track.locked) continue;
        const bool ownClip = std::any_of(track.clips.begin(), track.clips.end(),
            [&existing](const ProjectClip& clip) { return existing.count(clip.id) > 0; });
        if (ownClip || track.syncLocked) rippleTracks.insert(t);
    }
    for (int t : rippleTracks) {
        for (const auto& clip : tracks[static_cast<size_t>(t)].clips) {
            if (existing.count(clip.id)) continue;
            for (const auto& span : spans) {
                if (!overlapsRange(clip, span.first, span.second)) continue;
                result.error = "Can't ripple delete: track \"" + trackLabel(tracks, t) +
                    "\" has a clip in that time, and closing the gap would overlap it. Turn off Sync Lock on that "
                    "track (or lock it) to leave it where it is, or use Delete to leave a gap.";
                return result;
            }
        }
    }
    result.clipsRemoved = deleteClips(tracks, existing);
    for (auto span = spans.rbegin(); span != spans.rend(); ++span) {
        const double length = span->second - span->first;
        for (int t : rippleTracks) closeOnTrack(tracks[static_cast<size_t>(t)], span->second, length);
        result.closed += length;
    }
    for (int t : rippleTracks) repairTransitions(tracks[static_cast<size_t>(t)]);
    result.ok = true;
    return result;
}

bool gapAt(const std::vector<TimelineTrack>& tracks, int trackIndex, double time, double& gapStart, double& gapEnd) {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || time < 0.0) return false;
    double previousEnd = 0.0;
    double nextStart = std::numeric_limits<double>::infinity();
    for (const auto& clip : tracks[static_cast<size_t>(trackIndex)].clips) {
        if (time >= clip.timelineStart && time < clipEnd(clip)) return false;
        if (clipEnd(clip) <= time) previousEnd = std::max(previousEnd, clipEnd(clip));
        if (clip.timelineStart > time) nextStart = std::min(nextStart, clip.timelineStart);
    }
    if (!std::isfinite(nextStart) || nextStart - previousEnd < kEditEps) return false;
    gapStart = previousEnd;
    gapEnd = nextStart;
    return true;
}

double adjacentGap(const TimelineTrack& track, double time, int direction) {
    std::vector<std::pair<double, double>> spans;
    spans.reserve(track.clips.size());
    for (const auto& clip : track.clips) spans.emplace_back(clip.timelineStart, clipEnd(clip));
    if (!std::is_sorted(spans.begin(), spans.end())) std::sort(spans.begin(), spans.end());
    double edge = 0.0;
    double found = std::numeric_limits<double>::quiet_NaN();
    for (const auto& [start, end] : spans) {
        if (start >= edge + kEditEps) {
            if (direction > 0 && edge > time + kEditEps) return edge;
            if (direction < 0 && edge < time - kEditEps) found = edge;
        }
        edge = std::max(edge, end);
    }
    return found;
}

RippleResult rippleDeleteGap(std::vector<TimelineTrack>& tracks, int trackIndex, double gapStart, double gapEnd) {
    RippleResult result;
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || gapEnd - gapStart < kEditEps) {
        result.error = "There is no gap there.";
        return result;
    }
    if (tracks[static_cast<size_t>(trackIndex)].locked) {
        result.error = "The track is locked. Unlock it to close the gap.";
        return result;
    }
    std::set<int> rippleTracks{trackIndex};
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        if (!tracks[static_cast<size_t>(t)].locked && tracks[static_cast<size_t>(t)].syncLocked) rippleTracks.insert(t);
    }
    for (int t : rippleTracks) {
        for (const auto& clip : tracks[static_cast<size_t>(t)].clips) {
            if (!overlapsRange(clip, gapStart, gapEnd)) continue;
            result.error = t == trackIndex
                ? std::string("That time is not empty on this track.")
                : "Can't close the gap: track \"" + trackLabel(tracks, t) + "\" has a clip in that time. Turn off "
                  "Sync Lock on that track (or lock it) to leave it where it is.";
            return result;
        }
    }
    const double length = gapEnd - gapStart;
    for (int t : rippleTracks) {
        closeOnTrack(tracks[static_cast<size_t>(t)], gapEnd, length);
        repairTransitions(tracks[static_cast<size_t>(t)]);
    }
    result.ok = true;
    result.closed = length;
    return result;
}

RippleResult liftRange(std::vector<TimelineTrack>& tracks, double t0, double t1) {
    RippleResult result;
    if (t1 - t0 < kEditEps || t0 < 0.0) {
        result.error = "Set an In point and an Out point first.";
        return result;
    }
    std::set<int> trackSet;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        if (!tracks[static_cast<size_t>(t)].locked) trackSet.insert(t);
    }
    if (trackSet.empty()) {
        result.error = "Every track is locked.";
        return result;
    }
    result.clipsRemoved = removeRange(tracks, t0, t1, trackSet);
    for (int t : trackSet) repairTransitions(tracks[static_cast<size_t>(t)]);
    result.ok = true;
    return result;
}

RippleResult extractRange(std::vector<TimelineTrack>& tracks, double t0, double t1, const std::set<int>& alsoTracks) {
    RippleResult result;
    if (t1 - t0 < kEditEps || t0 < 0.0) {
        result.error = "Set an In point and an Out point first.";
        return result;
    }
    std::set<int> trackSet;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        const TimelineTrack& track = tracks[static_cast<size_t>(t)];
        if (!track.locked && (track.syncLocked || alsoTracks.count(t))) trackSet.insert(t);
    }
    if (trackSet.empty()) {
        result.error = "Every track is locked or has Sync Lock off, so nothing can be extracted.";
        return result;
    }
    result.clipsRemoved = removeRange(tracks, t0, t1, trackSet);
    for (int t : trackSet) {
        closeOnTrack(tracks[static_cast<size_t>(t)], t1, t1 - t0);
        repairTransitions(tracks[static_cast<size_t>(t)]);
    }
    result.ok = true;
    result.closed = t1 - t0;
    return result;
}

RippleResult rippleTrimToTime(std::vector<TimelineTrack>& tracks, const ClipIdSet& clips, double time, bool trimStart) {
    RippleResult result;
    double edge = trimStart ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::infinity();
    std::set<int> ownTracks;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        const TimelineTrack& track = tracks[static_cast<size_t>(t)];
        for (const auto& clip : track.clips) {
            if (!clips.count(clip.id)) continue;
            if (!(time > clip.timelineStart + kRangeEps && time < clipEnd(clip) - kRangeEps)) continue;
            if (track.locked) {
                result.error = "The clip is on a locked track. Unlock the track to trim it.";
                return result;
            }
            edge = trimStart ? std::max(edge, clip.timelineStart) : std::min(edge, clipEnd(clip));
            ownTracks.insert(t);
        }
    }
    if (ownTracks.empty()) {
        result.error = "Put the playhead over the clip you want to trim.";
        return result;
    }
    return trimStart ? extractRange(tracks, edge, time, ownTracks) : extractRange(tracks, time, edge, ownTracks);
}

int addEdit(std::vector<TimelineTrack>& tracks, double time,
            const std::function<bool(int trackIndex)>& include, SplitIds* rightIds) {
    std::vector<bool> accepted(tracks.size(), false);
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        accepted[static_cast<size_t>(t)] = !tracks[static_cast<size_t>(t)].locked && (!include || include(t));
    }
    const auto created = splitClipsAt(tracks, time, [&accepted](int t) {
        return accepted[static_cast<size_t>(t)];
    }, rightIds);
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        if (accepted[static_cast<size_t>(t)]) repairTransitions(tracks[static_cast<size_t>(t)]);
    }
    return static_cast<int>(created.size());
}

std::vector<double> editPoints(const std::vector<TimelineTrack>& tracks, const std::function<bool(int trackIndex)>& include) {
    std::vector<double> points;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        if (include && !include(t)) continue;
        for (const auto& clip : tracks[static_cast<size_t>(t)].clips) {
            points.push_back(clip.timelineStart);
            points.push_back(clipEnd(clip));
        }
    }
    std::sort(points.begin(), points.end());
    points.erase(std::unique(points.begin(), points.end(), [](double a, double b) { return std::abs(a - b) < 1e-6; }),
                 points.end());
    return points;
}

double previousEditPoint(const std::vector<double>& points, double time) {
    double best = std::numeric_limits<double>::quiet_NaN();
    for (double point : points) {
        if (point < time - 1e-3) best = point;
    }
    return best;
}

double nextEditPoint(const std::vector<double>& points, double time) {
    for (double point : points) {
        if (point > time + 1e-3) return point;
    }
    return std::numeric_limits<double>::quiet_NaN();
}

int setClipsEnabled(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, bool enabled) {
    int changed = 0;
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            if (!ids.count(clip.id) || clip.enabled == enabled) continue;
            clip.enabled = enabled;
            ++changed;
        }
    }
    return changed;
}

namespace {
// the effects a clip shows: its own, or (older projects) its track's list
std::vector<AppliedEffect> effectiveEffects(const std::vector<TimelineTrack>& tracks, const ProjectClip& clip) {
    if (clip.useClipEffects) return clip.effects;
    const ClipLocation at = findClip(tracks, clip.id);
    return at ? tracks[static_cast<size_t>(at.track)].effects : clip.effects;
}

void ownEffects(ProjectClip& clip, const TimelineTrack& track) {
    if (clip.useClipEffects) return;
    clip.effects = track.effects;
    clip.useClipEffects = true;
}
} // namespace

void appendEffectStack(std::vector<AppliedEffect>& destination, std::vector<ClipMask>& masks,
                       const std::vector<AppliedEffect>& source, const std::vector<ClipMask>& shapes,
                       double keyShift, bool allMasks) {
    const auto token = freshToken();
    std::set<std::string> used;
    for (const auto& effect : source) {
        for (const auto& ref : effect.maskRefs) used.insert(ref.maskId);
    }
    std::map<std::string, std::string> maskIds;
    for (const auto& shape : shapes) {
        if (!allMasks && !used.contains(shape.id)) continue;
        auto copy = shape;
        copy.id = "mask_" + token + "_" + std::to_string(masks.size());
        maskIds[shape.id] = copy.id;
        masks.push_back(std::move(copy));
    }
    for (const auto& effect : source) {
        auto copy = effect;
        copy.instanceId = "fx_" + token + "_" + std::to_string(destination.size());
        for (auto& parameter : copy.parameters) {
            for (auto& key : parameter.curve.getKeyframes()) key.time += keyShift;
        }
        std::erase_if(copy.maskRefs, [&](const EffectMaskRef& ref) {
            return ref.maskId != EffectMasks::kTrackedSubjects && !maskIds.contains(ref.maskId);
        });
        for (auto& ref : copy.maskRefs) {
            if (const auto mapped = maskIds.find(ref.maskId); mapped != maskIds.end()) ref.maskId = mapped->second;
        }
        destination.push_back(std::move(copy));
    }
}

RippleResult pasteAttributes(std::vector<TimelineTrack>& tracks, const ProjectClip& source,
                             const ClipIdSet& targets, const ClipAttributes& what, double minDuration) {
    RippleResult result;
    ClipIdSet existing = existingOnly(tracks, targets);
    existing.erase(source.id);
    if (existing.empty()) {
        result.error = "Select the clips to paste the attributes to.";
        return result;
    }
    if (!what.any()) {
        result.error = "Choose at least one attribute to paste.";
        return result;
    }
    if (anyOnLockedTrack(tracks, existing)) {
        result.error = "A selected clip is on a locked track. Unlock the track to edit it.";
        return result;
    }
    const auto sourceEffects = what.effects ? effectiveEffects(tracks, source) : std::vector<AppliedEffect>{};
    std::vector<TimelineTrack> work = tracks;
    // retime first so pasted keys use the final clip start
    if (what.speed) {
        std::map<std::string, ClipSpeed> speeds;
        for (auto& track : work) {
            for (auto& clip : track.clips) {
                if (!existing.count(clip.id)) continue;
                ClipSpeed speed = source.speed;
                for (auto& point : speed.points) point.sourceTime += clip.sourceStart - source.sourceStart;
                speeds[clip.id] = speed;
                clip.preservePitch = source.preservePitch;
            }
        }
        const SpeedResult retimed = setClipSpeeds(work, speeds, true, minDuration);
        if (!retimed.ok) {
            result.error = retimed.error;
            return result;
        }
    }
    for (auto& track : work) {
        for (auto& clip : track.clips) {
            if (!existing.count(clip.id)) continue;
            if (what.effects) ownEffects(clip, track);
            if (what.effects || what.masks) {
                appendEffectStack(clip.effects, clip.masks, sourceEffects, source.masks,
                                  clip.timelineStart - source.timelineStart, what.masks);
            }
            if (what.motion || what.opacity) {
                // content-time keys: the same place relative to the in-point
                for (int p = 0; p < ClipTransform::PropertyCount; ++p) {
                    const bool isOpacity = p == ClipTransform::Opacity;
                    if (isOpacity ? !what.opacity : !what.motion) continue;
                    clip.transform.values[p] = source.transform.values[p];
                    clip.transform.curves[p] = source.transform.curves[p];
                }
                if (what.motion) clip.transform.uniformScale = source.transform.uniformScale;
                if (what.opacity) clip.transform.blend = source.transform.blend;
            }
            if (what.volume) {
                // volume keys are pinned to source times: keep them at the
                // same offset from the in-point
                const double sourceShift = clip.sourceStart - source.sourceStart;
                clip.volume = source.volume;
                clip.gainKeys = source.gainKeys;
                for (auto& key : clip.gainKeys) key.sourceTime += sourceShift;
                clip.fadeIn = std::min(source.fadeIn, clip.sourceDuration);
                clip.fadeOut = std::min(source.fadeOut, clip.sourceDuration);
                clip.fadeInShape = source.fadeInShape;
                clip.fadeOutShape = source.fadeOutShape;
                clip.fadeInOutside = 0.0;
                clip.fadeOutOutside = 0.0;
            }
        }
    }
    tracks = std::move(work);
    result.ok = true;
    return result;
}

RippleResult removeAttributes(std::vector<TimelineTrack>& tracks, const ClipIdSet& targets,
                              const ClipAttributes& what, double minDuration) {
    RippleResult result;
    const ClipIdSet existing = existingOnly(tracks, targets);
    if (existing.empty()) {
        result.error = "Select the clips to remove attributes from.";
        return result;
    }
    if (!what.any()) {
        result.error = "Choose at least one attribute to remove.";
        return result;
    }
    if (anyOnLockedTrack(tracks, existing)) {
        result.error = "A selected clip is on a locked track. Unlock the track to edit it.";
        return result;
    }
    std::vector<TimelineTrack> work = tracks;
    std::map<std::string, ClipSpeed> speeds;
    for (auto& track : work) {
        for (auto& clip : track.clips) {
            if (!existing.count(clip.id)) continue;
            if (what.effects) {
                clip.effects.clear();
                clip.useClipEffects = true;
            }
            if (what.masks) {
                clip.masks.clear();
                for (auto& effect : clip.effects) {
                    effect.maskRefs.erase(std::remove_if(effect.maskRefs.begin(), effect.maskRefs.end(),
                        [](const EffectMaskRef& ref) { return ref.maskId != EffectMasks::kTrackedSubjects; }),
                        effect.maskRefs.end());
                }
            }
            if (what.motion || what.opacity) {
                const ClipTransform reset;
                for (int p = 0; p < ClipTransform::PropertyCount; ++p) {
                    const bool isOpacity = p == ClipTransform::Opacity;
                    if (isOpacity ? !what.opacity : !what.motion) continue;
                    clip.transform.values[p] = reset.values[p];
                    clip.transform.curves[p].clear();
                }
                if (what.motion) clip.transform.uniformScale = true;
                if (what.opacity) clip.transform.blend = BlendMode::Normal;
            }
            if (what.volume) {
                clip.volume = 1.0;
                clip.gainKeys.clear();
                clip.fadeIn = clip.fadeOut = 0.0;
                clip.fadeInOutside = clip.fadeOutOutside = 0.0;
                clip.fadeInShape = clip.fadeOutShape = FadeShape::Linear;
            }
            if (what.speed && !clip.speed.isIdentity()) speeds[clip.id] = ClipSpeed{};
        }
    }
    if (!speeds.empty()) {
        const SpeedResult retimed = setClipSpeeds(work, speeds, true, minDuration);
        if (!retimed.ok) {
            result.error = retimed.error;
            return result;
        }
    }
    tracks = std::move(work);
    result.ok = true;
    return result;
}

// trim tools, frame holds and groups

namespace {

TrimEdge opposite(TrimEdge edge) {
    return edge == TrimEdge::Left ? TrimEdge::Right : TrimEdge::Left;
}

bool validTrimSet(const std::vector<TimelineTrack>& tracks, const ClipIdSet& existing, TrimResult& result) {
    if (existing.empty()) {
        result.error = "Nothing to trim.";
        return false;
    }
    if (anyOnLockedTrack(tracks, existing)) {
        result.error = "A clip to trim is on a locked track.";
        return false;
    }
    return true;
}

double mediaOf(const std::function<double(const ProjectClip&)>& mediaDuration, const ProjectClip& clip) {
    return mediaDuration ? mediaDuration(clip) : 0.0;
}

} // namespace

TrimResult rippleTrim(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, TrimEdge edge, double delta,
                      const std::function<double(const ProjectClip&)>& mediaDuration, double minDuration) {
    TrimResult result;
    const ClipIdSet existing = existingOnly(tracks, ids);
    if (!validTrimSet(tracks, existing, result)) return result;
    double low = -std::numeric_limits<double>::max();
    double high = std::numeric_limits<double>::max();
    // the edit point other tracks ripple from: the clips' left edge (their
    // footage moves earlier or later from there) or their right edge
    double editPoint = edge == TrimEdge::Left ? std::numeric_limits<double>::max() : -std::numeric_limits<double>::max();
    std::set<int> rippleTracks;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        const TimelineTrack& track = tracks[static_cast<size_t>(t)];
        bool own = false;
        for (const auto& clip : track.clips) {
            if (!existing.count(clip.id)) continue;
            own = true;
            edgeLimits(clip, edge, mediaOf(mediaDuration, clip), minDuration, edge == TrimEdge::Left, low, high);
            editPoint = edge == TrimEdge::Left ? std::min(editPoint, clip.timelineStart) : std::max(editPoint, clipEnd(clip));
        }
        if (own || (!track.locked && track.syncLocked)) rippleTracks.insert(t);
    }
    // room to pull later material earlier on each rippling track: the gap
    // before its first clip after the edit
    double room = std::numeric_limits<double>::max();
    for (int t : rippleTracks) {
        double lastStill = 0.0; // nothing moves before the timeline start
        double firstMoving = std::numeric_limits<double>::max();
        for (const auto& clip : tracks[static_cast<size_t>(t)].clips) {
            if (existing.count(clip.id)) continue;
            if (clip.timelineStart >= editPoint - kEditEps) firstMoving = std::min(firstMoving, clip.timelineStart);
            else lastStill = std::max(lastStill, clipEnd(clip));
        }
        if (firstMoving < std::numeric_limits<double>::max()) room = std::min(room, std::max(0.0, firstMoving - lastStill));
    }
    // later material moves by s = d (right edge) or -d (left edge)
    if (edge == TrimEdge::Right) low = std::max(low, -room);
    else high = std::min(high, room);
    if (low > high) {
        result.error = "There is no room to ripple: a clip on a sync-locked track is in the way.";
        return result;
    }
    const double d = std::clamp(delta, low, high);
    const double s = edge == TrimEdge::Right ? d : -d;
    ClipIdSet moving;
    for (int t : rippleTracks) {
        for (const auto& clip : tracks[static_cast<size_t>(t)].clips) {
            if (!existing.count(clip.id) && clip.timelineStart >= editPoint - kEditEps) moving.insert(clip.id);
        }
    }
    applyEdgeTrim(tracks, existing, edge, d);
    for (int t : rippleTracks) {
        TimelineTrack& track = tracks[static_cast<size_t>(t)];
        for (auto& clip : track.clips) {
            // a left-edge ripple keeps the clip where it starts: its footage
            // (and the keyframes on it) moves instead
            if (edge == TrimEdge::Left && existing.count(clip.id)) shiftClip(clip, -d);
            if (moving.count(clip.id)) shiftClip(clip, s);
        }
        for (auto& transition : track.transitions) {
            const bool after = edge == TrimEdge::Right ? transition.cutTime >= editPoint - kEditEps
                                                       : transition.cutTime > editPoint + kEditEps;
            if (after) transition.cutTime += s;
        }
        sortTrack(track);
        repairTransitions(track);
    }
    result.ok = true;
    result.appliedDelta = d;
    return result;
}

TrimResult rollEdit(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, TrimEdge edge, double delta,
                    const std::function<double(const ProjectClip&)>& mediaDuration, double minDuration) {
    TrimResult result;
    const ClipIdSet existing = existingOnly(tracks, ids);
    if (!validTrimSet(tracks, existing, result)) return result;
    double low = -std::numeric_limits<double>::max();
    double high = std::numeric_limits<double>::max();
    ClipIdSet neighbours;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!existing.count(clip.id)) continue;
            edgeLimits(clip, edge, mediaOf(mediaDuration, clip), minDuration, false, low, high);
            const double at = edge == TrimEdge::Left ? clip.timelineStart : clipEnd(clip);
            for (const auto& other : track.clips) {
                if (existing.count(other.id)) continue;
                const double otherEdge = edge == TrimEdge::Left ? clipEnd(other) : other.timelineStart;
                if (std::abs(otherEdge - at) < 1e-3) {
                    neighbours.insert(other.id);
                    edgeLimits(other, opposite(edge), mediaOf(mediaDuration, other), minDuration, false, low, high);
                }
            }
        }
    }
    if (low > high) {
        result.error = "The edit point can't move there.";
        return result;
    }
    const double d = std::clamp(delta, low, high);
    applyEdgeTrim(tracks, existing, edge, d);
    applyEdgeTrim(tracks, neighbours, opposite(edge), d);
    for (auto& track : tracks) {
        // the transition on the edit point moves with it
        for (auto& transition : track.transitions) {
            if (edge == TrimEdge::Right ? existing.count(transition.leftClipId) : existing.count(transition.rightClipId)) {
                transition.cutTime += d;
            }
        }
        sortTrack(track);
    }
    result.ok = true;
    result.appliedDelta = d;
    return result;
}

TrimResult slipClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, double delta,
                     const std::function<double(const ProjectClip&)>& mediaDuration) {
    TrimResult result;
    const ClipIdSet existing = existingOnly(tracks, ids);
    if (!validTrimSet(tracks, existing, result)) return result;
    // ramps and holds slip at unit speed. reverse swaps the drag direction
    const auto rate = [](const ProjectClip& clip) {
        const ClipTimeMap map = clip.timeMap();
        const double v = (map.hold() || map.isRamp()) ? 1.0 : map.constantSpeed();
        return map.reversed() ? v : -v;
    };
    double low = -std::numeric_limits<double>::max();
    double high = std::numeric_limits<double>::max();
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!existing.count(clip.id)) continue;
            const double r = rate(clip);
            const double span = clip.sourceSpan();
            const double media = mediaOf(mediaDuration, clip);
            if (media < 0.0) continue;
            // sourceStart + r d >= 0 and (when known) sourceStart + span + r d <= media
            const double toStart = -clip.sourceStart / r;
            if (r < 0.0) high = std::min(high, toStart);
            else low = std::max(low, toStart);
            if (media > 0.0) {
                const double toEnd = (media - span - clip.sourceStart) / r;
                if (r < 0.0) low = std::max(low, toEnd);
                else high = std::min(high, toEnd);
            }
        }
    }
    if (low > high) {
        result.error = "There is no more footage to slip to.";
        return result;
    }
    const double d = std::clamp(delta, low, high);
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            if (!existing.count(clip.id)) continue;
            const double shift = rate(clip) * d;
            if (std::abs(shift) < 1e-12) continue;
            clip.pinGeneratorTiming();
            clip.sourceStart += shift;
            for (auto& point : clip.speed.points) point.sourceTime += shift;
            retimeClipContent(clip, shift);
        }
    }
    result.ok = true;
    result.appliedDelta = d;
    return result;
}

TrimResult slideClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, double delta,
                      const std::function<double(const ProjectClip&)>& mediaDuration, double minDuration) {
    TrimResult result;
    const ClipIdSet existing = existingOnly(tracks, ids);
    if (!validTrimSet(tracks, existing, result)) return result;
    double low = -std::numeric_limits<double>::max();
    double high = std::numeric_limits<double>::max();
    ClipIdSet before;  // neighbours ending where a slid clip starts
    ClipIdSet after;   // neighbours starting where a slid clip ends
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!existing.count(clip.id)) continue;
            low = std::max(low, -clip.timelineStart);
            bool hasBefore = false;
            bool hasAfter = false;
            double previousEnd = 0.0;
            double nextStart = std::numeric_limits<double>::max();
            for (const auto& other : track.clips) {
                if (existing.count(other.id)) continue;
                if (std::abs(clipEnd(other) - clip.timelineStart) < 1e-3) {
                    hasBefore = true;
                    before.insert(other.id);
                    edgeLimits(other, TrimEdge::Right, mediaOf(mediaDuration, other), minDuration, false, low, high);
                } else if (clipEnd(other) <= clip.timelineStart + 1e-3) {
                    previousEnd = std::max(previousEnd, clipEnd(other));
                }
                if (std::abs(other.timelineStart - clipEnd(clip)) < 1e-3) {
                    hasAfter = true;
                    after.insert(other.id);
                    edgeLimits(other, TrimEdge::Left, mediaOf(mediaDuration, other), minDuration, false, low, high);
                } else if (other.timelineStart >= clipEnd(clip) - 1e-3) {
                    nextStart = std::min(nextStart, other.timelineStart);
                }
            }
            // without a neighbour, the clip moves into the gap but never
            // over the next clip
            if (!hasBefore) low = std::max(low, previousEnd - clip.timelineStart);
            if (!hasAfter && nextStart < std::numeric_limits<double>::max()) high = std::min(high, nextStart - clipEnd(clip));
        }
    }
    if (low > high) {
        result.error = "The clips can't slide there.";
        return result;
    }
    const double d = std::clamp(delta, low, high);
    applyEdgeTrim(tracks, before, TrimEdge::Right, d);
    applyEdgeTrim(tracks, after, TrimEdge::Left, d);
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            if (existing.count(clip.id)) shiftClip(clip, d);
        }
        for (auto& transition : track.transitions) {
            if (existing.count(transition.leftClipId) || existing.count(transition.rightClipId)) transition.cutTime += d;
        }
        sortTrack(track);
    }
    result.ok = true;
    result.appliedDelta = d;
    return result;
}

void insertTime(std::vector<TimelineTrack>& tracks, double time, double length, const std::set<int>& trackSet) {
    if (length <= 0.0) return;
    splitClipsAt(tracks, time, [&trackSet](int t) { return trackSet.count(t) > 0; });
    for (int t : trackSet) {
        TimelineTrack& track = tracks[static_cast<size_t>(t)];
        for (auto& clip : track.clips) {
            if (clip.timelineStart >= time - kRangeEps) shiftClip(clip, length);
        }
        for (auto& transition : track.transitions) {
            if (transition.cutTime > time + kRangeEps) transition.cutTime += length;
        }
        sortTrack(track);
        repairTransitions(track);
    }
}

TrimResult rateStretch(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, TrimEdge edge, double delta, double minDuration) {
    TrimResult result;
    const ClipIdSet existing = existingOnly(tracks, ids);
    if (existing.empty()) {
        result.error = "No clip to stretch.";
        return result;
    }
    if (anyOnLockedTrack(tracks, existing)) {
        result.error = "The clip is on a locked track. Unlock the track to stretch it.";
        return result;
    }
    const bool right = edge == TrimEdge::Right;
    double low = -std::numeric_limits<double>::infinity();
    double high = std::numeric_limits<double>::infinity();
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!existing.count(clip.id)) continue;
            if (clip.speed.hold) {
                result.error = "A frame hold has no speed to stretch.";
                return result;
            }
            const double d = clip.sourceDuration;
            if (clip.timeMap().sourceSpan() <= 1e-9 || d <= 1e-9) {
                result.error = "The clip has no footage to stretch.";
                return result;
            }
            const ClipSpeed speed = ClipTime::sanitized(clip.speed);
            // a ramp's speed comes from its points (held outside them)
            double fastest = speed.points.empty() ? speed.speed : speed.points.front().speed;
            double slowest = fastest;
            for (const SpeedPoint& point : speed.points) {
                fastest = std::max(fastest, point.speed);
                slowest = std::min(slowest, point.speed);
            }
            // a new length d' scales every speed by d / d'
            const double minLength = std::max(minDuration, d * fastest / kMaxClipSpeed);
            const double maxLength = d * slowest / kMinClipSpeed;
            double previousEnd = 0.0;
            double nextStart = std::numeric_limits<double>::infinity();
            for (const auto& other : track.clips) {
                if (existing.count(other.id)) continue;
                const double otherEnd = other.timelineStart + other.sourceDuration;
                if (otherEnd <= clip.timelineStart + kEditEps) previousEnd = std::max(previousEnd, otherEnd);
                if (other.timelineStart >= clip.timelineStart + d - kEditEps) nextStart = std::min(nextStart, other.timelineStart);
            }
            if (right) {
                low = std::max(low, minLength - d);
                high = std::min(high, std::min(maxLength, nextStart - clip.timelineStart) - d);
            } else {
                low = std::max(low, std::max(d - maxLength, previousEnd - clip.timelineStart));
                high = std::min(high, d - minLength);
            }
        }
    }
    if (low > high + 1e-9) {
        result.error = "There is no room to stretch the clip.";
        return result;
    }
    const double applied = std::clamp(delta, low, std::max(low, high));
    std::map<std::string, ClipSpeed> speeds;
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            if (!existing.count(clip.id)) continue;
            const double d = clip.sourceDuration;
            const double factor = d / (right ? d + applied : d - applied);
            ClipSpeed speed = clip.speed;
            speed.speed *= factor;
            for (SpeedPoint& point : speed.points) point.speed *= factor;
            speeds[clip.id] = speed;
        }
    }
    const SpeedResult changed = editSpeeds(tracks, speeds, false, minDuration, right ? 0.0 : applied);
    if (!changed.ok) {
        result.error = changed.error;
        return result;
    }
    result.ok = true;
    result.appliedDelta = applied;
    return result;
}

namespace {
bool checkPlacement(const std::vector<TimelineTrack>& tracks, const std::vector<PlacedClip>& clips, RippleResult& result) {
    if (clips.empty()) {
        result.error = "Nothing to place.";
        return false;
    }
    for (const PlacedClip& placed : clips) {
        if (placed.track < 0 || placed.track >= static_cast<int>(tracks.size())) {
            result.error = "The target track does not exist.";
            return false;
        }
        if (tracks[static_cast<size_t>(placed.track)].locked) {
            result.error = "The target track \"" + trackLabel(tracks, placed.track) + "\" is locked. Unlock it to edit it.";
            return false;
        }
        if (!(placed.clip.sourceDuration > kEditEps)) {
            result.error = "The source range is empty: set the In point before the Out point.";
            return false;
        }
    }
    return true;
}

void placeClips(std::vector<TimelineTrack>& tracks, double time, const std::vector<PlacedClip>& clips, RippleResult& result) {
    for (const PlacedClip& placed : clips) {
        ProjectClip clip = placed.clip;
        clip.timelineStart = time;
        if (result.clip.empty()) result.clip = clip.id;
        TimelineTrack& track = tracks[static_cast<size_t>(placed.track)];
        track.clips.push_back(std::move(clip));
        sortTrack(track);
    }
}
} // namespace

RippleResult insertClips(std::vector<TimelineTrack>& tracks, double time, const std::vector<PlacedClip>& clips) {
    RippleResult result;
    if (!checkPlacement(tracks, clips, result)) return result;
    time = std::max(0.0, time);
    double length = 0.0;
    std::set<int> trackSet;
    for (const PlacedClip& placed : clips) {
        length = std::max(length, placed.clip.sourceDuration);
        trackSet.insert(placed.track);
    }
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        const TimelineTrack& track = tracks[static_cast<size_t>(t)];
        if (!track.locked && track.syncLocked) trackSet.insert(t);
    }
    insertTime(tracks, time, length, trackSet);
    placeClips(tracks, time, clips, result);
    for (int t : trackSet) repairTransitions(tracks[static_cast<size_t>(t)]);
    result.ok = true;
    return result;
}

RippleResult overwriteClips(std::vector<TimelineTrack>& tracks, double time, const std::vector<PlacedClip>& clips) {
    RippleResult result;
    if (!checkPlacement(tracks, clips, result)) return result;
    time = std::max(0.0, time);
    // one removal per length, over all its tracks at once, so linked clips
    // cut on several tracks stay linked to each other
    std::map<double, std::set<int>> tracksByLength;
    std::set<int> touched;
    for (const PlacedClip& placed : clips) {
        tracksByLength[placed.clip.sourceDuration].insert(placed.track);
        touched.insert(placed.track);
    }
    for (const auto& [length, trackSet] : tracksByLength) {
        result.clipsRemoved += removeRange(tracks, time, time + length, trackSet);
    }
    placeClips(tracks, time, clips, result);
    for (int t : touched) repairTransitions(tracks[static_cast<size_t>(t)]);
    result.ok = true;
    return result;
}

RippleResult replaceSource(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, const MediaItem& media,
                           double in, double out) {
    RippleResult result;
    if (media.id.empty() || media.filePath.empty() || !std::isfinite(media.duration) || media.duration <= 0.0 ||
        !std::isfinite(in) || !std::isfinite(out) || in < 0.0 || out > media.duration + kEditEps || out <= in) {
        result.error = "Set a valid In and Out in the Source Monitor.";
        return result;
    }
    const auto targets = expandLinked(tracks, ids);
    if (ids.empty() || !std::includes(targets.begin(), targets.end(), ids.begin(), ids.end())) {
        result.error = "Select a timeline clip to replace.";
        return result;
    }
    std::vector<ProjectClip*> clips;
    double earliest = std::numeric_limits<double>::infinity();
    double last = 0.0;
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            if (!targets.contains(clip.id)) continue;
            if (track.locked) {
                result.error = "Unlock the selected clip and its linked tracks before replacing.";
                return result;
            }
            if (!clip.generator.empty() || (track.type == TimelineTrackType::Video ? !media.hasVideo : !media.hasAudio)) {
                result.error = "The replacement must contain all selected video and audio streams.";
                return result;
            }
            if (!clips.empty() && (clip.linkId.empty() || clip.linkId != clips.front()->linkId ||
                                   clip.filePath != clips.front()->filePath)) {
                result.error = "Replace one clip or one linked source at a time.";
                return result;
            }
            if (!clip.detectionScan.isEmpty()) {
                result.error = "This clip has a saved subject scan. Clear it before changing footage.";
                return result;
            }
            if (std::any_of(track.transitions.begin(), track.transitions.end(), [&](const ProjectTransition& transition) {
                return transition.leftClipId == clip.id || transition.rightClipId == clip.id;
            })) {
                result.error = "Remove transitions touching the clip before changing footage.";
                return result;
            }
            earliest = std::min(earliest, clip.sourceStart);
            last = std::max(last, clip.timeMap().sourceEnd());
            clips.push_back(&clip);
        }
    }
    if (last - earliest > out - in + kEditEps || std::any_of(clips.begin(), clips.end(), [&](const ProjectClip* c) {
        return c->speed.hold && in + (c->sourceStart - earliest) >= out;
    })) {
        result.error = "The marked source is too short for the current duration and speed.";
        return result;
    }
    const double shift = in - earliest;
    if (std::abs(shift) < 1e-9 && std::all_of(clips.begin(), clips.end(), [&](const ProjectClip* c) {
        return c->mediaId == media.id && c->filePath == media.filePath && c->datamoshProxyPath == media.datamoshProxyPath;
    })) {
        result.error = "The selected footage and source In are already in use.";
        return result;
    }
    for (auto* clip : clips) {
        clip->mediaId = media.id;
        clip->filePath = media.filePath;
        clip->datamoshProxyPath = media.datamoshProxyPath;
        clip->sourceStart = in + (clip->sourceStart - earliest);
        for (auto& point : clip->speed.points) point.sourceTime += shift;
        for (auto& key : clip->gainKeys) key.sourceTime += shift;
    }
    result.ok = true;
    return result;
}

namespace {
// a frame hold needs an unlocked video clip under `time`
ProjectClip* holdTarget(std::vector<TimelineTrack>& tracks, const std::string& clipId, double time, RippleResult& result,
                        int& trackIndex) {
    const ClipLocation at = findClip(tracks, clipId);
    if (!at) {
        result.error = "Select the video clip to hold.";
        return nullptr;
    }
    trackIndex = at.track;
    TimelineTrack& track = tracks[static_cast<size_t>(at.track)];
    ProjectClip& clip = track.clips[static_cast<size_t>(at.clip)];
    if (track.locked) result.error = "The clip is on a locked track. Unlock the track to edit it.";
    else if (track.type == TimelineTrackType::Audio) result.error = "Frame holds are for video clips.";
    else if (clip.speed.hold) result.error = "That clip is already a frame hold.";
    else if (time < clip.timelineStart - kEditEps || time > clipEnd(clip) - kRangeEps) result.error = "Put the playhead over the clip.";
    return result.error.empty() ? &clip : nullptr;
}

void makeHold(ProjectClip& clip, double heldSource) {
    clip.pinGeneratorTiming();
    const double shift = heldSource - clip.sourceStart;
    clip.sourceStart = heldSource;
    retimeClipContent(clip, shift);
    clip.speed = ClipSpeed{1.0, {}, clip.speed.reverse, true};
    clip.gainKeys.clear();
    clip.fadeIn = clip.fadeOut = 0.0;
    clip.fadeInOutside = clip.fadeOutOutside = 0.0;
}
} // namespace

RippleResult addFrameHold(std::vector<TimelineTrack>& tracks, const std::string& clipId, double time) {
    RippleResult result;
    int trackIndex = -1;
    ProjectClip* clip = holdTarget(tracks, clipId, time, result, trackIndex);
    if (!clip) return result;
    const double heldSource = clip->sourceAtTimeline(time);
    std::string holdId = clip->id;
    if (time > clip->timelineStart + kRangeEps) {
        // only this clip is cut: its linked audio keeps playing
        const auto created = splitClipsAt(tracks, time, [trackIndex](int t) { return t == trackIndex; }, nullptr,
            [&holdId](const ProjectClip& candidate) { return candidate.id == holdId; });
        if (created.empty()) {
            result.error = "The clip could not be cut there.";
            return result;
        }
        holdId = created.front();
    }
    const ClipLocation at = findClip(tracks, holdId);
    makeHold(tracks[static_cast<size_t>(at.track)].clips[static_cast<size_t>(at.clip)], heldSource);
    normalizeLinks(tracks);
    result.ok = true;
    result.clip = holdId;
    return result;
}

RippleResult insertFrameHold(std::vector<TimelineTrack>& tracks, const std::string& clipId, double time, double length) {
    RippleResult result;
    if (!(length > 0.0)) {
        result.error = "The hold needs a length.";
        return result;
    }
    int trackIndex = -1;
    ProjectClip* clip = holdTarget(tracks, clipId, time, result, trackIndex);
    if (!clip) return result;
    ProjectClip hold = *clip;
    hold.pinGeneratorTiming();
    const double heldSource = clip->sourceAtTimeline(time);
    std::set<int> trackSet{trackIndex};
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        if (!tracks[static_cast<size_t>(t)].locked && tracks[static_cast<size_t>(t)].syncLocked) trackSet.insert(t);
    }
    insertTime(tracks, time, length, trackSet);
    hold.id = uniqueClipId(tracks, hold.id + "_hold");
    const std::string holdId = hold.id;
    hold.linkId.clear();
    hold.timelineStart = time;
    hold.sourceDuration = length;
    TimelineTrack& track = tracks[static_cast<size_t>(trackIndex)];
    if (!hold.useClipEffects) {
        if (hold.effects.empty()) hold.effects = track.effects;
        hold.useClipEffects = true;
    }
    for (auto& effect : hold.effects) effect.instanceId += "_hold";
    makeHold(hold, heldSource);
    track.clips.push_back(std::move(hold));
    sortTrack(track);
    result.ok = true;
    result.clip = holdId;
    result.closed = -length; // time added
    return result;
}

bool canGroup(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    int count = 0;
    std::set<std::string> groups;
    bool anyUngrouped = false;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!ids.count(clip.id)) continue;
            ++count;
            if (clip.groupId.empty()) anyUngrouped = true;
            else groups.insert(clip.groupId);
        }
    }
    return count >= 2 && (anyUngrouped || groups.size() > 1);
}

bool canUngroup(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (ids.count(clip.id) && !clip.groupId.empty()) return true;
        }
    }
    return false;
}

std::string groupClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    if (!canGroup(tracks, ids)) return {};
    const std::string group = "group_" + freshToken();
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            if (ids.count(clip.id)) clip.groupId = group;
        }
    }
    normalizeGroups(tracks);
    return group;
}

void ungroupClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    const ClipIdSet all = expandGroups(tracks, ids);
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            if (all.count(clip.id)) clip.groupId.clear();
        }
    }
}

ClipIdSet expandGroups(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    std::set<std::string> groups;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (ids.count(clip.id) && !clip.groupId.empty()) groups.insert(clip.groupId);
        }
    }
    ClipIdSet result = existingOnly(tracks, ids);
    if (groups.empty()) return result;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!clip.groupId.empty() && groups.count(clip.groupId)) result.insert(clip.id);
        }
    }
    return result;
}

void normalizeGroups(std::vector<TimelineTrack>& tracks) {
    std::map<std::string, int> members;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!clip.groupId.empty()) ++members[clip.groupId];
        }
    }
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            if (!clip.groupId.empty() && members[clip.groupId] < 2) clip.groupId.clear();
        }
    }
}

double clipLevelDb(const ProjectClip& clip) {
    if (clip.gainKeys.empty()) return ClipGain::linearToDb(clip.volume);
    double loudest = kSilenceDb;
    for (const GainKey& key : clip.gainKeys) loudest = std::max(loudest, key.gainDb);
    return loudest;
}

double adjustClipGain(ProjectClip& clip, double deltaDb) {
    if (!std::isfinite(deltaDb)) return 0.0;
    // limit a boost so the loudest part reaches at most +12 dB
    const double level = clipLevelDb(clip);
    const double delta = deltaDb > 0.0 ? std::min(deltaDb, std::max(0.0, kMaxGainDb - level)) : deltaDb;
    if (clip.gainKeys.empty()) {
        const double db = ClipGain::clampDb(level + delta);
        clip.volume = std::clamp(ClipGain::dbToLinear(db), 0.0, 4.0);
        return db - level;
    }
    for (GainKey& key : clip.gainKeys) key.gainDb = ClipGain::clampDb(key.gainDb + delta);
    return delta;
}

double setClipGain(ProjectClip& clip, double db) {
    return adjustClipGain(clip, ClipGain::clampDb(db) - clipLevelDb(clip));
}


std::map<std::string, std::vector<DuplicateRange>> duplicateFrames(const std::vector<TimelineTrack>& tracks) {
    struct Use {
        const ProjectClip* clip = nullptr;
        double sourceLow = 0.0;
        double sourceHigh = 0.0;
    };
    std::map<std::string, std::vector<Use>> byMedia;
    for (const TimelineTrack& track : tracks) {
        if (track.type != TimelineTrackType::Video) continue;
        for (const ProjectClip& clip : track.clips) {
            if (!clip.enabled || !clip.generator.empty() || clip.sourceDuration <= 1e-6) continue;
            const ClipTimeMap map = clip.timeMap();
            if (map.hold()) continue; // a frame hold shows one frame
            const double a = map.sourceAt(0.0);
            const double b = map.sourceAt(clip.sourceDuration);
            byMedia[clip.mediaId.empty() ? clip.id : clip.mediaId].push_back({&clip, std::min(a, b), std::max(a, b)});
        }
    }
    std::map<std::string, std::vector<DuplicateRange>> result;
    int group = 0;
    for (const auto& [media, uses] : byMedia) {
        bool any = false;
        for (size_t i = 0; i < uses.size(); ++i) {
            for (size_t j = 0; j < uses.size(); ++j) {
                if (i == j) continue;
                const double low = std::max(uses[i].sourceLow, uses[j].sourceLow);
                const double high = std::min(uses[i].sourceHigh, uses[j].sourceHigh);
                if (high - low <= 1e-6) continue;
                // back to clip i's timeline through its time map
                const ProjectClip& clip = *uses[i].clip;
                const ClipTimeMap map = clip.timeMap();
                const double t0 = map.localAt(low);
                const double t1 = map.localAt(high);
                DuplicateRange range;
                range.start = clip.timelineStart + std::clamp(std::min(t0, t1), 0.0, clip.sourceDuration);
                range.end = clip.timelineStart + std::clamp(std::max(t0, t1), 0.0, clip.sourceDuration);
                range.group = group;
                if (range.end - range.start > 1e-6) {
                    result[clip.id].push_back(range);
                    any = true;
                }
            }
        }
        if (any) ++group;
    }
    // merge overlapping ranges per clip
    for (auto& [id, ranges] : result) {
        std::sort(ranges.begin(), ranges.end(), [](const DuplicateRange& a, const DuplicateRange& b) { return a.start < b.start; });
        std::vector<DuplicateRange> merged;
        for (const DuplicateRange& range : ranges) {
            if (!merged.empty() && range.start <= merged.back().end + 1e-9) {
                merged.back().end = std::max(merged.back().end, range.end);
            } else {
                merged.push_back(range);
            }
        }
        ranges = std::move(merged);
    }
    return result;
}

int deleteEmptyTracks(std::vector<TimelineTrack>& tracks) {
    const auto empty = [](const TimelineTrack& track) {
        return !track.locked && track.clips.empty() && track.transitions.empty() && track.layerEffects.empty() &&
               track.layerMasks.empty();
    };
    int removed = 0;
    for (TimelineTrackType type : {TimelineTrackType::Video, TimelineTrackType::Audio}) {
        int ofType = 0;
        int emptyOfType = 0;
        for (const TimelineTrack& track : tracks) {
            if (track.type != type) continue;
            ++ofType;
            if (empty(track)) ++emptyOfType;
        }
        // keep one track of the type when every one of them is empty
        bool keepOne = ofType > 0 && emptyOfType == ofType;
        for (auto it = tracks.begin(); it != tracks.end();) {
            if (it->type == type && empty(*it)) {
                if (keepOne) {
                    keepOne = false;
                    ++it;
                    continue;
                }
                it = tracks.erase(it);
                ++removed;
            } else {
                ++it;
            }
        }
    }
    return removed;
}

} // namespace TimelineEdit
