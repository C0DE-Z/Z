#include "audiotimeline.h"
#include "project.h"
#include <algorithm>
#include <limits>

namespace AudioTimeline {

namespace {

double knownDuration(const ProjectClip& clip, const std::map<std::string, double>& mediaDurations) {
    const auto it = mediaDurations.find(clip.mediaId.empty() ? clip.id : clip.mediaId);
    return it != mediaDurations.end() && it->second > 0.0 ? it->second : 0.0;
}

// Timeline seconds of media the clip could play after its end (tail) or
// before its start (head), through its time map. Source time 0 always
// limits; the media's end only when its length is known.
double tailHandle(const ProjectClip& clip, const std::map<std::string, double>& mediaDurations) {
    const ClipTimeMap map = clip.timeMap();
    if (map.hold()) return 0.0;
    const double mediaEnd = knownDuration(clip, mediaDurations);
    if (!map.reversed() && mediaEnd <= 0.0) return std::numeric_limits<double>::infinity();
    return std::max(0.0, map.localAt(map.reversed() ? 0.0 : mediaEnd) - clip.sourceDuration);
}

double headHandle(const ProjectClip& clip, const std::map<std::string, double>& mediaDurations) {
    const ClipTimeMap map = clip.timeMap();
    if (map.hold()) return 0.0;
    const double mediaEnd = knownDuration(clip, mediaDurations);
    if (map.reversed() && mediaEnd <= 0.0) return std::numeric_limits<double>::infinity();
    return std::max(0.0, -map.localAt(map.reversed() ? mediaEnd : 0.0));
}

// Turns the audio transitions of one track into crossfades between the
// segments built for it (segments[first..]).
void applyCrossfades(const TimelineTrack& track, std::vector<AudioTimelineSegment>& segments, size_t first,
                     const std::map<std::string, double>& mediaDurations) {
    const auto segmentOf = [&](const std::string& clipId) -> AudioTimelineSegment* {
        for (size_t i = first; i < segments.size(); ++i) {
            if (segments[i].clipId == clipId) return &segments[i];
        }
        return nullptr;
    };
    const auto clipOf = [&](const std::string& clipId) -> const ProjectClip* {
        for (const ProjectClip& clip : track.clips) {
            if (clip.id == clipId) return &clip;
        }
        return nullptr;
    };
    for (const ProjectTransition& transition : track.transitions) {
        const AudioTransitions::Info* info = AudioTransitions::find(transition.pluginId);
        if (!info || !(transition.duration > 1e-6)) continue;
        AudioTimelineSegment* outgoing = segmentOf(transition.leftClipId);
        AudioTimelineSegment* incoming = segmentOf(transition.rightClipId);
        const ProjectClip* left = clipOf(transition.leftClipId);
        const ProjectClip* right = clipOf(transition.rightClipId);
        if (!outgoing || !incoming || !left || !right || outgoing == incoming) continue;
        const double cut = right->timelineStart;
        if (std::abs(left->timelineStart + left->sourceDuration - cut) > 1e-3) continue; // not adjacent
        if (outgoing->crossOut.active() || incoming->crossIn.active()) continue;        // one per cut
        // The window as the timeline draws it: centred on the transition's
        // centre (cutTime; dragging one edge moves it off the cut).
        const double d = transition.duration;
        double w0 = transition.cutTime - d / 2.0;
        double w1 = transition.cutTime + d / 2.0;
        if (transition.alignment == "start") {
            w0 = cut;
            w1 = cut + d;
        } else if (transition.alignment == "end") {
            w0 = cut - d;
            w1 = cut;
        }
        w0 = std::max(w0, left->timelineStart);
        w1 = std::min(w1, right->timelineStart + right->sourceDuration);
        if (w1 - w0 <= 1e-6) continue;
        // The outgoing clip plays on into its tail and is silent by the end of
        // the window, or by the end of its media if that comes first.
        const double tail = std::max(0.0, std::min(w1 - cut, tailHandle(*left, mediaDurations)));
        outgoing->duration += tail;
        outgoing->envelope.fadeOut = ClipFade{};
        outgoing->crossOut = SegmentCrossfade{w0 - left->timelineStart, std::min(w1, cut + tail) - w0, info->curve};
        // The incoming clip starts early from its head handle (or as early as
        // its media allows) and reaches full level at the end of the window.
        const double head = std::max(0.0, std::min(cut - w0, headHandle(*right, mediaDurations)));
        incoming->timelineStart -= head;
        incoming->duration += head;
        incoming->clipOffset -= head;
        incoming->envelope.fadeIn = ClipFade{};
        const double inStart = std::max(w0, cut - head);
        incoming->crossIn = SegmentCrossfade{inStart - right->timelineStart, w1 - inStart, info->curve};
    }
}

} // namespace

std::vector<AudioTimelineSegment> build(const std::vector<TimelineTrack>& tracks,
                                        const std::map<std::string, double>& mediaDurations) {
    const bool dedicatedAudio = std::any_of(tracks.begin(), tracks.end(), [](const TimelineTrack& track) {
        return track.type == TimelineTrackType::Audio;
    });
    const auto carriesAudio = [&](const TimelineTrack& track) {
        return dedicatedAudio ? track.type == TimelineTrackType::Audio : !track.hidden;
    };
    const bool anySolo = std::any_of(tracks.begin(), tracks.end(), [&](const TimelineTrack& track) {
        return carriesAudio(track) && track.solo;
    });
    std::vector<AudioTimelineSegment> segments;
    for (size_t trackIndex = 0; trackIndex < tracks.size(); ++trackIndex) {
        const TimelineTrack& track = tracks[trackIndex];
        if (!carriesAudio(track) || track.muted || (anySolo && !track.solo)) continue;
        const float trackGain = static_cast<float>(std::clamp(track.volume, 0.0, 4.0));
        if (trackGain <= 0.0f) continue;
        const size_t firstOfTrack = segments.size();
        for (const ProjectClip& clip : track.clips) {
            if (!clip.enabled || clip.speed.hold || clip.sourceDuration <= 1e-6 || clip.filePath.empty()) continue;
            if (clip.gainKeys.empty() && clip.volume <= 0.0) continue;
            AudioTimelineSegment segment;
            segment.clipId = clip.id;
            segment.mediaId = clip.mediaId.empty() ? clip.id : clip.mediaId;
            segment.filePath = clip.filePath;
            segment.timelineStart = clip.timelineStart;
            segment.duration = clip.sourceDuration;
            segment.clipOffset = 0.0;
            segment.trackGain = trackGain;
            segment.trackPan = static_cast<float>(std::clamp(track.pan, -1.0, 1.0));
            segment.clipPan = static_cast<float>(std::clamp(clip.pan, -1.0, 1.0));
            segment.channels = clip.audioChannels;
            segment.trackIndex = static_cast<int>(trackIndex);
            segment.preservePitch = clip.preservePitch;
            segment.envelope = clip.envelope();
            segments.push_back(std::move(segment));
        }
        if (track.type == TimelineTrackType::Audio && !track.transitions.empty()) {
            applyCrossfades(track, segments, firstOfTrack, mediaDurations);
        }
    }
    std::stable_sort(segments.begin(), segments.end(), [](const AudioTimelineSegment& a, const AudioTimelineSegment& b) {
        return a.timelineStart < b.timelineStart;
    });
    return segments;
}

AudioBusConfig buses(const std::vector<TimelineTrack>& tracks, const std::vector<AudioEffect>& masterEffects) {
    AudioBusConfig config;
    config.trackEffects.reserve(tracks.size());
    for (const TimelineTrack& track : tracks) config.trackEffects.push_back(track.audioEffects);
    config.masterEffects = masterEffects;
    return config;
}

std::vector<AudioTimelineSegment> clipToRange(const std::vector<AudioTimelineSegment>& segments,
                                              double start, double duration) {
    std::vector<AudioTimelineSegment> result;
    const double end = start + duration;
    for (const AudioTimelineSegment& segment : segments) {
        const double segmentEnd = segment.timelineStart + segment.duration;
        const double a = std::max(start, segment.timelineStart);
        const double b = std::min(end, segmentEnd);
        if (b - a <= 1e-6) continue;
        AudioTimelineSegment clipped = segment;
        clipped.clipOffset = segment.clipOffset + (a - segment.timelineStart);
        clipped.timelineStart = a - start;
        clipped.duration = b - a;
        result.push_back(std::move(clipped));
    }
    return result;
}

} // namespace AudioTimeline
