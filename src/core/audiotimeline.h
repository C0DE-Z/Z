#ifndef AUDIOTIMELINE_H
#define AUDIOTIMELINE_H

#include <map>
#include <string>
#include <vector>

#include "core/audioeffects.h"
#include "core/audiotransitions.h"
#include "core/clipenvelope.h"

struct TimelineTrack;

// One clip's contribution to the soundtrack, as heard in preview playback and
// export alike. The segment covers `duration` timeline seconds from
// `timelineStart`, starting `clipOffset` seconds into its clip (export
// ranges cut clips). `envelope` describes the whole clip: its time map
// (speed, ramps, reverse) and its volume automation (clip volume, gain keys,
// fades). Track volume is applied on top; the master gain after mixing.
// Segments may overlap; overlapping segments are summed.
//
// An audio transition (crossfade) extends the clips into their handles: the
// outgoing segment plays past its clip's end and the incoming one starts
// before its clip (negative clipOffset), each with a crossfade gain over a
// window in clip-local seconds.
struct SegmentCrossfade {
    double start = 0.0;  // clip-local seconds where the fade begins
    double length = 0.0; // 0: none
    AudioTransitions::Curve curve = AudioTransitions::Curve::ConstantPower;
    bool active() const { return length > 1e-9; }
    bool operator==(const SegmentCrossfade&) const = default;
};

struct AudioTimelineSegment {
    std::string clipId;
    std::string mediaId;
    std::string filePath;
    double timelineStart = 0.0;
    double duration = 0.0;
    double clipOffset = 0.0;
    float trackGain = 1.0f;   // track volume (mute and solo already resolved)
    float trackPan = 0.0f;    // track balance, -1 (left) .. 1 (right)
    float clipPan = 0.0f;     // the clip's own balance, applied with the track's
    AudioChannelMode channels = AudioChannelMode::Stereo; // clip channel routing
    int trackIndex = 0;
    bool preservePitch = false; // time-stretch instead of varispeed when retimed
    ClipEnvelope envelope;
    SegmentCrossfade crossIn;   // fading in from the previous clip (audio transition)
    SegmentCrossfade crossOut;  // fading out into the next clip

    // Source time `t` seconds into this segment.
    double sourceAt(double t) const { return envelope.map.sourceAt(clipOffset + t); }
    // Total gain (track x clip automation x crossfades) `t` seconds into this segment.
    double gainAt(double t) const {
        const double local = clipOffset + t;
        double gain = trackGain * envelope.gain(local);
        if (crossIn.active()) gain *= AudioTransitions::incoming(crossIn.curve, (local - crossIn.start) / crossIn.length);
        if (crossOut.active()) gain *= AudioTransitions::outgoing(crossOut.curve, (local - crossOut.start) / crossOut.length);
        return gain;
    }
    // Source time at the start of the segment.
    double sourceStart() const { return sourceAt(0.0); }
    // True when the clip plays its footage at normal speed, forwards.
    bool normalSpeed() const { return envelope.map.identity(); }

    bool operator==(const AudioTimelineSegment&) const = default;
};

// The effect chains of the mix: one per track index (on that track's sum)
// and the master's (on the sum of all tracks, before the master fader).
struct AudioBusConfig {
    std::vector<std::vector<AudioEffect>> trackEffects;
    std::vector<AudioEffect> masterEffects;
    bool operator==(const AudioBusConfig&) const = default;
};

namespace AudioTimeline {

// The bus configuration of a project's tracks and master.
AudioBusConfig buses(const std::vector<TimelineTrack>& tracks, const std::vector<AudioEffect>& masterEffects);

// The audible clips of a project, shared by preview playback and export so
// both hear the same mix:
//  * projects with dedicated Audio tracks: every clip on an Audio track
//    (video tracks are silent; their sound lives on the linked audio clip);
//  * older projects without Audio tracks: clips on visible Video tracks.
// Muted tracks are skipped. When any such track is soloed, only soloed tracks
// are heard (a muted soloed track stays silent). Clips with no duration or
// static zero volume (and no keys) are skipped. Ordered by timelineStart.
// Audio transitions on audio tracks become crossfades; `mediaDurations`
// (media id -> seconds, when known) keeps their pre- and post-roll inside
// the media.
std::vector<AudioTimelineSegment> build(const std::vector<TimelineTrack>& tracks,
                                        const std::map<std::string, double>& mediaDurations = {});

// Segments clipped to [start, start + duration), with timelineStart made
// relative to `start` (export ranges).
std::vector<AudioTimelineSegment> clipToRange(const std::vector<AudioTimelineSegment>& segments,
                                              double start, double duration);

} // namespace AudioTimeline

#endif
