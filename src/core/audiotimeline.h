#ifndef AUDIOTIMELINE_H
#define AUDIOTIMELINE_H

#include <string>
#include <vector>

struct TimelineTrack;

// One clip's contribution to the soundtrack: `duration` seconds of
// `filePath` starting at `sourceStart`, placed at `timelineStart`, scaled by
// `gain`. Segments may overlap; overlapping segments are summed.
struct AudioTimelineSegment {
    std::string clipId;
    std::string mediaId;
    std::string filePath;
    double timelineStart = 0.0;
    double sourceStart = 0.0;
    double duration = 0.0;
    float gain = 1.0f;           // clip volume x track volume
    int trackIndex = 0;
    // Fades are defined on the whole clip: the segment starts `clipOffset`
    // seconds into a clip of `clipDuration` seconds (export ranges cut clips).
    double fadeIn = 0.0;
    double fadeOut = 0.0;
    double clipOffset = 0.0;
    double clipDuration = 0.0;

    // Gain envelope at `t` seconds into this segment (0..1, fades only).
    double envelope(double t) const;

    bool operator==(const AudioTimelineSegment&) const = default;
};

namespace AudioTimeline {

// The audible clips of a project, shared by preview playback and export so
// both hear the same mix:
//  * projects with dedicated Audio tracks: every clip on an unmuted Audio
//    track (video tracks are silent; their sound lives on the linked audio clip);
//  * older projects without Audio tracks: clips on unmuted, visible Video tracks.
// Clips with zero volume or no duration are skipped. Ordered by timelineStart.
std::vector<AudioTimelineSegment> build(const std::vector<TimelineTrack>& tracks);

// Segments clipped to [start, start + duration), with timelineStart made
// relative to `start` (export ranges).
std::vector<AudioTimelineSegment> clipToRange(const std::vector<AudioTimelineSegment>& segments,
                                              double start, double duration);

} // namespace AudioTimeline

#endif
