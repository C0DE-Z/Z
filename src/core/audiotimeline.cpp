#include "audiotimeline.h"
#include "project.h"
#include <algorithm>

double AudioTimelineSegment::envelope(double t) const {
    const double inClip = clipOffset + t;
    double e = 1.0;
    if (fadeIn > 1e-6) e = std::min(e, std::max(0.0, inClip / fadeIn));
    if (fadeOut > 1e-6) e = std::min(e, std::max(0.0, (clipDuration - inClip) / fadeOut));
    return e;
}

namespace AudioTimeline {

std::vector<AudioTimelineSegment> build(const std::vector<TimelineTrack>& tracks) {
    const bool dedicatedAudio = std::any_of(tracks.begin(), tracks.end(), [](const TimelineTrack& track) {
        return track.type == TimelineTrackType::Audio;
    });
    std::vector<AudioTimelineSegment> segments;
    for (size_t trackIndex = 0; trackIndex < tracks.size(); ++trackIndex) {
        const TimelineTrack& track = tracks[trackIndex];
        if (track.muted) continue;
        if (dedicatedAudio && track.type != TimelineTrackType::Audio) continue;
        if (!dedicatedAudio && track.hidden) continue;
        for (const ProjectClip& clip : track.clips) {
            if (clip.sourceDuration <= 1e-6 || clip.volume <= 0.0 || clip.filePath.empty()) continue;
            AudioTimelineSegment segment;
            segment.clipId = clip.id;
            segment.mediaId = clip.mediaId.empty() ? clip.id : clip.mediaId;
            segment.filePath = clip.filePath;
            segment.timelineStart = clip.timelineStart;
            segment.sourceStart = std::max(0.0, clip.sourceStart);
            segment.duration = clip.sourceDuration;
            segment.gain = static_cast<float>(std::clamp(clip.volume * track.volume, 0.0, 16.0));
            if (segment.gain <= 0.0f) continue;
            segment.trackIndex = static_cast<int>(trackIndex);
            segment.fadeIn = std::min(clip.fadeIn, clip.sourceDuration);
            segment.fadeOut = std::min(clip.fadeOut, clip.sourceDuration);
            segment.clipOffset = 0.0;
            segment.clipDuration = clip.sourceDuration;
            segments.push_back(std::move(segment));
        }
    }
    std::stable_sort(segments.begin(), segments.end(), [](const AudioTimelineSegment& a, const AudioTimelineSegment& b) {
        return a.timelineStart < b.timelineStart;
    });
    return segments;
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
        clipped.sourceStart = segment.sourceStart + (a - segment.timelineStart);
        clipped.clipOffset = segment.clipOffset + (a - segment.timelineStart);
        clipped.timelineStart = a - start;
        clipped.duration = b - a;
        result.push_back(std::move(clipped));
    }
    return result;
}

} // namespace AudioTimeline
