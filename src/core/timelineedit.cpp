#include "timelineedit.h"
#include <algorithm>
#include <cmath>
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
    std::stable_sort(track.clips.begin(), track.clips.end(), [](const ProjectClip& a, const ProjectClip& b) {
        return a.timelineStart < b.timelineStart;
    });
}

namespace {

// Indices of the tracks of one type, in timeline order.
std::vector<int> tracksOfType(const std::vector<TimelineTrack>& tracks, TimelineTrackType type) {
    std::vector<int> result;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        if (tracks[t].type == type) result.push_back(t);
    }
    return result;
}

int nextTrackId(const std::vector<TimelineTrack>& tracks) {
    int id = 1;
    for (const auto& track : tracks) id = std::max(id, track.id + 1);
    return id;
}

int appendTrack(std::vector<TimelineTrack>& tracks, TimelineTrackType type) {
    TimelineTrack track;
    track.id = nextTrackId(tracks);
    track.type = type;
    track.name = (type == TimelineTrackType::Audio ? "Audio " : "Video ") + std::to_string(track.id);
    tracks.push_back(std::move(track));
    return static_cast<int>(tracks.size()) - 1;
}

bool idTaken(const std::vector<TimelineTrack>& tracks, const std::string& id) {
    return static_cast<bool>(findClip(tracks, id));
}

// New identities for a copied clip's effects and masks (mask targets follow).
void reidentify(ProjectClip& clip, const std::string& suffix) {
    std::map<std::string, std::string> effectIds;
    for (auto& effect : clip.effects) {
        const std::string newId = effect.instanceId + suffix;
        effectIds[effect.instanceId] = newId;
        effect.instanceId = newId;
    }
    for (auto& mask : clip.masks) {
        mask.id += suffix;
        for (auto& target : mask.targetEffectIds) {
            const auto found = effectIds.find(target);
            if (found != effectIds.end()) target = found->second;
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

MoveResult moveClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids, double deltaTime, int trackSteps) {
    MoveResult result;
    const ClipIdSet existing = existingOnly(tracks, ids);
    if (existing.empty()) {
        result.error = "Nothing selected.";
        return result;
    }
    if (anyOnLockedTrack(tracks, existing)) {
        result.error = "A selected clip is on a locked track.";
        return result;
    }
    const double delta = clampMoveDelta(tracks, existing, deltaTime);

    // Destination of every clip, checked before anything changes.
    struct Plan {
        std::string id;
        int fromTrack;
        int toTrack;       // -1: new track of `type`
        TimelineTrackType type;
    };
    std::vector<Plan> plans;
    const auto videoTracks = tracksOfType(tracks, TimelineTrackType::Video);
    const auto audioTracks = tracksOfType(tracks, TimelineTrackType::Audio);
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        for (const auto& clip : tracks[t].clips) {
            if (!existing.count(clip.id)) continue;
            const auto& sameType = tracks[t].type == TimelineTrackType::Audio ? audioTracks : videoTracks;
            const int position = static_cast<int>(std::find(sameType.begin(), sameType.end(), t) - sameType.begin());
            const int target = position + trackSteps;
            if (target < 0 || target > static_cast<int>(sameType.size())) {
                result.error = "There is no track to move the clips to.";
                return result;
            }
            const int toTrack = target == static_cast<int>(sameType.size()) ? -1 : sameType[static_cast<size_t>(target)];
            if (toTrack >= 0 && tracks[toTrack].locked) {
                result.error = "The destination track is locked.";
                return result;
            }
            plans.push_back({clip.id, t, toTrack, tracks[t].type});
        }
    }

    int newVideoTrack = -1;
    int newAudioTrack = -1;
    std::vector<std::pair<int, ProjectClip>> moving;
    for (const Plan& plan : plans) {
        auto& clips = tracks[plan.fromTrack].clips;
        const auto it = std::find_if(clips.begin(), clips.end(), [&](const ProjectClip& c) { return c.id == plan.id; });
        ProjectClip clip = *it;
        clips.erase(it);
        clip.timelineStart = std::max(0.0, clip.timelineStart + delta);
        int destination = plan.toTrack;
        if (destination < 0) {
            int& created = plan.type == TimelineTrackType::Audio ? newAudioTrack : newVideoTrack;
            if (created < 0) created = appendTrack(tracks, plan.type);
            destination = created;
        }
        moving.emplace_back(destination, std::move(clip));
    }
    for (auto& [destination, clip] : moving) tracks[destination].clips.push_back(std::move(clip));
    // Transitions belong to a track and its clip pair: drop those whose
    // clips no longer sit next to each other on that track.
    for (auto& track : tracks) {
        sortTrack(track);
        track.transitions.erase(std::remove_if(track.transitions.begin(), track.transitions.end(), [&](const ProjectTransition& tr) {
            const bool movedPair = existing.count(tr.leftClipId) || existing.count(tr.rightClipId);
            if (!movedPair) return false;
            const ProjectClip* left = nullptr;
            const ProjectClip* right = nullptr;
            for (const auto& c : track.clips) {
                if (c.id == tr.leftClipId) left = &c;
                if (c.id == tr.rightClipId) right = &c;
            }
            if (!left || !right) return true;
            return std::abs(left->timelineStart + left->sourceDuration - right->timelineStart) > 0.35;
        }), track.transitions.end());
        for (auto& tr : track.transitions) {
            if (!existing.count(tr.leftClipId) && !existing.count(tr.rightClipId)) continue;
            for (const auto& c : track.clips) {
                if (c.id == tr.rightClipId) tr.cutTime = c.timelineStart;
            }
        }
    }
    result.ok = true;
    result.appliedDelta = delta;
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
    return removed;
}

Clipboard copyClips(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    Clipboard clipboard;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        for (const auto& clip : tracks[t].clips) {
            if (!ids.count(clip.id)) continue;
            ClipboardClip entry;
            entry.clip = clip;
            if (entry.clip.mediaId.empty()) entry.clip.mediaId = clip.id;
            entry.trackIndex = t;
            entry.trackType = tracks[t].type;
            clipboard.clips.push_back(std::move(entry));
        }
    }
    std::stable_sort(clipboard.clips.begin(), clipboard.clips.end(), [](const ClipboardClip& a, const ClipboardClip& b) {
        return a.clip.timelineStart < b.clip.timelineStart;
    });
    // Transitions travel with the clips when both of their clips are copied.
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

ClipIdSet pasteClips(std::vector<TimelineTrack>& tracks, const Clipboard& clipboard, double atTime) {
    ClipIdSet pasted;
    if (clipboard.empty()) return pasted;
    const std::string token = freshToken();
    std::map<std::string, std::string> linkIds;  // old group -> new group
    std::map<int, int> trackFor;                 // clipboard track -> destination
    std::map<std::string, std::string> newIds;   // copied clip id -> pasted id
    std::map<std::string, int> pastedTrack;      // pasted id -> destination track
    for (const ClipboardClip& entry : clipboard.clips) {
        int destination = -1;
        const auto known = trackFor.find(entry.trackIndex);
        if (known != trackFor.end()) {
            destination = known->second;
        } else {
            // Original track, else the next unlocked track of the same type, else a new one.
            for (int t = entry.trackIndex; t < static_cast<int>(tracks.size()); ++t) {
                if (t >= 0 && tracks[t].type == entry.trackType && !tracks[t].locked) {
                    destination = t;
                    break;
                }
            }
            if (destination < 0) {
                TimelineTrack track;
                track.id = nextTrackId(tracks);
                track.type = entry.trackType;
                track.name = (entry.trackType == TimelineTrackType::Audio ? "Audio " : "Video ") + std::to_string(track.id);
                tracks.push_back(std::move(track));
                destination = static_cast<int>(tracks.size()) - 1;
            }
            trackFor[entry.trackIndex] = destination;
        }
        ProjectClip clip = entry.clip;
        const std::string suffix = "_p" + token;
        clip.id = uniqueClipId(tracks, entry.clip.id + suffix);
        reidentify(clip, suffix);
        if (!clip.linkId.empty()) {
            auto& group = linkIds[clip.linkId];
            if (group.empty()) group = clip.linkId + "_p" + token;
            clip.linkId = group;
        }
        clip.timelineStart = std::max(0.0, atTime + (entry.clip.timelineStart - clipboard.earliestStart));
        newIds[entry.clip.id] = clip.id;
        pastedTrack[clip.id] = destination;
        pasted.insert(clip.id);
        tracks[destination].clips.push_back(std::move(clip));
    }
    for (const ClipboardTransition& entry : clipboard.transitions) {
        const auto left = newIds.find(entry.transition.leftClipId);
        const auto right = newIds.find(entry.transition.rightClipId);
        if (left == newIds.end() || right == newIds.end()) continue;
        const int destination = pastedTrack[left->second];
        if (pastedTrack[right->second] != destination || tracks[destination].type != TimelineTrackType::Video) continue;
        ProjectTransition transition = entry.transition;
        transition.id = entry.transition.id + "_p" + token;
        transition.leftClipId = left->second;
        transition.rightClipId = right->second;
        transition.cutTime = atTime + (entry.transition.cutTime - clipboard.earliestStart);
        tracks[destination].transitions.push_back(std::move(transition));
    }
    for (auto& track : tracks) sortTrack(track);
    normalizeLinks(tracks);
    return pasted;
}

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
    // One delta for all clips (linked partners stay in sync), limited by
    // the tightest clip.
    double low = -std::numeric_limits<double>::max();
    double high = std::numeric_limits<double>::max();
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!existing.count(clip.id)) continue;
            const double media = mediaDuration ? mediaDuration(clip) : 0.0;
            if (edge == TrimEdge::Left) {
                low = std::max(low, std::max(-clip.sourceStart, -clip.timelineStart));
                high = std::min(high, clip.sourceDuration - minDuration);
            } else {
                low = std::max(low, minDuration - clip.sourceDuration);
                if (media > 0.0) high = std::min(high, media - (clip.sourceStart + clip.sourceDuration));
            }
        }
    }
    if (low > high) {
        result.error = "The clips can't be trimmed together.";
        return result;
    }
    const double d = std::clamp(delta, low, high);
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            if (!existing.count(clip.id)) continue;
            if (edge == TrimEdge::Left) {
                clip.timelineStart += d;
                clip.sourceStart += d;
                clip.sourceDuration -= d;
                // Mask keys are clip-local: keep them on the same footage.
                for (auto& mask : clip.masks) retimeMask(mask, d);
            } else {
                clip.sourceDuration += d;
            }
        }
        // Transitions at a trimmed edge follow it.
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

ClipIdSet duplicateClips(std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
    const Clipboard clipboard = copyClips(tracks, ids);
    if (clipboard.empty()) return {};
    double end = 0.0;
    for (const auto& entry : clipboard.clips) end = std::max(end, entry.clip.timelineStart + entry.clip.sourceDuration);
    return pasteClips(tracks, clipboard, end);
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
    return count >= 2 && video && audio && !alreadyOneGroup;
}

bool canUnlink(const std::vector<TimelineTrack>& tracks, const ClipIdSet& ids) {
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

} // namespace TimelineEdit
