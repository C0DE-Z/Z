// Audio tests, measured on the rendered signal:
//  * segment building shared by playback and export (tracks, mute, solo,
//    track volume, clip automation), save/load;
//  * streaming decode with resampling and channel conversion, sample-accurate
//    seeking;
//  * the mixer: overlaps, gaps, clip gain in dB, fades (linear and equal
//    power, endpoints), gain keyframes, split/trim invariance, track and
//    master gain, mute/solo, meters;
//  * speed: varispeed pitch and duration, ramps (exact time map), reverse,
//    pitch-preserving time-stretch (pitch, level, anchoring, CPU cost);
//  * preview and export render identical samples;
//  * when an output device exists: the real-time path (start gate, de-click,
//    seek, master gain, meters, clock drift) checked through a capture tap of
//    exactly what is handed to the device.
#include "core/audiotimeline.h"
#include "core/project.h"
#include "core/timelineedit.h"
#include "engine/audioengine.h"
#include "engine/audiofx.h"
#include "engine/audiosource.h"
#include "engine/audiovoice.h"
#include "engine/loudness.h"
#include "core/autoduck.h"
#include "core/silence.h"
#include "engine/waveformcache.h"
#include <QCoreApplication>
#include <QDir>
#include <QTemporaryDir>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace {

int failures = 0;
constexpr double kPi = 3.14159265358979323846;

void check(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    } else {
        std::printf("ok:   %s\n", what);
    }
}

template <typename T>
void put(std::ofstream& out, T value) {
    out.write(reinterpret_cast<const char*>(&value), sizeof(T));
}

// 32-bit float PCM WAV (exact values survive decoding).
void writeWav(const std::string& path, int rate, int channels, int frames,
              const std::function<float(int frame, int channel)>& sample) {
    std::ofstream out(path, std::ios::binary);
    const uint32_t dataBytes = static_cast<uint32_t>(frames) * channels * 4;
    out.write("RIFF", 4);
    put<uint32_t>(out, 36 + dataBytes);
    out.write("WAVEfmt ", 8);
    put<uint32_t>(out, 16);
    put<uint16_t>(out, 3); // IEEE float
    put<uint16_t>(out, static_cast<uint16_t>(channels));
    put<uint32_t>(out, static_cast<uint32_t>(rate));
    put<uint32_t>(out, static_cast<uint32_t>(rate * channels * 4));
    put<uint16_t>(out, static_cast<uint16_t>(channels * 4));
    put<uint16_t>(out, 32);
    out.write("data", 4);
    put<uint32_t>(out, dataBytes);
    for (int f = 0; f < frames; ++f) {
        for (int c = 0; c < channels; ++c) put<float>(out, sample(f, c));
    }
}

ProjectClip makeClip(const std::string& id, const std::string& file, double start, double sourceStart, double duration) {
    ProjectClip clip;
    clip.id = id;
    clip.mediaId = id;
    clip.filePath = file;
    clip.timelineStart = start;
    clip.sourceStart = sourceStart;
    clip.sourceDuration = duration;
    return clip;
}

AudioTimelineSegment segment(const std::string& id, const std::string& file, double start, double sourceStart,
                             double duration, float gain = 1.0f) {
    AudioTimelineSegment s;
    s.clipId = id;
    s.mediaId = id;
    s.filePath = file;
    s.timelineStart = start;
    s.duration = duration;
    s.trackGain = gain;
    s.envelope.map = ClipTimeMap(sourceStart, duration, ClipSpeed{});
    return s;
}

// Segments of a set of audio tracks, exactly as playback and export build them.
std::vector<AudioTimelineSegment> segmentsOf(const std::vector<TimelineTrack>& tracks) {
    return AudioTimeline::build(tracks);
}

TimelineTrack audioTrack(std::vector<ProjectClip> clips) {
    TimelineTrack track;
    track.id = 1;
    track.type = TimelineTrackType::Audio;
    track.clips = std::move(clips);
    return track;
}

std::vector<float> render(const std::vector<AudioTimelineSegment>& segments, double start, double seconds,
                          float master = 1.0f, int rate = 48000) {
    std::vector<float> out;
    AudioEngine::renderOffline(segments, rate, start, static_cast<int>(std::llround(seconds * rate)), out, master);
    return out;
}

float at(const std::vector<float>& stereo, int rate, double seconds, int channel) {
    const size_t frame = static_cast<size_t>(std::llround(seconds * rate));
    return stereo[frame * 2 + static_cast<size_t>(channel)];
}

double rms(const std::vector<float>& stereo, int rate, double from, double to, int channel = 0) {
    const size_t a = static_cast<size_t>(from * rate);
    const size_t b = std::min(stereo.size() / 2, static_cast<size_t>(to * rate));
    double sum = 0.0;
    for (size_t i = a; i < b; ++i) sum += static_cast<double>(stereo[i * 2 + channel]) * stereo[i * 2 + channel];
    return b > a ? std::sqrt(sum / static_cast<double>(b - a)) : 0.0;
}

// Frequency of a tone from its rising zero crossings (interpolated).
double toneFrequency(const std::vector<float>& stereo, int rate, double from, double to, int channel = 0) {
    const size_t a = static_cast<size_t>(from * rate);
    const size_t b = std::min(stereo.size() / 2, static_cast<size_t>(to * rate));
    double first = -1.0;
    double last = -1.0;
    int crossings = 0;
    for (size_t i = a + 1; i < b; ++i) {
        const double x0 = stereo[(i - 1) * 2 + channel];
        const double x1 = stereo[i * 2 + channel];
        if (x0 < 0.0 && x1 >= 0.0) {
            const double t = (static_cast<double>(i - 1) + x0 / (x0 - x1)) / rate;
            if (first < 0.0) first = t;
            last = t;
            ++crossings;
        }
    }
    return crossings > 1 ? (crossings - 1) / (last - first) : 0.0;
}

double maxAbsDiff(const std::vector<float>& a, const std::vector<float>& b, size_t from = 0) {
    double worst = 0.0;
    for (size_t i = from; i < std::min(a.size(), b.size()); ++i) {
        worst = std::max(worst, std::abs(static_cast<double>(a[i]) - b[i]));
    }
    return worst;
}

void testTimelineBuild() {
    std::vector<TimelineTrack> tracks(3);
    tracks[0].type = TimelineTrackType::Video;
    tracks[0].clips.push_back(makeClip("v", "a.mp4", 0, 0, 5));
    tracks[1].type = TimelineTrackType::Audio;
    tracks[1].clips.push_back(makeClip("a1", "a.mp4", 2, 1, 3));
    tracks[1].clips.push_back(makeClip("a0", "b.wav", 0, 0, 1));
    tracks[2].type = TimelineTrackType::Audio;
    tracks[2].clips.push_back(makeClip("m", "c.wav", 0, 0, 4));

    auto segments = AudioTimeline::build(tracks);
    check(segments.size() == 3, "dedicated audio tracks: only audio-track clips are audible");
    check(segments.front().clipId == "a0" || segments.front().clipId == "m", "segments ordered by timeline start");

    tracks[2].muted = true;
    segments = AudioTimeline::build(tracks);
    check(segments.size() == 2, "muted track contributes nothing");

    tracks[1].clips[0].volume = 0.5;
    tracks[1].clips[1].volume = 0.0;
    segments = AudioTimeline::build(tracks);
    check(segments.size() == 1 && std::abs(segments[0].gainAt(1.0) - 0.5) < 1e-9,
          "clip volume becomes the envelope level; zero volume without keys is skipped");
    tracks[1].clips[1].gainKeys = {{0.0, -6.0, false}};
    segments = AudioTimeline::build(tracks);
    check(segments.size() == 2, "zero static volume with gain keys stays audible (keys drive the level)");
    tracks[1].clips[1].gainKeys.clear();
    tracks[1].volume = 0.5;
    tracks[1].clips[0].fadeIn = 0.7;
    segments = AudioTimeline::build(tracks);
    check(segments.size() == 1 && std::abs(segments[0].gainAt(1.5) - 0.25) < 1e-9 &&
          std::abs(segments[0].envelope.fadeIn.length - 0.7) < 1e-9 && segments[0].gainAt(0.0) == 0.0,
          "track volume multiplies clip volume; fades are part of the envelope");

    // Solo: only soloed tracks are heard; mute still wins on a soloed track.
    tracks[2].muted = false;
    tracks[2].solo = true;
    segments = AudioTimeline::build(tracks);
    check(segments.size() == 1 && segments[0].clipId == "m", "solo: only the soloed track is heard");
    tracks[2].muted = true;
    segments = AudioTimeline::build(tracks);
    check(segments.empty(), "a muted soloed track stays silent and still silences the others");
    tracks[2].muted = false;
    tracks[2].solo = false;

    // A disabled clip (Clip > Enable off) is silent; the others still play.
    tracks[2].clips[0].enabled = false;
    segments = AudioTimeline::build(tracks);
    check(std::none_of(segments.begin(), segments.end(), [](const AudioTimelineSegment& s) { return s.clipId == "m"; }) &&
          !segments.empty(), "a disabled clip is not heard");
    tracks[2].clips[0].enabled = true;

    std::vector<TimelineTrack> legacy(2);
    legacy[0].clips.push_back(makeClip("x", "x.mp4", 0, 0, 2));
    legacy[1].clips.push_back(makeClip("y", "y.mp4", 1, 0, 2));
    legacy[1].hidden = true;
    segments = AudioTimeline::build(legacy);
    check(segments.size() == 1 && segments[0].clipId == "x", "legacy projects: visible video clips carry audio");

    auto ranged = AudioTimeline::clipToRange({segment("r", "r.wav", 1.0, 0.5, 3.0)}, 2.0, 1.0);
    check(ranged.size() == 1 && std::abs(ranged[0].timelineStart) < 1e-9 && std::abs(ranged[0].sourceStart() - 1.5) < 1e-9 &&
          std::abs(ranged[0].duration - 1.0) < 1e-9, "clipToRange trims and rebases segments");

    // Project round trip keeps the whole audio state.
    tracks[1].solo = true;
    tracks[1].height = 120;
    tracks[1].clips[0].fadeInShape = FadeShape::EqualPower;
    tracks[1].clips[0].gainKeys = {{1.5, -3.0, true}, {2.5, -9.0, false}};
    tracks[1].clips[0].speed.speed = 1.5;
    tracks[1].clips[0].preservePitch = true;
    Project::instance().clear();
    Project::instance().getTracks() = tracks;
    Project::instance().setMasterVolume(0.8);
    Project::instance().fromJson(Project::instance().toJson());
    const auto& loaded = Project::instance().getTracks();
    const ProjectClip& clip = loaded[1].clips[0];
    check(loaded[2].muted == tracks[2].muted && std::abs(clip.volume - 0.5) < 1e-9 && std::abs(loaded[1].volume - 0.5) < 1e-9 &&
          std::abs(clip.fadeIn - 0.7) < 1e-9 && clip.fadeInShape == FadeShape::EqualPower && clip.gainKeys.size() == 2 &&
          clip.gainKeys[0].smooth && std::abs(clip.gainKeys[1].gainDb + 9.0) < 1e-9 && std::abs(clip.speed.speed - 1.5) < 1e-9 &&
          clip.preservePitch && loaded[1].solo && loaded[1].height == 120 &&
          std::abs(Project::instance().getMasterVolume() - 0.8) < 1e-9,
          "volume, fades and shapes, gain keys, speed, pitch mode, solo, height and master survive save/load");
    Project::instance().clear();
}

void testReader(const std::string& dir) {
    const std::string mono22 = dir + "/mono22050.wav";
    writeWav(mono22, 22050, 1, 22050, [](int, int) { return 0.1f; });
    AudioSourceReader reader;
    check(reader.open(mono22, 48000), "open 22.05 kHz mono WAV");
    check(reader.sourceSampleRate() == 22050 && reader.sourceChannels() == 1, "source format detected");
    std::vector<float> buffer(48000 * 2);
    const int decoded = reader.read(buffer.data(), 48000);
    check(decoded > 47000, "resampled to 48 kHz (frame count)");
    // libswresample's mono->stereo upmix uses the -3 dB centre level.
    check(std::abs(buffer[24000 * 2] - 0.0707f) < 0.005f && std::abs(buffer[24000 * 2 + 1] - buffer[24000 * 2]) < 1e-6f,
          "mono upmixed equally to both channels (-3 dB centre)");
    std::vector<float> tail(1000 * 2, 1.0f);
    reader.read(tail.data(), 1000);
    check(std::abs(tail[1998]) < 1e-6f, "silence after the end of the stream");

    AudioSourceReader bad;
    check(!bad.open(dir + "/missing.wav", 48000), "missing file is reported, not crashed");

    // Sample-accurate seek on a ramp (value = frame / N).
    const int n = 96000;
    const std::string ramp = dir + "/ramp48k.wav";
    writeWav(ramp, 48000, 2, n, [n](int frame, int channel) { return (channel == 0 ? 1.0f : -1.0f) * frame / static_cast<float>(n); });
    AudioSourceReader rampReader;
    check(rampReader.open(ramp, 48000), "open 48 kHz stereo ramp");
    rampReader.seek(1.25);
    float frame[2];
    rampReader.read(frame, 1);
    const float expected = 60000.0f / n;
    check(std::abs(frame[0] - expected) < 1.5f / n && std::abs(frame[1] + expected) < 1.5f / n, "seek is sample accurate");
    check(rampReader.positionFrames() == 60001, "reader position tracks reads");
}

void testMixer(const std::string& dir) {
    const std::string a = dir + "/a48.wav";
    const std::string b = dir + "/b22.wav";
    writeWav(a, 48000, 2, 48000, [](int, int channel) { return channel == 0 ? 0.2f : -0.2f; });
    writeWav(b, 22050, 1, 22050, [](int, int) { return 0.1f; });
    const int rate = 48000;
    auto out = render({segment("a", a, 0.0, 0.0, 1.0), segment("b", b, 0.5, 0.0, 1.0, 2.0f)}, 0.0, 2.0);
    check(std::abs(at(out, rate, 0.25, 0) - 0.2f) < 0.01f && std::abs(at(out, rate, 0.25, 1) + 0.2f) < 0.01f, "single clip plays");
    const float monoLevel = 0.1f * 0.70710678f * 2.0f; // gain 2 on an upmixed mono 0.1
    check(std::abs(at(out, rate, 0.75, 0) - (0.2f + monoLevel)) < 0.01f && std::abs(at(out, rate, 0.75, 1) - (-0.2f + monoLevel)) < 0.01f,
          "overlapping clips are summed with gain");
    check(std::abs(at(out, rate, 1.25, 0) - monoLevel) < 0.01f, "second clip continues after the first ends");
    check(std::abs(at(out, rate, 1.75, 0)) < 1e-6f, "gap after the last clip is silent");

    // Trim: sourceStart is honoured, sample accurately, from any timeline start.
    const std::string ramp = dir + "/ramp48k.wav";
    out = render({segment("r", ramp, 1.0, 0.5, 1.0)}, 0.9, 0.5);
    check(std::abs(at(out, rate, 0.05, 0)) < 1e-6f, "silence before a clip starts");
    const float expected = (0.5f * rate + 0.1f * rate) / 96000.0f; // timeline 1.0 -> source 0.5
    check(std::abs(at(out, rate, 0.2, 0) - expected) < 2.0f / 96000.0f, "trimmed clip lands at the right source sample");

    // Starting mid-clip (seek) gives the same samples as playing through.
    const auto through = render({segment("r", ramp, 0.0, 0.0, 2.0)}, 0.0, 2.0);
    const auto seeked = render({segment("r", ramp, 0.0, 0.0, 2.0)}, 1.3, 0.25);
    check(std::abs(seeked[0] - through[static_cast<size_t>(1.3 * rate) * 2]) < 1e-6f, "seeking matches continuous playback");
}

// Gain, fades and keyframes on a constant (DC) source: every output sample
// must equal 0.5 x the envelope the timeline draws (ClipEnvelope::gain).
void testGainAndFades(const std::string& dir) {
    const int rate = 48000;
    const std::string dc = dir + "/dc.wav";
    writeWav(dc, rate, 2, rate * 4, [](int, int) { return 0.5f; });
    const auto envelopeError = [&](const ProjectClip& clip, double trackGain = 1.0) {
        const auto segments = segmentsOf({audioTrack({clip})});
        const auto out = render(segments, 0.0, clip.timelineStart + clip.sourceDuration);
        const ClipEnvelope env = clip.envelope();
        double worst = 0.0;
        for (size_t i = static_cast<size_t>(clip.timelineStart * rate); i < out.size() / 2; ++i) {
            const double local = static_cast<double>(i) / rate - clip.timelineStart;
            const double expected = 0.5 * trackGain * env.gain(local);
            worst = std::max(worst, std::abs(out[i * 2] - expected));
            worst = std::max(worst, std::abs(out[i * 2 + 1] - expected));
        }
        return worst;
    };

    ProjectClip clip = makeClip("g", dc, 0.0, 0.0, 2.0);
    clip.volume = ClipGain::dbToLinear(-6.0);
    {
        const auto out = render(segmentsOf({audioTrack({clip})}), 0.0, 2.0);
        const double ratio = rms(out, rate, 0.1, 1.9) / 0.5;
        std::printf("info: -6 dB clip gain -> ratio %.6f (%.3f dB)\n", ratio, 20.0 * std::log10(ratio));
        check(std::abs(20.0 * std::log10(ratio) + 6.0) < 0.01, "clip gain -6 dB measures -6.00 dB");
    }

    clip.volume = 1.0;
    clip.fadeIn = 0.5;
    clip.fadeOut = 0.25;
    {
        const auto out = render(segmentsOf({audioTrack({clip})}), 0.0, 2.0);
        check(std::abs(out[0]) < 1e-7f && std::abs(out[1]) < 1e-7f, "linear fade in starts from silence");
        check(std::abs(at(out, rate, 0.25, 0) - 0.25f) < 1e-4f, "linear fade in: half amplitude half-way");
        check(std::abs(at(out, rate, 0.5, 0) - 0.5f) < 1e-4f && std::abs(at(out, rate, 1.0, 0) - 0.5f) < 1e-6f,
              "configured level reached at the end of the fade in");
        check(std::abs(at(out, rate, 1.875, 0) - 0.25f) < 1e-4f, "linear fade out: half amplitude half-way");
        check(std::abs(out[out.size() - 2]) < 1e-4f, "fade out ends in silence at the clip end");
        check(envelopeError(clip) < 1e-4, "linear fades: every sample follows the drawn envelope");
    }
    clip.fadeInShape = FadeShape::EqualPower;
    clip.fadeOutShape = FadeShape::EqualPower;
    {
        const auto out = render(segmentsOf({audioTrack({clip})}), 0.0, 2.0);
        check(std::abs(at(out, rate, 0.25, 0) - 0.5f * 0.70710678f) < 1e-4f, "equal-power fade in: -3 dB half-way");
        check(std::abs(at(out, rate, 1.875, 0) - 0.5f * 0.70710678f) < 1e-4f, "equal-power fade out: -3 dB half-way");
        check(envelopeError(clip) < 1e-4, "equal-power fades: every sample follows the drawn envelope");
    }

    // Keyframes (dB, pinned to source time) under the fades.
    clip.fadeInShape = FadeShape::Linear;
    clip.gainKeys = {{0.5, -12.0, false}, {1.5, 0.0, true}, {1.75, -6.0, false}};
    {
        const auto out = render(segmentsOf({audioTrack({clip})}), 0.0, 2.0);
        const double midDb = 20.0 * std::log10(at(out, rate, 1.0, 0) / 0.5);
        std::printf("info: keys -12 dB -> 0 dB (eased), midpoint %.3f dB\n", midDb);
        check(std::abs(midDb + 6.0) < 0.01, "eased dB interpolation: midpoint at -6 dB (S-curve is symmetric)");
        check(std::abs(20.0 * std::log10(at(out, rate, 0.4, 0) / (0.5 * 0.8)) + 12.0) < 0.01,
              "level holds at the first key before it (and multiplies with the fade)");
        check(envelopeError(clip) < 1e-4, "keyframes x fades: every sample follows the drawn envelope");
    }
    // Track volume and master gain apply on top.
    {
        auto track = audioTrack({clip});
        track.volume = 0.5;
        check(envelopeError(clip, 1.0) < 1e-4, "envelope reference");
        const auto out = render(segmentsOf({track}), 0.0, 2.0, 0.5f);
        const auto unity = render(segmentsOf({audioTrack({clip})}), 0.0, 2.0);
        double worst = 0.0;
        for (size_t i = 0; i < out.size(); ++i) worst = std::max(worst, std::abs(out[i] - 0.25 * unity[i]));
        check(worst < 1e-6, "track volume 0.5 x master 0.5 = exactly 0.25 of the clip signal");
    }
}

// Splits and trims must not change what is heard (split) or cause jumps (trim).
void testSplitAndTrim(const std::string& dir) {
    const int rate = 48000;
    const std::string ramp = dir + "/ramp4s.wav";
    const int n = rate * 6;
    writeWav(ramp, rate, 2, n, [n](int frame, int channel) {
        const float r = frame / static_cast<float>(n);
        return channel == 0 ? r : 0.3f * std::sin(2.0f * 3.14159265f * 220.0f * frame / 48000.0f);
    });
    for (int variant = 0; variant < 3; ++variant) {
        ProjectClip clip = makeClip("s", ramp, 0.5, 0.25, 3.0);
        clip.fadeIn = 0.8;
        clip.fadeInShape = FadeShape::EqualPower;
        clip.fadeOut = 1.0;
        clip.gainKeys = {{0.5, -3.0, false}, {1.6, -9.0, true}, {2.8, 0.0, false}};
        const char* label = "1x";
        if (variant == 1) {
            clip.speed.speed = 1.5; // varispeed
            label = "1.5x varispeed";
        } else if (variant == 2) {
            clip.speed.points = {{0.6, 0.5}, {2.0, 2.0}}; // ramp
            clip.speed.reverse = true;
            label = "reversed ramp";
        }
        std::vector<TimelineTrack> tracks = {audioTrack({clip})};
        const double end = clip.timelineStart + clip.sourceDuration;
        const auto before = render(segmentsOf(tracks), 0.0, end + 0.1);
        // Cuts on 16-frame boundaries (inside the fade in, mid-clip, inside the fade out).
        check(splitLinkedClips(tracks, "s", 1.0) && tracks[0].clips.size() == 2, "split inside the fade in");
        check(splitLinkedClips(tracks, tracks[0].clips[1].id, 2.0) && tracks[0].clips.size() == 3, "split mid-clip");
        check(splitLinkedClips(tracks, tracks[0].clips[2].id, 3.0) && tracks[0].clips.size() == 4, "split inside the fade out");
        const auto after = render(segmentsOf(tracks), 0.0, end + 0.1);
        const double worst = maxAbsDiff(before, after);
        std::printf("info: split %s: max sample difference %.2e\n", label, worst);
        check(worst < 1e-5, variant == 0 ? "split 1x: audible result unchanged (fades, keys continue across cuts)"
                                         : (variant == 1 ? "split 1.5x varispeed: audible result unchanged"
                                                         : "split reversed speed ramp: audible result unchanged"));
    }

    // Trim the start by 0.4 s: the fade in follows the new edge (no jump) and
    // the keys stay on the same footage.
    ProjectClip clip = makeClip("t", ramp, 0.0, 0.25, 3.0);
    clip.fadeIn = 0.2;
    clip.gainKeys = {{1.0, -6.0, false}, {2.0, -12.0, false}};
    std::vector<TimelineTrack> tracks = {audioTrack({clip})};
    const auto untrimmed = render(segmentsOf(tracks), 0.0, 3.0);
    const TimelineEdit::ClipIdSet ids = {"t"};
    const auto trim = TimelineEdit::trimClips(tracks, ids, TimelineEdit::TrimEdge::Left, 0.4,
                                              [](const ProjectClip&) { return 6.0; }, 0.05);
    check(trim.ok && std::abs(tracks[0].clips[0].timelineStart - 0.4) < 1e-9 && std::abs(tracks[0].clips[0].sourceStart - 0.65) < 1e-9,
          "start trim moves the in-point with the edge");
    const auto trimmed = render(segmentsOf(tracks), 0.0, 3.0);
    check(std::abs(at(trimmed, rate, 0.4, 0)) < 1e-6f, "trimmed clip still fades in from silence (no jump)");
    // Same footage, same level once past the fade: source 1.5 s plays at 1.25 s in both.
    check(std::abs(at(trimmed, rate, 1.25, 0) - at(untrimmed, rate, 1.25, 0)) < 1e-6f, "keys stay pinned to the footage through a trim");
}

void testSoloMuteMasterMeters(const std::string& dir) {
    const int rate = 48000;
    const float levels[3] = {0.1f, 0.2f, 0.4f};
    std::vector<TimelineTrack> tracks;
    for (int t = 0; t < 3; ++t) {
        const std::string file = dir + "/level" + std::to_string(t) + ".wav";
        writeWav(file, rate, 2, rate, [&](int, int) { return levels[t]; });
        TimelineTrack track = audioTrack({makeClip("c" + std::to_string(t), file, 0.0, 0.0, 1.0)});
        track.id = t + 1;
        tracks.push_back(track);
    }
    const auto level = [&](const std::vector<TimelineTrack>& state, float master = 1.0f) {
        return at(render(segmentsOf(state), 0.0, 1.0, master), rate, 0.5, 0);
    };
    check(std::abs(level(tracks) - 0.7f) < 1e-6f, "three tracks mix (0.1 + 0.2 + 0.4)");
    auto state = tracks;
    state[1].muted = true;
    check(std::abs(level(state) - 0.5f) < 1e-6f, "muted track drops out of the mix");
    state = tracks;
    state[0].solo = true;
    check(std::abs(level(state) - 0.1f) < 1e-6f, "solo isolates a track");
    state[2].solo = true;
    check(std::abs(level(state) - 0.5f) < 1e-6f, "two soloed tracks are both heard");
    state = tracks;
    state[2].volume = 0.25;
    check(std::abs(level(state, 0.5f) - 0.5f * (0.1f + 0.2f + 0.1f)) < 1e-6f, "track volume and master gain");

    // Meters: per-track peaks before the master gain, master after; clipping.
    AudioMixer mixer(rate);
    std::vector<float> block(512 * 2);
    MixMeters meters;
    const auto segments = segmentsOf(tracks);
    mixer.render(segments, 1000, 512, 0.5f, block.data(), &meters);
    check(std::abs(meters.track[0] - 0.1f) < 1e-6f && std::abs(meters.track[1] - 0.2f) < 1e-6f &&
          std::abs(meters.track[2] - 0.4f) < 1e-6f, "track meters read each track's own peak");
    check(std::abs(meters.master[0] - 0.35f) < 1e-6f && std::abs(meters.master[1] - 0.35f) < 1e-6f && !meters.clipped,
          "master meter reads the post-master mix");
    mixer.render(segments, 1000, 512, 1.5f, block.data(), &meters);
    check(meters.clipped && meters.master[0] > 1.0f, "master clipping is flagged at full scale");
}

// Track pan (Premiere's balance): the far side is turned down linearly, the
// near side stays at unity, centre is unchanged. Applied by the shared mixer,
// so playback and export pan identically; saved with the project.
void testTrackPan(const std::string& dir) {
    const int rate = 48000;
    const std::string file = dir + "/pan.wav";
    writeWav(file, rate, 2, rate, [](int, int channel) { return channel == 0 ? 0.4f : 0.2f; });
    std::vector<TimelineTrack> tracks{audioTrack({makeClip("p", file, 0.0, 0.0, 1.0)})};
    const auto levels = [&](double pan) {
        tracks[0].pan = pan;
        const auto out = render(segmentsOf(tracks), 0.0, 1.0);
        return std::pair<float, float>(at(out, rate, 0.5, 0), at(out, rate, 0.5, 1));
    };
    auto [l, r] = levels(0.0);
    check(std::abs(l - 0.4f) < 1e-6f && std::abs(r - 0.2f) < 1e-6f, "pan centre leaves both channels unchanged");
    std::tie(l, r) = levels(-1.0);
    check(std::abs(l - 0.4f) < 1e-6f && std::abs(r) < 1e-7f, "pan hard left silences the right channel only");
    std::tie(l, r) = levels(0.5);
    check(std::abs(l - 0.2f) < 1e-6f && std::abs(r - 0.2f) < 1e-6f, "pan R50 halves the left channel, right stays at unity");
    std::tie(l, r) = levels(1.0);
    check(std::abs(l) < 1e-7f && std::abs(r - 0.2f) < 1e-6f, "pan hard right silences the left channel only");

    // Two tracks panned apart, with track volume on top of pan.
    tracks[0].pan = -1.0;
    TimelineTrack second = audioTrack({makeClip("q", file, 0.0, 0.0, 1.0)});
    second.id = 2;
    second.pan = 1.0;
    second.volume = 0.5;
    tracks.push_back(second);
    const auto mixed = render(segmentsOf(tracks), 0.0, 1.0);
    check(std::abs(at(mixed, rate, 0.5, 0) - 0.4f) < 1e-6f && std::abs(at(mixed, rate, 0.5, 1) - 0.1f) < 1e-6f,
          "two tracks panned apart: each side carries only its own track (x track volume)");

    Project::instance().clear();
    Project::instance().getTracks() = tracks;
    Project::instance().fromJson(Project::instance().toJson());
    const auto& loaded = Project::instance().getTracks();
    check(loaded.size() == 2 && std::abs(loaded[0].pan + 1.0) < 1e-12 && std::abs(loaded[1].pan - 1.0) < 1e-12,
          "track pan survives save/load");
    Project::instance().clear();
}

// Loudness after ITU-R BS.1770-4 / EBU R128, checked against the reference
// cases of EBU Tech 3341 (loudness, gating) and Tech 3342 (loudness range).
void testLoudness(const std::string& dir) {
    const auto sine = [](Loudness::Meter& meter, double seconds, double dbfs, bool left = true, bool right = true,
                         double frequency = 1000.0) {
        const int rate = meter.sampleRate();
        const double amplitude = std::pow(10.0, dbfs / 20.0);
        const int frames = static_cast<int>(std::lround(seconds * rate));
        std::vector<float> buffer(static_cast<size_t>(frames) * 2);
        for (int f = 0; f < frames; ++f) {
            const float s = static_cast<float>(amplitude * std::sin(2.0 * kPi * frequency * f / rate));
            buffer[static_cast<size_t>(f) * 2] = left ? s : 0.0f;
            buffer[static_cast<size_t>(f) * 2 + 1] = right ? s : 0.0f;
        }
        meter.add(buffer.data(), frames);
    };
    const auto near = [](double value, double expected, double tolerance) {
        return std::isfinite(value) && std::abs(value - expected) <= tolerance;
    };
    {
        Loudness::Meter meter(48000);
        sine(meter, 10.0, 0.0, true, false, 997.0);
        std::printf("      997 Hz 0 dBFS left only: %.3f LUFS\n", meter.integrated());
        check(near(meter.integrated(), -3.01, 0.05), "BS.1770: a 0 dBFS 997 Hz sine in one channel reads -3.01 LKFS");
    }
    {
        Loudness::Meter meter(48000);
        sine(meter, 20.0, -23.0);
        check(near(meter.integrated(), -23.0, 0.1) && near(meter.momentary(), -23.0, 0.1) &&
                  near(meter.shortTerm(), -23.0, 0.1) && near(meter.maxShortTerm(), -23.0, 0.1),
              "EBU 3341 case 1: stereo 1 kHz at -23 dBFS reads -23.0 LUFS (integrated, momentary, short-term)");
    }
    {
        Loudness::Meter meter(48000);
        sine(meter, 20.0, -33.0);
        check(near(meter.integrated(), -33.0, 0.1), "EBU 3341 case 2: -33 dBFS reads -33.0 LUFS");
    }
    {
        Loudness::Meter meter(48000);
        sine(meter, 10.0, -36.0);
        sine(meter, 60.0, -23.0);
        sine(meter, 10.0, -36.0);
        check(near(meter.integrated(), -23.0, 0.1), "EBU 3341 case 3: the relative gate ignores the quiet -36 dBFS parts");
    }
    {
        Loudness::Meter meter(48000);
        sine(meter, 10.0, -72.0);
        sine(meter, 10.0, -36.0);
        sine(meter, 60.0, -23.0);
        sine(meter, 10.0, -36.0);
        sine(meter, 10.0, -72.0);
        std::printf("      EBU 3341 case 4: %.3f LUFS\n", meter.integrated());
        check(near(meter.integrated(), -23.0, 0.1), "EBU 3341 case 4: absolute and relative gates");
    }
    for (int rate : {44100, 96000}) {
        Loudness::Meter meter(rate);
        sine(meter, 20.0, -23.0);
        std::printf("      %d Hz: %.3f LUFS\n", rate, meter.integrated());
        check(near(meter.integrated(), -23.0, 0.1), "K-weighting derived for other sample rates (44.1 / 96 kHz)");
    }
    const auto range = [&](std::initializer_list<double> levels) {
        Loudness::Meter meter(48000);
        for (double level : levels) sine(meter, 20.0, level);
        return meter.loudnessRange();
    };
    const double lra1 = range({-20.0, -30.0});
    const double lra2 = range({-20.0, -15.0});
    const double lra3 = range({-40.0, -20.0});
    const double lra4 = range({-50.0, -35.0, -20.0, -35.0, -50.0});
    std::printf("      LRA: %.2f, %.2f, %.2f, %.2f LU\n", lra1, lra2, lra3, lra4);
    check(near(lra1, 10.0, 1.0) && near(lra2, 5.0, 1.0) && near(lra3, 20.0, 1.0) && near(lra4, 15.0, 1.0),
          "EBU 3342 cases 1-4: loudness range 10, 5, 20 and 15 LU");
    {
        Loudness::Meter meter(48000);
        std::vector<float> silence(48000 * 2, 0.0f);
        meter.add(silence.data(), 48000);
        check(!std::isfinite(meter.integrated()) && !std::isfinite(meter.samplePeakDb()) && meter.loudnessRange() == 0.0,
              "silence has no loudness (-inf), no peak and no range");
    }

    // Measured through the shared mixer (track gain, pan, master gain).
    const int rate = 48000;
    const std::string file = dir + "/loudness.wav";
    writeWav(file, rate, 2, rate * 5, [&](int frame, int) {
        return static_cast<float>(0.1 * std::sin(2.0 * kPi * 1000.0 * frame / rate));
    });
    std::vector<TimelineTrack> tracks{audioTrack({makeClip("l", file, 0.0, 0.0, 5.0)})};
    Loudness::Result result = Loudness::measure(AudioTimeline::build(tracks), 0.0, 5.0, 1.0f);
    std::printf("      mixer: %.3f LUFS, peak %.2f dBFS\n", result.integrated, result.samplePeakDb);
    check(result.ok && near(result.integrated, -20.0, 0.1) && near(result.samplePeakDb, -20.0, 0.05),
          "a -20 dBFS stereo tone measured through the mixer reads -20.0 LUFS, sample peak -20 dBFS");
    result = Loudness::measure(AudioTimeline::build(tracks), 0.0, 5.0, 0.5f);
    check(result.ok && near(result.integrated, -26.02, 0.1), "master gain 0.5 lowers the loudness by 6.02 LU");
    tracks[0].pan = -1.0;
    result = Loudness::measure(AudioTimeline::build(tracks), 0.0, 5.0, 1.0f);
    check(result.ok && near(result.integrated, -23.01, 0.1), "panned hard left (one channel) reads 3.01 LU lower");
    int calls = 0;
    result = Loudness::measure(AudioTimeline::build(tracks), 0.0, 5.0, 1.0f, [&calls](double) { return ++calls < 3; });
    check(result.cancelled && !result.ok && calls == 3, "measuring can be cancelled");
}

// Audio transitions (crossfades): the outgoing clip plays into its tail
// handle while it fades out, the incoming one starts early from its head
// handle; exact gains on constant signals. Without a handle the fade on that
// side is shortened to end at the media, so nothing stops abruptly.
void testCrossfades(const std::string& dir) {
    const int rate = 48000;
    const std::string fileA = dir + "/xfade_a.wav";
    const std::string fileB = dir + "/xfade_b.wav";
    writeWav(fileA, rate, 2, rate * 4, [](int, int) { return 0.4f; });
    writeWav(fileB, rate, 2, rate * 4, [](int, int) { return 0.2f; });
    const auto makeTrack = [&](double bSourceStart, const std::string& id) {
        TimelineTrack track = audioTrack({makeClip("a", fileA, 0.0, 1.0, 1.0), makeClip("b", fileB, 1.0, bSourceStart, 1.0)});
        ProjectTransition transition;
        transition.id = "x";
        transition.pluginId = id;
        transition.leftClipId = "a";
        transition.rightClipId = "b";
        transition.duration = 0.5;
        transition.cutTime = 1.0;
        track.transitions.push_back(transition);
        return track;
    };
    const std::map<std::string, double> durations{{"a", 4.0}, {"b", 4.0}};
    const auto level = [&](const std::vector<TimelineTrack>& tracks, double t, const std::map<std::string, double>& known) {
        return at(render(AudioTimeline::build(tracks, known), 0.0, 2.0), rate, t, 0);
    };
    const auto near = [](double value, double expected) { return std::abs(value - expected) < 2e-4; };

    std::vector<TimelineTrack> tracks{makeTrack(1.0, "audio_constant_gain")};
    const auto segments = AudioTimeline::build(tracks, durations);
    check(segments.size() == 2 && std::abs(segments[0].duration - 1.25) < 1e-9 && std::abs(segments[1].timelineStart - 0.75) < 1e-9 &&
              std::abs(segments[1].clipOffset + 0.25) < 1e-9 && segments[0].crossOut.active() && segments[1].crossIn.active(),
          "a crossfade extends both clips into their handles (0.25 s each side of the cut)");
    check(near(level(tracks, 0.5, durations), 0.4) && near(level(tracks, 0.875, durations), 0.35) &&
              near(level(tracks, 1.0, durations), 0.3) && near(level(tracks, 1.125, durations), 0.25) &&
              near(level(tracks, 1.5, durations), 0.2),
          "Constant Gain: linear from 0.4 to 0.2 across the window (0.3 at the cut)");
    tracks = {makeTrack(1.0, "audio_constant_power")};
    const double quarter = 0.4 * std::cos(kPi / 8.0) + 0.2 * std::sin(kPi / 8.0);
    check(near(level(tracks, 1.0, durations), 0.6 * std::cos(kPi / 4.0)) && near(level(tracks, 0.875, durations), quarter),
          "Constant Power: cosine / sine gains (0.424 at the cut)");
    tracks = {makeTrack(1.0, "audio_exponential_fade")};
    const double half = (std::sqrt(0.001) - 0.001) / 0.999;
    check(near(level(tracks, 1.0, durations), 0.6 * half) && near(level(tracks, 0.75, durations), 0.4) &&
              near(level(tracks, 1.25, durations), 0.2),
          "Exponential Fade: 60 dB curves, full level at both ends of the window");

    // The incoming clip starts at its media start: no head handle. It fades
    // in after the cut over the window's second half; the outgoing clip
    // still crossfades through its tail.
    tracks = {makeTrack(0.0, "audio_constant_gain")};
    check(near(level(tracks, 0.875, durations), 0.4 * 0.75) && near(level(tracks, 1.125, durations), 0.4 * 0.25 + 0.2 * 0.5),
          "no head handle: the incoming fade is shortened to start at its media");
    // The outgoing clip ends at its media end: no tail handle (known length).
    std::map<std::string, double> shortA{{"a", 2.0}, {"b", 4.0}};
    tracks = {makeTrack(1.0, "audio_constant_gain")};
    check(near(level(tracks, 0.875, shortA), 0.4 * 0.5 + 0.2 * 0.25) && near(level(tracks, 1.1, shortA), 0.2 * 0.7),
          "no tail handle: the outgoing fade ends at its media end");
    check(near(level(tracks, 1.0, {}), 0.3), "unknown media length: the tail handle is assumed");

    // Mute and solo still apply; video transitions on audio tracks are ignored.
    tracks = {makeTrack(1.0, "audio_constant_gain")};
    tracks[0].transitions[0].pluginId = "cross_dissolve";
    check(near(level(tracks, 1.0, durations), 0.2) && near(level(tracks, 0.99, durations), 0.4),
          "a video transition id on an audio track is not a crossfade (hard cut)");

    // Saved with the project.
    tracks = {makeTrack(1.0, "audio_constant_power")};
    Project::instance().clear();
    Project::instance().getTracks() = tracks;
    Project::instance().fromJson(Project::instance().toJson());
    const auto& loaded = Project::instance().getTracks();
    check(loaded.size() == 1 && loaded[0].transitions.size() == 1 && loaded[0].transitions[0].pluginId == "audio_constant_power" &&
              std::abs(loaded[0].transitions[0].duration - 0.5) < 1e-9,
          "audio transitions survive save/load");
    Project::instance().clear();
}

// Track and master audio effects: frequency responses of the filters, the
// compressor's static curve, the limiter's ceiling, delay echoes and tails,
// bypass, block-size independence and save/load.
void testAudioEffects(const std::string& dir) {
    const int rate = 48000;
    const auto toneFile = [&](const std::string& name, double frequency, double amplitude, double seconds) {
        const std::string file = dir + "/" + name + ".wav";
        writeWav(file, rate, 2, static_cast<int>(seconds * rate), [&](int frame, int) {
            return static_cast<float>(amplitude * std::sin(2.0 * kPi * frequency * frame / rate));
        });
        return file;
    };
    const auto renderWith = [&](const std::string& file, double seconds, const std::vector<AudioEffect>& trackFx,
                                const std::vector<AudioEffect>& masterFx = {}) {
        std::vector<TimelineTrack> tracks{audioTrack({makeClip("fx", file, 0.0, 0.0, seconds)})};
        tracks[0].audioEffects = trackFx;
        const AudioBusConfig buses = AudioTimeline::buses(tracks, masterFx);
        std::vector<float> out;
        AudioEngine::renderOffline(AudioTimeline::build(tracks), rate, 0.0, static_cast<int>(seconds * rate), out, 1.0f, &buses);
        return out;
    };
    const auto gainDb = [&](const std::string& file, const std::vector<AudioEffect>& fx) {
        const auto dry = renderWith(file, 2.0, {});
        const auto wet = renderWith(file, 2.0, fx);
        return 20.0 * std::log10(rms(wet, rate, 0.5, 1.5) / rms(dry, rate, 0.5, 1.5));
    };
    const auto effect = [](const std::string& type, std::map<std::string, double> params) {
        AudioEffect e = AudioEffects::make(type);
        for (const auto& [key, value] : params) e.params[key] = value;
        return e;
    };
    const std::string low = toneFile("fx50", 50.0, 0.1, 2.0);
    const std::string mid = toneFile("fx1k", 1000.0, 0.1, 2.0);
    const std::string high = toneFile("fx8k", 8000.0, 0.1, 2.0);
    const std::string hundred = toneFile("fx100", 100.0, 0.1, 2.0);

    const double shelf = gainDb(low, {effect("eq", {{"lowFreq", 200.0}, {"lowGain", 6.0}})});
    const double shelfHigh = gainDb(high, {effect("eq", {{"lowFreq", 200.0}, {"lowGain", 6.0}})});
    const double peak = gainDb(mid, {effect("eq", {{"midFreq", 1000.0}, {"midGain", 12.0}, {"midQ", 1.0}})});
    std::printf("      EQ: low shelf at 50 Hz %+.2f dB, at 8 kHz %+.2f dB, mid peak %+.2f dB\n", shelf, shelfHigh, peak);
    check(std::abs(shelf - 6.0) < 0.5 && std::abs(shelfHigh) < 0.3 && std::abs(peak - 12.0) < 0.2,
          "Parametric EQ: +6 dB low shelf lifts 50 Hz, leaves 8 kHz; +12 dB peak at its centre");
    const double highpass = gainDb(hundred, {effect("highpass", {{"cutoff", 1000.0}})});
    const double highpassPass = gainDb(high, {effect("highpass", {{"cutoff", 1000.0}})});
    const double lowpass = gainDb(high, {effect("lowpass", {{"cutoff", 1000.0}})});
    std::printf("      Highpass 1 kHz at 100 Hz %.1f dB, at 8 kHz %.2f dB; lowpass 1 kHz at 8 kHz %.1f dB\n",
                highpass, highpassPass, lowpass);
    // Digital Butterworth (bilinear transform): |H| = 1 / sqrt(1 + r^4) with
    // r the ratio of the prewarped frequencies tan(pi f / fs).
    const auto butterworthDb = [&](double f, double cutoff, bool high) {
        const double r = std::tan(kPi * f / rate) / std::tan(kPi * cutoff / rate);
        return -10.0 * std::log10(1.0 + std::pow(high ? 1.0 / r : r, 4.0));
    };
    check(std::abs(highpass - butterworthDb(100.0, 1000.0, true)) < 0.3 && std::abs(highpassPass) < 0.3 &&
              std::abs(lowpass - butterworthDb(8000.0, 1000.0, false)) < 0.3,
          "Highpass / Lowpass: second-order digital Butterworth responses (12 dB per octave)");

    // Compressor statics on a steady level (0.5 = -6 dBFS): 14 dB over a
    // -20 dB threshold at 4:1 leaves 3.5 dB over: 0.1495.
    const std::string steady = dir + "/fxdc.wav";
    writeWav(steady, rate, 2, rate * 2, [](int, int) { return 0.5f; });
    auto squeezed = renderWith(steady, 2.0, {effect("compressor", {{"threshold", -20.0}, {"ratio", 4.0}})});
    const float compressed = at(squeezed, rate, 1.5, 0);
    squeezed = renderWith(steady, 2.0, {effect("compressor", {{"threshold", -20.0}, {"ratio", 4.0}, {"makeup", 6.0}})});
    const float madeUp = at(squeezed, rate, 1.5, 0);
    std::printf("      Compressor: %.4f (expected 0.1495), with +6 dB make-up %.4f\n", compressed, madeUp);
    check(std::abs(compressed - 0.1495f) < 0.0015f && std::abs(madeUp / compressed - 1.9953f) < 0.01f,
          "Compressor: threshold, ratio and make-up give the expected steady level");

    // Hard limiter: a 0 dBFS tone boosted 6 dB never exceeds a -3 dBFS ceiling.
    const std::string loud = toneFile("fxloud", 1000.0, 1.0, 2.0);
    const auto limited = renderWith(loud, 2.0, {effect("limiter", {{"ceiling", -3.0}, {"boost", 6.0}})});
    float limitedPeak = 0.0f;
    for (float sample : limited) limitedPeak = std::max(limitedPeak, std::abs(sample));
    std::printf("      Limiter: peak %.5f (ceiling %.5f)\n", limitedPeak, std::pow(10.0, -3.0 / 20.0));
    check(limitedPeak <= static_cast<float>(std::pow(10.0, -3.0 / 20.0)) + 1e-6f && limitedPeak > 0.69f,
          "Hard Limiter: every sample at or below the ceiling, the level pushed up to it");

    // Delay: an impulse repeats every 100 ms at half the level, also after the clip ends.
    const std::string click = dir + "/fxclick.wav";
    writeWav(click, rate, 2, rate * 3 / 10, [&](int frame, int) { return frame == rate / 10 ? 0.5f : 0.0f; });
    const auto echoes = renderWith(click, 0.3, {effect("delay", {{"time", 100.0}, {"feedback", 50.0}, {"mix", 100.0}})});
    std::vector<float> longer;
    {
        std::vector<TimelineTrack> tracks{audioTrack({makeClip("fx", click, 0.0, 0.0, 0.3)})};
        tracks[0].audioEffects = {effect("delay", {{"time", 100.0}, {"feedback", 50.0}, {"mix", 100.0}})};
        const AudioBusConfig buses = AudioTimeline::buses(tracks, {});
        AudioEngine::renderOffline(AudioTimeline::build(tracks), rate, 0.0, rate / 2, longer, 1.0f, &buses);
    }
    check(std::abs(at(echoes, rate, 0.1, 0) - 0.5f) < 1e-6f && std::abs(at(echoes, rate, 0.2, 0) - 0.5f) < 1e-6f &&
              std::abs(at(longer, rate, 0.3, 0) - 0.25f) < 1e-6f && std::abs(at(longer, rate, 0.4, 0) - 0.125f) < 1e-6f,
          "Delay: echoes at 100 ms intervals, halved by the feedback, continuing after the clip ends");

    // Bypass, master chain, block sizes.
    AudioEffect bypassed = effect("eq", {{"midGain", 12.0}});
    bypassed.enabled = false;
    const auto plain = renderWith(mid, 1.0, {});
    const auto skipped = renderWith(mid, 1.0, {bypassed});
    check(plain == skipped, "a bypassed effect leaves the signal untouched");
    {
        std::vector<TimelineTrack> tracks{audioTrack({makeClip("m1", loud, 0.0, 0.0, 1.0)}), audioTrack({makeClip("m2", loud, 0.0, 0.0, 1.0)})};
        tracks[1].id = 2;
        const AudioBusConfig buses = AudioTimeline::buses(tracks, {effect("limiter", {{"ceiling", -1.0}})});
        std::vector<float> out;
        AudioEngine::renderOffline(AudioTimeline::build(tracks), rate, 0.0, rate, out, 1.0f, &buses);
        float masterPeak = 0.0f;
        for (float sample : out) masterPeak = std::max(masterPeak, std::abs(sample));
        check(masterPeak <= static_cast<float>(std::pow(10.0, -1.0 / 20.0)) + 1e-6f,
              "a limiter on the master holds two summed full-scale tracks at its ceiling");
    }
    {
        std::vector<TimelineTrack> tracks{audioTrack({makeClip("b", mid, 0.0, 0.0, 2.0)})};
        tracks[0].audioEffects = {effect("eq", {{"lowGain", 4.0}, {"midGain", -6.0}}), effect("compressor", {{"threshold", -30.0}}),
                                  effect("delay", {{"time", 37.0}})};
        const AudioBusConfig buses = AudioTimeline::buses(tracks, {effect("limiter", {{"ceiling", -6.0}})});
        const auto segments = AudioTimeline::build(tracks);
        std::vector<float> small;
        AudioEngine::renderOffline(segments, rate, 0.0, rate * 2, small, 1.0f, &buses);
        std::vector<float> large;
        renderSoundtrack(segments, rate, rate * 2, 1.0f, [&](const float* samples, int frames) {
            large.insert(large.end(), samples, samples + frames * 2);
            return true;
        }, &buses);
        float worst = 0.0f;
        for (size_t i = 0; i < std::min(small.size(), large.size()); ++i) worst = std::max(worst, std::abs(small[i] - large[i]));
        check(small.size() == large.size() && worst < 1e-6f, "effects give the same samples in preview-sized and export-sized blocks");
    }
    {
        std::vector<TimelineTrack> tracks{audioTrack({makeClip("s", mid, 0.0, 0.0, 1.0)})};
        tracks[0].audioEffects = {effect("compressor", {{"threshold", -30.0}})};
        tracks[0].audioEffects[0].enabled = false;
        Project::instance().clear();
        Project::instance().getTracks() = tracks;
        Project::instance().masterAudioEffects() = {effect("limiter", {{"ceiling", -2.0}})};
        Project::instance().fromJson(Project::instance().toJson());
        const auto& loaded = Project::instance().getTracks();
        check(loaded.size() == 1 && loaded[0].audioEffects == tracks[0].audioEffects &&
                  Project::instance().masterAudioEffects().size() == 1 &&
                  std::abs(AudioEffects::value(Project::instance().masterAudioEffects()[0], "ceiling") + 2.0) < 1e-12,
              "track and master effects (with bypass) survive save/load");
        Project::instance().clear();
    }
}

// Remove Silence: quiet runs longer than the minimum, shortened by the padding.
void testSilence() {
    Silence::Options options;
    options.thresholdDb = -45.0;
    options.minSilence = 0.5;
    options.padding = 0.1;
    std::vector<double> levels;
    const auto add = [&levels](double seconds, double db) {
        for (int i = 0; i < static_cast<int>(std::lround(seconds / 0.02)); ++i) levels.push_back(db);
    };
    add(1.0, -20.0);
    add(1.0, -70.0); // 1..2: removed as 1.1..1.9
    add(1.0, -20.0);
    add(0.2, -70.0); // 3..3.2: too short, stays
    add(0.8, -20.0);
    add(1.0, -70.0); // 4..5: removed as 4.1..4.9
    const auto cuts = Silence::find(levels, 0.0, 0.02, options);
    check(cuts.size() == 2 && std::abs(cuts[0].first - 1.1) < 1e-9 && std::abs(cuts[0].second - 1.9) < 1e-9 &&
              std::abs(cuts[1].first - 4.1) < 1e-9 && std::abs(cuts[1].second - 4.9) < 1e-9,
          "Remove Silence: pauses over 0.5 s go (padded by 0.1 s), a 0.2 s pause stays");
}

// Clip channel routing and clip pan, on the rendered signal.
void testClipChannels(const std::string& dir) {
    const int rate = 48000;
    const std::string file = dir + "/channels.wav";
    writeWav(file, rate, 2, rate, [](int, int channel) { return channel == 0 ? 0.4f : 0.2f; });
    const auto levels = [&](AudioChannelMode mode, double clipPan, double trackPan) {
        ProjectClip clip = makeClip("c", file, 0.0, 0.0, 1.0);
        clip.audioChannels = mode;
        clip.pan = clipPan;
        std::vector<TimelineTrack> tracks{audioTrack({clip})};
        tracks[0].pan = trackPan;
        const auto out = render(segmentsOf(tracks), 0.0, 1.0);
        return std::pair<float, float>(at(out, rate, 0.5, 0), at(out, rate, 0.5, 1));
    };
    const auto is = [](std::pair<float, float> v, float l, float r) { return std::abs(v.first - l) < 1e-6f && std::abs(v.second - r) < 1e-6f; };
    check(is(levels(AudioChannelMode::Stereo, 0.0, 0.0), 0.4f, 0.2f) && is(levels(AudioChannelMode::LeftToBoth, 0.0, 0.0), 0.4f, 0.4f) &&
              is(levels(AudioChannelMode::RightToBoth, 0.0, 0.0), 0.2f, 0.2f) && is(levels(AudioChannelMode::Swap, 0.0, 0.0), 0.2f, 0.4f) &&
              is(levels(AudioChannelMode::Mono, 0.0, 0.0), 0.3f, 0.3f),
          "channel routing: stereo, fill right with left, fill left with right, swap, mono");
    check(is(levels(AudioChannelMode::Stereo, 0.5, 0.0), 0.2f, 0.2f) && is(levels(AudioChannelMode::Stereo, -1.0, 0.0), 0.4f, 0.0f),
          "clip pan: R50 halves the left, L100 silences the right");
    check(is(levels(AudioChannelMode::LeftToBoth, -0.5, 0.5), 0.2f, 0.2f),
          "clip pan and track pan both apply (L50 then R50 on a centred source)");
    ProjectClip clip = makeClip("c", file, 0.0, 0.0, 1.0);
    clip.audioChannels = AudioChannelMode::RightToBoth;
    clip.pan = -0.25;
    Project::instance().clear();
    Project::instance().getTracks() = {audioTrack({clip})};
    Project::instance().fromJson(Project::instance().toJson());
    const ProjectClip& loaded = Project::instance().getTracks()[0].clips[0];
    check(loaded.audioChannels == AudioChannelMode::RightToBoth && std::abs(loaded.pan + 0.25) < 1e-12,
          "channel routing and clip pan survive save/load");
    Project::instance().clear();
}

// Studio Reverb: decay time follows the room size, the tail outlasts the
// clip, width 0 is mono, mix 0 is the dry signal.
void testReverb(const std::string& dir) {
    const int rate = 48000;
    const std::string click = dir + "/reverb_click.wav";
    writeWav(click, rate, 2, rate * 3 / 10, [&](int frame, int) { return frame == rate / 10 ? 0.8f : 0.0f; });
    const auto renderReverb = [&](double room, double width, double mix) {
        std::vector<TimelineTrack> tracks{audioTrack({makeClip("r", click, 0.0, 0.0, 0.3)})};
        AudioEffect reverb = AudioEffects::make("reverb");
        reverb.params["room"] = room;
        reverb.params["width"] = width;
        reverb.params["mix"] = mix;
        tracks[0].audioEffects = {reverb};
        const AudioBusConfig buses = AudioTimeline::buses(tracks, {});
        std::vector<float> out;
        AudioEngine::renderOffline(AudioTimeline::build(tracks), rate, 0.0, rate * 4, out, 1.0f, &buses);
        return out;
    };
    // Time after the click until the 10 ms RMS envelope stays 60 dB below its peak.
    const auto decay = [&](const std::vector<float>& out) {
        std::vector<double> envelope;
        for (double t = 0.11; t + 0.01 < 4.0; t += 0.01) envelope.push_back(rms(out, rate, t, t + 0.01));
        const double peak = *std::max_element(envelope.begin(), envelope.end());
        size_t last = 0;
        for (size_t i = 0; i < envelope.size(); ++i) {
            if (envelope[i] > peak * 0.001) last = i;
        }
        return 0.01 * static_cast<double>(last + 1);
    };
    const auto small = renderReverb(30.0, 100.0, 100.0);
    const auto large = renderReverb(95.0, 100.0, 100.0);
    const double smallDecay = decay(small);
    const double largeDecay = decay(large);
    std::printf("      reverb: -60 dB decay %.2f s (room 30%%), %.2f s (room 95%%)\n", smallDecay, largeDecay);
    check(largeDecay > smallDecay * 2.0 && smallDecay > 0.2, "Studio Reverb: a larger room decays much longer");
    check(rms(large, rate, 1.0, 1.1) > 1e-4, "the reverb tail keeps sounding after the clip ends");
    const auto mono = renderReverb(60.0, 0.0, 100.0);
    float sideMono = 0.0f;
    float sideWide = 0.0f;
    for (size_t i = 0; i + 1 < mono.size(); i += 2) sideMono = std::max(sideMono, std::abs(mono[i] - mono[i + 1]));
    for (size_t i = 0; i + 1 < large.size(); i += 2) sideWide = std::max(sideWide, std::abs(large[i] - large[i + 1]));
    check(sideMono < 1e-6f && sideWide > 1e-3f, "width 0 gives a mono tail, width 100 a stereo one");
    const auto dry = renderReverb(60.0, 100.0, 0.0);
    std::vector<TimelineTrack> plain{audioTrack({makeClip("r", click, 0.0, 0.0, 0.3)})};
    std::vector<float> reference;
    AudioEngine::renderOffline(AudioTimeline::build(plain), rate, 0.0, rate * 4, reference, 1.0f);
    check(dry == reference, "mix 0 is exactly the dry signal");
}

// DeNoise on a voice-like signal (27 harmonics of 140 Hz in bursts) with
// steady white noise at -40 dBFS: noise in the pauses goes down by about
// the set amount, the voice stays; the result lines up with the dry signal,
// is transparent at 0 dB, block-size independent, consistent after a seek.
void testDeNoise(const std::string& dir) {
    const int rate = 48000;
    const double seconds = 8.0;
    const int frames = static_cast<int>(seconds * rate);
    const std::vector<std::pair<double, double>> speech = {{0.5, 1.0}, {1.3, 1.8}, {2.8, 3.3}, {3.6, 4.1},
                                                           {5.3, 5.8}, {6.1, 6.6}, {7.2, 7.6}};
    std::vector<float> clean(static_cast<size_t>(frames), 0.0f);
    for (int f = 0; f < frames; ++f) {
        const double time = static_cast<double>(f) / rate;
        for (const auto& [from, to] : speech) {
            if (time < from || time >= to) continue;
            const double envelope = std::sqrt(std::sin(kPi * (time - from) / (to - from)));
            double voice = 0.0;
            for (int k = 1; k <= 27; ++k) voice += 0.3 / k * std::sin(2.0 * kPi * 140.0 * k * time + 1.7 * k);
            clean[static_cast<size_t>(f)] = static_cast<float>(0.5 * envelope * voice);
        }
    }
    std::mt19937 random(1234);
    std::normal_distribution<double> gaussian(0.0, 0.01); // -40 dBFS RMS
    std::vector<float> noise(static_cast<size_t>(frames) * 2);
    for (float& sample : noise) sample = static_cast<float>(gaussian(random));
    const std::string file = dir + "/denoise_talk.wav";
    writeWav(file, rate, 2, frames, [&](int f, int c) {
        return clean[static_cast<size_t>(f)] + noise[static_cast<size_t>(f) * 2 + static_cast<size_t>(c)];
    });
    const auto denoise = [](double reduction, double sensitivity = 50.0, double adaptation = 1.5) {
        AudioEffect effect = AudioEffects::make("denoise");
        effect.params["reduction"] = reduction;
        effect.params["sensitivity"] = sensitivity;
        effect.params["adaptation"] = adaptation;
        return effect;
    };
    const auto renderTrack = [&](double start, double length, const std::vector<AudioEffect>& fx) {
        std::vector<TimelineTrack> tracks{audioTrack({makeClip("dn", file, 0.0, 0.0, seconds)})};
        tracks[0].audioEffects = fx;
        const AudioBusConfig buses = AudioTimeline::buses(tracks, {});
        std::vector<float> out;
        AudioEngine::renderOffline(AudioTimeline::build(tracks), rate, start, static_cast<int>(length * rate), out, 1.0f, &buses);
        return out;
    };
    // RMS over windows (seconds), both channels, of out - reference (or of out).
    const auto windowRms = [&](const std::vector<float>& out, const std::vector<std::pair<double, double>>& windows,
                               const std::function<double(size_t frame, int channel)>& reference) {
        double sum = 0.0;
        size_t count = 0;
        for (const auto& [from, to] : windows) {
            for (size_t f = static_cast<size_t>(from * rate); f < static_cast<size_t>(to * rate); ++f) {
                for (int c = 0; c < 2; ++c) {
                    const double value = out[f * 2 + static_cast<size_t>(c)] - (reference ? reference(f, c) : 0.0);
                    sum += value * value;
                    ++count;
                }
            }
        }
        return std::sqrt(sum / std::max<size_t>(1, count));
    };
    const std::vector<std::pair<double, double>> pauses = {{2.1, 2.65}, {4.25, 5.15}, {6.75, 7.05}};
    const std::vector<std::pair<double, double>> voiced = {{2.85, 3.25}, {3.65, 4.05}, {5.35, 5.75}, {6.15, 6.55}};
    const auto cleanAt = [&](size_t f, int) { return static_cast<double>(clean[f]); };
    const auto noisyAt = [&](size_t f, int c) { return clean[f] + static_cast<double>(noise[f * 2 + static_cast<size_t>(c)]); };
    const auto noiseRms = [&](const std::vector<std::pair<double, double>>& windows) {
        const std::vector<float> silence(noise.size(), 0.0f);
        return windowRms(silence, windows, [&](size_t f, int c) { return -static_cast<double>(noise[f * 2 + static_cast<size_t>(c)]); });
    };
    const auto db = [](double ratio) { return 20.0 * std::log10(ratio); };

    const auto dry = renderTrack(0.0, seconds, {});
    check(windowRms(dry, voiced, noisyAt) < 1e-6, "the noisy test clip plays back unchanged without effects");
    const auto start = std::chrono::steady_clock::now();
    const auto wet = renderTrack(0.0, seconds, {denoise(18.0)});
    const double renderSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const double pauseDb = db(windowRms(wet, pauses, {}) / noiseRms(pauses));
    // Voice level: wet vs clean over the voiced windows.
    const std::vector<float> zeros(dry.size(), 0.0f);
    const double cleanRms = windowRms(zeros, voiced, [&](size_t f, int) { return -cleanAt(f, 0); });
    const double wetRms = windowRms(wet, voiced, {});
    const double snrIn = db(cleanRms / noiseRms(voiced));
    const double snrOut = db(cleanRms / windowRms(wet, voiced, cleanAt));
    std::printf("      DeNoise 18 dB: pauses %+.1f dB, voice level %+.2f dB, voice SNR %.1f -> %.1f dB (8 s rendered in %.0f ms)\n",
                pauseDb, db(wetRms / cleanRms), snrIn, snrOut, renderSeconds * 1000.0);
    check(pauseDb < -16.5 && pauseDb > -19.0, "DeNoise: steady noise in the pauses goes down by about the set 18 dB");
    check(std::abs(db(wetRms / cleanRms)) < 1.0 && snrOut > snrIn + 3.0, "DeNoise: the voice keeps its level and gains over 3 dB of SNR");

    // Alignment: the cross-correlation with the clean voice peaks at lag 0.
    int bestLag = 9999;
    double best = -1e300;
    for (int lag = -200; lag <= 200; ++lag) {
        double sum = 0.0;
        for (const auto& [from, to] : voiced) {
            for (int f = static_cast<int>(from * rate); f < static_cast<int>(to * rate); ++f) {
                sum += wet[static_cast<size_t>(f + lag) * 2] * clean[static_cast<size_t>(f)];
            }
        }
        if (sum > best) {
            best = sum;
            bestLag = lag;
        }
    }
    std::printf("      DeNoise output vs clean voice: correlation peak at lag %d frames\n", bestLag);
    check(bestLag == 0, "DeNoise: the output lines up with the timeline (its 43 ms window is compensated)");

    const auto transparent = renderTrack(0.0, seconds, {denoise(0.0)});
    float worst = 0.0f;
    for (size_t i = 0; i < dry.size(); ++i) worst = std::max(worst, std::abs(transparent[i] - dry[i]));
    std::printf("      DeNoise 0 dB vs dry: max difference %.2e\n", worst);
    check(worst < 1e-5f, "DeNoise at 0 dB gives the dry samples back (exact reconstruction, no offset)");

    {
        std::vector<TimelineTrack> tracks{audioTrack({makeClip("dn", file, 0.0, 0.0, seconds)})};
        tracks[0].audioEffects = {denoise(18.0)};
        const AudioBusConfig buses = AudioTimeline::buses(tracks, {});
        const auto segments = AudioTimeline::build(tracks);
        std::vector<float> large;
        renderSoundtrack(segments, rate, frames, 1.0f, [&](const float* samples, int count) {
            large.insert(large.end(), samples, samples + count * 2);
            return true;
        }, &buses);
        float difference = 0.0f;
        for (size_t i = 0; i < std::min(large.size(), wet.size()); ++i) difference = std::max(difference, std::abs(large[i] - wet[i]));
        check(large.size() == wet.size() && difference < 1e-6f, "DeNoise: the same samples in preview-sized and export-sized blocks");
    }

    // Playback started at 4.0 s primes the effect with the audio before it.
    // Cost of the first block after such a jump, with and without DeNoise.
    const auto timeFirstBlock = [&](const std::vector<AudioEffect>& fx) {
        double fastest = 1e9;
        for (int run = 0; run < 5; ++run) {
            const auto clock = std::chrono::steady_clock::now();
            renderTrack(4.0, 256.0 / rate, fx);
            fastest = std::min(fastest, std::chrono::duration<double>(std::chrono::steady_clock::now() - clock).count());
        }
        return fastest * 1000.0;
    };
    const double plainBlockMs = timeFirstBlock({});
    const double primedBlockMs = timeFirstBlock({denoise(18.0)});
    std::printf("      first block after a jump: %.1f ms with DeNoise (priming), %.1f ms without\n", primedBlockMs, plainBlockMs);
    const auto fromMiddle = renderTrack(4.0, 2.0, {denoise(18.0)});
    double differenceSum = 0.0;
    double referenceSum = 0.0;
    for (size_t i = 0; i < fromMiddle.size(); ++i) {
        const double reference = wet[static_cast<size_t>(4.0 * rate) * 2 + i];
        differenceSum += (fromMiddle[i] - reference) * (fromMiddle[i] - reference);
        referenceSum += reference * reference;
    }
    const double seekDb = 10.0 * std::log10(std::max(differenceSum, 1e-30) / std::max(referenceSum, 1e-30));
    std::vector<float> shiftedMiddle(wet.size(), 0.0f);
    std::copy(fromMiddle.begin(), fromMiddle.end(), shiftedMiddle.begin() + static_cast<std::ptrdiff_t>(4.0 * rate) * 2);
    const double middlePauseDb = db(windowRms(shiftedMiddle, {{4.25, 5.15}}, {}) / noiseRms({{4.25, 5.15}}));
    std::printf("      DeNoise from 4.0 s: difference to the continuous render %.1f dB, pause %+.1f dB\n", seekDb, middlePauseDb);
    check(seekDb < -30.0 && middlePauseDb < -15.0, "DeNoise: starting mid-clip sounds like the continuous render (primed, no learning gap)");

    const auto gentle = renderTrack(0.0, seconds, {denoise(18.0, 0.0)});
    const auto keen = renderTrack(0.0, seconds, {denoise(18.0, 100.0)});
    const double gentleError = db(windowRms(gentle, voiced, cleanAt) / cleanRms);
    const double keenError = db(windowRms(keen, voiced, cleanAt) / cleanRms);
    const double gentleLevel = db(windowRms(gentle, voiced, {}) / cleanRms);
    const double keenLevel = db(windowRms(keen, voiced, {}) / cleanRms);
    std::printf("      Sensitivity 0 / 100: noise left under the voice %.1f / %.1f dB, voice level %+.2f / %+.2f dB\n",
                gentleError, keenError, gentleLevel, keenLevel);
    check(keenError < gentleError && keenLevel <= gentleLevel && std::abs(keenLevel) < 1.0,
          "higher sensitivity takes more noise from under the voice (and a little more of the voice)");

    // CPU: one minute of stereo through the processor alone.
    {
        auto processor = AudioFx::create(denoise(18.0), rate);
        std::vector<float> block(512 * 2);
        std::mt19937 noiseRandom(7);
        std::normal_distribution<float> unit(0.0f, 0.05f);
        const auto clock = std::chrono::steady_clock::now();
        for (int done = 0; done < rate * 60; done += 512) {
            for (float& sample : block) sample = unit(noiseRandom);
            processor->process(block.data(), 512);
        }
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - clock).count();
        std::printf("      DeNoise CPU: 60 s of stereo in %.0f ms (%.0fx real time), latency %d frames, warm-up %d frames\n",
                    elapsed * 1000.0, 60.0 / elapsed, processor->latency(), processor->warmup());
        check(60.0 / elapsed > 20.0 && processor->latency() == 2048, "DeNoise runs far faster than real time (one 2048-frame window of latency)");
    }

    std::vector<TimelineTrack> saved{audioTrack({makeClip("dn", file, 0.0, 0.0, seconds)})};
    saved[0].audioEffects = {denoise(22.5, 70.0, 3.0)};
    Project::instance().clear();
    Project::instance().getTracks() = saved;
    Project::instance().fromJson(Project::instance().toJson());
    check(Project::instance().getTracks()[0].audioEffects == saved[0].audioEffects, "DeNoise settings survive save/load");
    Project::instance().clear();
}

// Latency compensation: effects that delay their output (limiter look-ahead,
// DeNoise window) on a track or the master keep every track in sync, also
// after a jump, and lose nothing at the end of a clip.
void testLatencyCompensation(const std::string& dir) {
    const int rate = 48000;
    const int frames = rate * 3 / 10;
    const std::string click = dir + "/latency_click.wav";
    // Clicks at 0.1 s and 10 frames before the clip ends.
    writeWav(click, rate, 2, frames, [&](int frame, int) { return frame == rate / 10 || frame == frames - 10 ? 0.25f : 0.0f; });
    AudioEffect limiter = AudioEffects::make("limiter");
    limiter.params["ceiling"] = 0.0;
    AudioEffect transparent = AudioEffects::make("denoise");
    transparent.params["reduction"] = 0.0;
    const auto mixOf = [&](const std::vector<std::vector<AudioEffect>>& trackFx, const std::vector<AudioEffect>& masterFx,
                           double start, double seconds) {
        std::vector<TimelineTrack> tracks;
        for (size_t t = 0; t < trackFx.size(); ++t) {
            tracks.push_back(audioTrack({makeClip("c" + std::to_string(t), click, 0.0, 0.0, 0.3)}));
            tracks.back().id = static_cast<int>(t) + 1;
            tracks.back().audioEffects = trackFx[t];
        }
        const AudioBusConfig buses = AudioTimeline::buses(tracks, masterFx);
        std::vector<float> out;
        AudioEngine::renderOffline(AudioTimeline::build(tracks), rate, start, static_cast<int>(seconds * rate), out, 1.0f, &buses);
        return out;
    };
    const auto maxDifference = [](const std::vector<float>& a, const std::vector<float>& b) {
        float worst = a.size() == b.size() ? 0.0f : 1.0f;
        for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) worst = std::max(worst, std::abs(a[i] - b[i]));
        return worst;
    };
    const auto dry = mixOf({{}}, {}, 0.0, 0.4);
    const auto limited = mixOf({{limiter}}, {}, 0.0, 0.4);
    check(std::abs(limited[static_cast<size_t>(rate / 10) * 2] - 0.25f) < 1e-6f && maxDifference(limited, dry) < 1e-6f,
          "a limiter's 2 ms look-ahead is compensated: the click stays on its frame");
    check(std::abs(limited[static_cast<size_t>(frames - 10) * 2] - 0.25f) < 1e-6f,
          "the last frames of a clip still come out of a look-ahead buffer (no truncated ending)");
    const auto dryPair = mixOf({{}, {}}, {}, 0.0, 0.4);
    const auto mixedPair = mixOf({{transparent, limiter}, {}}, {}, 0.0, 0.4);
    const float pairDifference = maxDifference(mixedPair, dryPair);
    std::printf("      DeNoise + limiter track beside a dry track: click %.4f (dry %.4f), max difference %.2e\n",
                mixedPair[static_cast<size_t>(rate / 10) * 2], dryPair[static_cast<size_t>(rate / 10) * 2], pairDifference);
    check(pairDifference < 1e-5f, "a delayed track and a dry track stay sample-aligned (clicks sum on the same frame)");
    const auto masterPair = mixOf({{transparent}, {}}, {transparent, limiter}, 0.0, 0.4);
    check(maxDifference(masterPair, dryPair) < 1e-5f, "delaying effects on the master are compensated too");
    const auto late = mixOf({{transparent, limiter}, {}}, {limiter}, 0.05, 0.35);
    std::vector<float> expected(dryPair.begin() + static_cast<std::ptrdiff_t>(rate / 20) * 2, dryPair.end());
    check(maxDifference(late, expected) < 1e-5f, "after a jump the chains are primed: starting at 0.05 s gives the same samples");
}

// Auto ducking: speech detection on RMS levels (pauses joined, blips
// ignored), keyframes with fades, and the whole flow on rendered audio.
void testAutoDuck(const std::string& dir) {
    AutoDuck::Options options;
    options.reduceDb = 12.0;
    options.thresholdDb = -40.0;
    options.fade = 0.25;
    options.minGap = 0.75;
    options.minActive = 0.15;
    std::vector<double> levels;
    const auto add = [&levels](double seconds, double db) {
        for (int i = 0; i < static_cast<int>(std::lround(seconds / 0.05)); ++i) levels.push_back(db);
    };
    add(1.0, -80.0);
    add(1.0, -20.0);
    add(0.3, -80.0);
    add(0.5, -20.0);
    add(2.0, -80.0);
    add(0.1, -20.0);
    add(1.0, -80.0);
    const auto speech = AutoDuck::activity(levels, 0.0, 0.05, options);
    check(speech.size() == 1 && std::abs(speech[0].first - 1.0) < 1e-9 && std::abs(speech[0].second - 2.8) < 1e-9,
          "speech detection: a short pause stays ducked, a 0.1 s blip is ignored");

    const int rate = 48000;
    const std::string music = dir + "/duck_music.wav";
    writeWav(music, rate, 2, rate * 5, [](int, int) { return 0.2f; });
    ProjectClip clip = makeClip("music", music, 0.0, 0.0, 5.0);
    const auto keys = AutoDuck::keysFor(clip, {{1.0, 2.0}, {3.0, 3.5}}, options);
    const std::vector<std::pair<double, double>> expected = {{0.0, 0.0}, {0.75, 0.0}, {1.0, -12.0}, {2.0, -12.0}, {2.25, 0.0},
                                                             {2.75, 0.0}, {3.0, -12.0}, {3.5, -12.0}, {3.75, 0.0}, {5.0, 0.0}};
    bool exact = keys.size() == expected.size();
    for (size_t i = 0; exact && i < keys.size(); ++i) {
        exact = std::abs(keys[i].sourceTime - expected[i].first) < 1e-9 && std::abs(keys[i].gainDb - expected[i].second) < 1e-9;
    }
    check(exact, "ducking keyframes: down 12 dB with 0.25 s fades around each passage, level kept between");
    check(AutoDuck::keysFor(clip, {{1.0, 2.0}, {2.3, 3.0}}, options).size() == 6,
          "passages whose fades would meet stay ducked in between");
    check(AutoDuck::keysFor(clip, {{6.0, 7.0}}, options).empty(), "speech outside the clip leaves it untouched");

    // The full flow on rendered audio: dialogue bursts at 1-2 s and 3-3.5 s.
    const std::string dialogue = dir + "/duck_dialogue.wav";
    writeWav(dialogue, rate, 2, rate * 5, [&](int frame, int) {
        const double t = static_cast<double>(frame) / rate;
        const bool speaking = (t >= 1.0 && t < 2.0) || (t >= 3.0 && t < 3.5);
        return speaking ? static_cast<float>(0.3 * std::sin(2.0 * kPi * 300.0 * t)) : 0.0f;
    });
    std::vector<TimelineTrack> voice{audioTrack({makeClip("dialogue", dialogue, 0.0, 0.0, 5.0)})};
    const auto spoken = render(AudioTimeline::build(voice), 0.0, 5.0);
    const auto detected = AutoDuck::activity(AutoDuck::rmsLevels(spoken, rate, 0.05), 0.0, 0.05, options);
    check(detected.size() == 2 && std::abs(detected[0].first - 1.0) < 1e-6 && std::abs(detected[0].second - 2.0) < 1e-6 &&
              std::abs(detected[1].first - 3.0) < 1e-6 && std::abs(detected[1].second - 3.5) < 1e-6,
          "the rendered dialogue's passages are found to the window (1-2 s, 3-3.5 s)");
    clip.gainKeys = AutoDuck::keysFor(clip, detected, options);
    std::vector<TimelineTrack> ducked{audioTrack({clip})};
    const auto mixed = render(AudioTimeline::build(ducked), 0.0, 5.0);
    const double under = at(mixed, rate, 1.5, 0);
    const double free = at(mixed, rate, 2.6, 0);
    std::printf("      music %.4f under speech, %.4f between (expected %.4f / 0.2)\n", under, free, 0.2 * std::pow(10.0, -0.6));
    check(std::abs(under - 0.2 * std::pow(10.0, -0.6)) < 1e-4 && std::abs(free - 0.2) < 1e-4,
          "the music plays 12 dB down under the dialogue and at its level in between");
}

void testVarispeed(const std::string& dir) {
    const int rate = 48000;
    const std::string sine = dir + "/sine1k.wav";
    writeWav(sine, rate, 2, rate * 8, [](int frame, int) { return 0.5f * std::sin(2.0f * 3.14159265f * 1000.0f * frame / 48000.0f); });
    for (double speed : {0.25, 0.5, 1.5, 2.0}) {
        ProjectClip clip = makeClip("v", sine, 0.0, 1.0, 1.0);
        clip.speed.speed = speed;
        const double span = 2.0;
        clip.sourceDuration = ClipTime::durationForSpan(clip.sourceStart, span, clip.speed);
        const auto out = render(segmentsOf({audioTrack({clip})}), 0.0, clip.sourceDuration);
        const double freq = toneFrequency(out, rate, 0.05, clip.sourceDuration - 0.05);
        const double level = rms(out, rate, 0.05, clip.sourceDuration - 0.05) / (0.5 / std::sqrt(2.0));
        std::printf("info: varispeed %.2fx: duration %.3f s, tone %.2f Hz (expect %.0f), level %.4f\n", speed,
                    clip.sourceDuration, freq, 1000.0 * speed, level);
        char what[160];
        std::snprintf(what, sizeof(what), "varispeed %.2fx: pitch x%.2f, duration = span / speed, level kept", speed, speed);
        check(std::abs(clip.sourceDuration - span / speed) < 1e-9 && std::abs(freq / (1000.0 * speed) - 1.0) < 0.002 &&
              std::abs(level - 1.0) < 0.02, what);
    }

    // A speed ramp plays exactly the source time its map gives (ramp source:
    // value = source seconds / 8), and reverse plays it backwards.
    const std::string ramp = dir + "/ramp8s.wav";
    writeWav(ramp, rate, 2, rate * 8, [](int frame, int) { return frame / (8.0f * 48000.0f); });
    for (bool reverse : {false, true}) {
        ProjectClip clip = makeClip("r", ramp, 0.0, 1.0, 1.0);
        clip.speed.points = {{1.5, 0.5}, {3.0, 2.0}, {4.0, 1.0}};
        clip.speed.reverse = reverse;
        clip.sourceDuration = ClipTime::durationForSpan(1.0, 4.0, clip.speed);
        const auto out = render(segmentsOf({audioTrack({clip})}), 0.0, clip.sourceDuration);
        const ClipTimeMap map = clip.timeMap();
        double worst = 0.0;
        for (double t = 0.05; t < clip.sourceDuration - 0.05; t += 0.01) {
            worst = std::max(worst, std::abs(at(out, rate, t, 0) - map.sourceAt(t) / 8.0));
        }
        std::printf("info: ramp%s: duration %.4f s, max |value - map| %.2e (source seconds x 1/8)\n",
                    reverse ? " reversed" : "", clip.sourceDuration, worst);
        check(worst < 2e-4, reverse ? "reversed speed ramp follows the time map backwards" : "speed ramp follows the exact time map");
    }
}

void testTimeStretch(const std::string& dir) {
    const int rate = 48000;
    const std::string tone = dir + "/tone440.wav";
    // 440 Hz with two loud 10 ms markers at source 3.0 s and 5.0 s.
    writeWav(tone, rate, 2, rate * 8, [](int frame, int) {
        const double t = frame / 48000.0;
        const bool marker = (t >= 3.0 && t < 3.01) || (t >= 5.0 && t < 5.01);
        return static_cast<float>((marker ? 0.9 : 0.25) * std::sin(2.0 * kPi * 440.0 * t));
    });
    for (double speed : {0.5, 0.75, 1.5, 2.0}) {
        ProjectClip clip = makeClip("w", tone, 0.0, 0.5, 1.0);
        clip.speed.speed = speed;
        clip.preservePitch = true;
        clip.sourceDuration = ClipTime::durationForSpan(0.5, 2.4, clip.speed); // source 0.5-2.9 (before the markers)
        const auto out = render(segmentsOf({audioTrack({clip})}), 0.0, clip.sourceDuration);
        const double freq = toneFrequency(out, rate, 0.1, clip.sourceDuration - 0.1);
        double lowest = 1e9;
        double highest = 0.0;
        for (double t = 0.1; t + 0.05 < clip.sourceDuration - 0.1; t += 0.05) {
            const double level = rms(out, rate, t, t + 0.05) / (0.25 / std::sqrt(2.0));
            lowest = std::min(lowest, level);
            highest = std::max(highest, level);
        }
        std::printf("info: time-stretch %.2fx: duration %.3f s, tone %.2f Hz, level %.3f..%.3f\n", speed, clip.sourceDuration,
                    freq, lowest, highest);
        char what[160];
        std::snprintf(what, sizeof(what), "time-stretch %.2fx: pitch kept (440 Hz +/-0.5%%), level within 1 dB", speed);
        check(std::abs(freq / 440.0 - 1.0) < 0.005 && 20.0 * std::log10(lowest) > -1.0 && 20.0 * std::log10(highest) < 1.0, what);
    }
    // Anchoring: at 0.5x the markers (source 3.0 s and 5.0 s) must land at
    // timeline 5.0 s and 9.0 s - grains follow the time map, nothing drifts.
    {
        ProjectClip clip = makeClip("m", tone, 0.0, 0.5, 1.0);
        clip.speed.speed = 0.5;
        clip.preservePitch = true;
        clip.sourceDuration = ClipTime::durationForSpan(0.5, 5.0, clip.speed);
        const auto out = render(segmentsOf({audioTrack({clip})}), 0.0, clip.sourceDuration);
        const auto firstLoud = [&](double from) {
            for (size_t i = static_cast<size_t>(from * rate); i < out.size() / 2; ++i) {
                if (std::abs(out[i * 2]) > 0.6f) return static_cast<double>(i) / rate;
            }
            return -1.0;
        };
        const double m1 = firstLoud(4.0);
        const double m2 = firstLoud(8.0);
        std::printf("info: time-stretch 0.5x markers at %.4f s (expect 5.0) and %.4f s (expect 9.0)\n", m1, m2);
        check(std::abs(m1 - 5.0) < 0.035 && std::abs(m2 - 9.0) < 0.035, "time-stretch stays anchored to the time map (no drift)");
    }
    // Varispeed vs time-stretch on the same clip: only the mode differs.
    {
        ProjectClip clip = makeClip("p", tone, 0.0, 0.5, 1.0);
        clip.speed.speed = 0.5;
        clip.sourceDuration = ClipTime::durationForSpan(0.5, 2.0, clip.speed);
        const auto vari = render(segmentsOf({audioTrack({clip})}), 0.0, clip.sourceDuration);
        clip.preservePitch = true;
        const auto kept = render(segmentsOf({audioTrack({clip})}), 0.0, clip.sourceDuration);
        const double fv = toneFrequency(vari, rate, 0.2, 3.8);
        const double fk = toneFrequency(kept, rate, 0.2, 3.8);
        check(std::abs(fv - 220.0) < 1.0 && std::abs(fk - 440.0) < 2.0, "same 0.5x clip: varispeed 220 Hz, preserve pitch 440 Hz");
    }

    // CPU cost per second of output (single thread), 60 s renders.
    const auto bench = [&](double speed, bool preserve) {
        ProjectClip clip = makeClip("b", tone, 0.0, 0.0, 1.0);
        clip.speed.speed = speed;
        clip.preservePitch = preserve;
        clip.sourceDuration = 60.0;
        const std::string longFile = dir + "/long.wav";
        clip.filePath = longFile;
        const auto segments = segmentsOf({audioTrack({clip})});
        const auto start = std::chrono::steady_clock::now();
        std::vector<float> out;
        AudioEngine::renderOffline(segments, rate, 0.0, rate * 60, out);
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    };
    writeWav(dir + "/long.wav", rate, 2, rate * 125, [](int frame, int) {
        return 0.25f * std::sin(2.0f * 3.14159265f * 440.0f * frame / 48000.0f);
    });
    const double normal = bench(1.0, false);
    const double vari = bench(0.5, false);
    const double variFast = bench(2.0, false);
    const double stretch = bench(0.5, true);
    const double stretchFast = bench(2.0, true);
    std::printf("bench: 60 s of output, one clip: normal %.3f s (%.0fx real time), varispeed 0.5x %.3f s (%.0fx), "
                "varispeed 2x %.3f s (%.0fx), time-stretch 0.5x %.3f s (%.0fx), time-stretch 2x %.3f s (%.0fx)\n",
                normal, 60.0 / normal, vari, 60.0 / vari, variFast, 60.0 / variFast, stretch, 60.0 / stretch,
                stretchFast, 60.0 / stretchFast);
    check(60.0 / stretch > 20.0 && 60.0 / vari > 20.0 && 60.0 / variFast > 10.0 && 60.0 / stretchFast > 10.0,
          "speed processing runs well above real time (>10x per clip)");
}

// Copy/paste and duplicate carry the clip's whole audio state: the pasted
// clip sounds exactly like the original, wherever it lands.
void testCopyPasteDuplicate(const std::string& dir) {
    const int rate = 48000;
    const std::string tone = dir + "/tone440.wav";
    ProjectClip clip = makeClip("c", tone, 0.5, 0.25, 1.0);
    clip.fadeIn = 0.3;
    clip.fadeOut = 0.4;
    clip.fadeOutShape = FadeShape::EqualPower;
    clip.gainKeys = {{0.6, -9.0, true}, {1.4, -1.5, false}};
    clip.speed.speed = 0.8;
    clip.preservePitch = true;
    clip.sourceDuration = ClipTime::durationForSpan(0.25, 1.6, clip.speed);
    std::vector<TimelineTrack> tracks = {audioTrack({clip})};
    const auto clipboard = TimelineEdit::copyClips(tracks, {"c"});
    const auto pasted = TimelineEdit::pasteClips(tracks, clipboard, 6.0);
    const auto duplicated = TimelineEdit::duplicateClips(tracks, {"c"});
    check(pasted.size() == 1 && duplicated.size() == 1, "paste and duplicate create one clip each");
    if (pasted.size() != 1 || duplicated.size() != 1) return;
    const ProjectClip* original = TimelineEdit::clipById(tracks, "c");
    for (const std::string& id : {*pasted.begin(), *duplicated.begin()}) {
        const ProjectClip* copy = TimelineEdit::clipById(tracks, id);
        const bool same = copy && copy->gainKeys == original->gainKeys && copy->fadeIn == original->fadeIn &&
            copy->fadeOut == original->fadeOut && copy->fadeOutShape == original->fadeOutShape && copy->speed == original->speed &&
            copy->preservePitch == original->preservePitch && std::abs(copy->sourceDuration - original->sourceDuration) < 1e-12;
        check(same, id == *pasted.begin() ? "pasted clip keeps keyframes, fades, speed and pitch mode"
                                          : "duplicated clip keeps keyframes, fades, speed and pitch mode");
        if (!copy) continue;
        // Render each clip alone and compare sample by sample.
        std::vector<TimelineTrack> alone = {audioTrack({*original})};
        const auto a = render(segmentsOf(alone), original->timelineStart, original->sourceDuration);
        alone = {audioTrack({*copy})};
        const auto b = render(segmentsOf(alone), copy->timelineStart, copy->sourceDuration);
        check(maxAbsDiff(a, b) < 1e-6, "the copy sounds identical to the original (time-stretch, keys, fades)");
    }
}

// The export renderer (4096-frame blocks) and the playback mixer (256-frame
// blocks) must produce the same samples for a mixed timeline.
void testPreviewEqualsExport(const std::string& dir) {
    const int rate = 48000;
    const std::string tone = dir + "/tone440.wav";
    const std::string ramp = dir + "/ramp8s.wav";
    const std::string dc = dir + "/dc.wav";
    ProjectClip a = makeClip("a", tone, 0.0, 0.3, 2.0);
    a.fadeIn = 0.3;
    a.fadeOut = 0.5;
    a.fadeOutShape = FadeShape::EqualPower;
    a.gainKeys = {{1.0, -6.0, true}, {2.0, 2.0, false}};
    ProjectClip b = makeClip("b", ramp, 1.2, 0.5, 1.0);
    b.speed.points = {{0.5, 0.4}, {2.0, 1.8}};
    b.sourceDuration = ClipTime::durationForSpan(0.5, 2.0, b.speed);
    ProjectClip c = makeClip("c", tone, 0.7, 1.0, 1.0);
    c.speed.speed = 0.6;
    c.preservePitch = true;
    c.sourceDuration = 2.5;
    ProjectClip d = makeClip("d", dc, 2.2, 0.0, 1.5);
    d.speed.reverse = true;
    d.volume = 0.3;
    TimelineTrack t1 = audioTrack({a, d});
    TimelineTrack t2 = audioTrack({b});
    t2.id = 2;
    t2.volume = 0.7;
    TimelineTrack t3 = audioTrack({c});
    t3.id = 3;
    const auto segments = segmentsOf({t1, t2, t3});
    const double seconds = 4.0;
    const auto preview = render(segments, 0.0, seconds, 0.8f);
    std::vector<float> exported;
    renderSoundtrack(segments, rate, static_cast<int64_t>(seconds * rate), 0.8f, [&](const float* samples, int frames) {
        exported.insert(exported.end(), samples, samples + static_cast<size_t>(frames) * 2);
        return true;
    });
    const double worst = maxAbsDiff(preview, exported);
    std::printf("info: preview vs export (fades, keys, ramp, time-stretch, reverse, 3 tracks): max difference %.3e\n", worst);
    check(exported.size() == preview.size() && worst == 0.0, "export renders bit-identical samples to preview");
    // A seek mid-timeline renders the same samples as playing through. The
    // time-stretched clip restarts its grain chain at a seek: same pitch and
    // level, but not the same sample values, so it is compared separately.
    const auto seekDifference = [&](const std::vector<AudioTimelineSegment>& set) {
        const auto through = render(set, 0.0, seconds, 0.8f);
        const auto seeked = render(set, 2.5, 1.0, 0.8f);
        double worst = 0.0;
        for (size_t i = 0; i < seeked.size(); ++i) {
            worst = std::max(worst, std::abs(static_cast<double>(seeked[i]) - through[static_cast<size_t>(2.5 * rate) * 2 + i]));
        }
        return worst;
    };
    const double seekWorst = seekDifference(segmentsOf({t1, t2}));
    std::printf("info: seek to 2.5 s vs continuous (fades, keys, ramp, reverse): max difference %.3e\n", seekWorst);
    check(seekWorst < 1e-6, "seek renders the same samples as continuous playback");
    {
        const auto through = render(segmentsOf({t3}), 0.0, seconds);
        const auto seeked = render(segmentsOf({t3}), 2.5, 0.6);
        const double ft = toneFrequency(through, rate, 2.55, 3.1);
        const double fs = toneFrequency(seeked, rate, 0.05, 0.6);
        const double lt = rms(through, rate, 2.55, 3.1);
        const double ls = rms(seeked, rate, 0.05, 0.6);
        std::printf("info: time-stretch after a seek: %.2f Hz / rms %.4f (continuous %.2f Hz / %.4f)\n", fs, ls, ft, lt);
        check(std::abs(fs - ft) < 1.0 && std::abs(20.0 * std::log10(ls / lt)) < 0.5,
              "time-stretch after a seek: same pitch and level as continuous playback");
    }
}

// Waveform peaks: decoded in the background at the file's own rate; every
// level of the pyramid must give the exact extremes of the source samples.
void testWaveforms(const std::string& dir) {
    const int rate = 44100;
    const int frames = rate * 5;
    const auto left = [](int f) {
        const double t = f / 44100.0;
        return static_cast<float>((t >= 1.0 && t < 1.5 ? 0.9 : 0.2) * std::sin(2.0 * kPi * 330.0 * t));
    };
    const auto right = [](int f) {
        const double t = f / 44100.0;
        return static_cast<float>(t < 3.0 ? -0.35 + 0.05 * std::sin(2.0 * kPi * 50.0 * t) : 0.6 * std::sin(2.0 * kPi * 1000.0 * t));
    };
    const std::string stereo = dir + "/wave_stereo.wav";
    writeWav(stereo, rate, 2, frames, [&](int f, int c) { return c == 0 ? left(f) : right(f); });
    const std::string mono = dir + "/wave_mono.wav";
    writeWav(mono, 22050, 1, 22050 * 2, [](int f, int) { return static_cast<float>(0.5 * std::sin(2.0 * kPi * 440.0 * f / 22050.0)); });

    WaveformCache& cache = WaveformCache::instance();
    const auto start = std::chrono::steady_clock::now();
    cache.peaks(stereo);
    cache.peaks(mono);
    check(cache.waitIdle(20000), "waveforms decode in the background");
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const auto peaks = cache.peaks(stereo);
    const auto monoPeaks = cache.peaks(mono);
    check(peaks && peaks->complete() && peaks->rate() == rate && peaks->channels() == 2 &&
          std::abs(peaks->durationSeconds() - 5.0) < 1e-6, "stereo file: native rate, two lanes, full duration");
    check(monoPeaks && monoPeaks->complete() && monoPeaks->channels() == 1 && monoPeaks->rate() == 22050,
          "mono file: one lane at its native rate");
    if (!peaks || !monoPeaks) return;
    std::printf("info: two waveforms (7 s of audio) analysed in %.3f s\n", seconds);

    // Exact extremes over the same buckets the query reads.
    const auto expected = [&](double from, double to, int channel, float& low, float& high) {
        const double f0 = from * rate;
        const double f1 = to * rate;
        int64_t size = WaveformPeaks::kBaseBucket;
        while (size * WaveformPeaks::kFanIn * 2 <= std::max(1.0, f1 - f0) &&
               size < static_cast<int64_t>(WaveformPeaks::kBaseBucket) * 256) {
            size *= WaveformPeaks::kFanIn;
        }
        const int64_t a = static_cast<int64_t>(std::floor(f0 / size)) * size;
        const int64_t b = std::min<int64_t>(frames, (static_cast<int64_t>(std::floor((f1 - 1e-9) / size)) + 1) * size);
        low = 1e9f;
        high = -1e9f;
        for (int64_t f = a; f < b; ++f) {
            for (int c = 0; c < 2; ++c) {
                if (channel >= 0 && c != channel) continue;
                const float v = c == 0 ? left(static_cast<int>(f)) : right(static_cast<int>(f));
                low = std::min(low, v);
                high = std::max(high, v);
            }
        }
    };
    double worst = 0.0;
    int queries = 0;
    for (double width : {0.004, 0.02, 0.1, 0.5, 2.0, 4.9}) {           // every pyramid level
        for (double from = 0.0; from + width <= 5.0; from += width * 0.73 + 0.011) {
            for (int channel : {0, 1, -1}) {
                float low = 0.0f;
                float high = 0.0f;
                float wantLow = 0.0f;
                float wantHigh = 0.0f;
                if (!peaks->range(from, from + width, channel, low, high)) {
                    worst = 1.0;
                    continue;
                }
                expected(from, from + width, channel, wantLow, wantHigh);
                worst = std::max(worst, static_cast<double>(std::max(std::abs(low - wantLow), std::abs(high - wantHigh))));
                ++queries;
            }
        }
    }
    std::printf("info: waveform peaks vs source samples: %d queries, max error %.2e (16-bit peaks)\n", queries, worst);
    check(worst < 2.0 / 32767.0, "displayed peaks equal the source samples' extremes at every zoom level");
    float low = 0.0f;
    float high = 0.0f;
    check(peaks->range(1.1, 1.2, 0, low, high) && high > 0.89f && peaks->range(1.6, 1.7, 0, low, high) && high < 0.21f,
          "left lane shows the loud burst only where it is");
    check(peaks->range(0.5, 0.6, 1, low, high) && high < -0.29f && low > -0.41f, "right lane keeps its own (negative) level");
    check(monoPeaks->range(0.5, 1.0, 0, low, high) && std::abs(high - 0.5f) < 2e-3f && std::abs(low + 0.5f) < 2e-3f,
          "mono lane shows the file's own amplitude (no -3 dB upmix)");
    check(!peaks->range(5.2, 5.4, 0, low, high), "no peaks past the end of the media");

    // Decode speed on a longer file (10 minutes, stereo 48 kHz).
    const std::string longFile = dir + "/wave_long.wav";
    writeWav(longFile, 48000, 2, 48000 * 600, [](int f, int c) {
        return static_cast<float>((c == 0 ? 0.3 : 0.2) * std::sin(2.0 * kPi * 200.0 * f / 48000.0));
    });
    const auto longStart = std::chrono::steady_clock::now();
    cache.peaks(longFile);
    cache.waitIdle(60000);
    const double longSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - longStart).count();
    const auto longPeaks = cache.peaks(longFile);
    std::printf("bench: waveform analysis of 600 s stereo 48 kHz: %.2f s (%.0fx real time)\n", longSeconds, 600.0 / longSeconds);
    check(longPeaks && longPeaks->complete() && longSeconds < 30.0, "a 10-minute file is analysed in the background in seconds");
}

void testDevice(const std::string& dir, double seconds) {
    AudioEngine& engine = AudioEngine::instance();
    if (!engine.init()) {
        std::printf("skip: audio system unavailable\n");
        return;
    }
    const auto devices = engine.outputDevices();
    std::printf("info: %zu output device(s)\n", devices.size());
    AudioEngine::Status status = engine.status();
    if (!status.streamOpen) {
        std::printf("skip: no output device (%s)\n", status.error.c_str());
        check(!status.error.empty(), "missing device reports an error");
        return;
    }
    const int rate = static_cast<int>(status.sampleRate);
    std::printf("info: device '%s' (%s) %d Hz %d ch, latency %.1f ms\n", status.deviceName.c_str(), status.hostApi.c_str(),
                rate, status.channels, status.outputLatency * 1000.0);
    const std::string tone = dir + "/tone.wav";
    const int toneRate = 44100;
    const int toneFrames = static_cast<int>(toneRate * (seconds + 6.0));
    // 0.2 amplitude; 300 Hz in [0, 1) s, 600 Hz in [1, 2) s, 900 Hz from 2 s
    // (phase-continuous), so the position being played can be identified.
    std::vector<float> toneSamples(static_cast<size_t>(toneFrames));
    double phase = 0.0;
    for (int f = 0; f < toneFrames; ++f) {
        const double t = static_cast<double>(f) / toneRate;
        const double freq = t < 1.0 ? 300.0 : (t < 2.0 ? 600.0 : 900.0);
        toneSamples[static_cast<size_t>(f)] = static_cast<float>(0.2 * std::sin(phase));
        phase += 2.0 * kPi * freq / toneRate;
    }
    writeWav(tone, toneRate, 2, toneFrames, [&](int frame, int) { return toneSamples[static_cast<size_t>(frame)]; });
    std::vector<AudioTimelineSegment> timeline = {segment("tone", tone, 0.0, 0.0, seconds + 6.0)};
    engine.setTimeline(timeline);
    engine.setPlayheadTime(0.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    engine.setOutputCapture(rate * static_cast<int>(seconds + 2.0));
    const uint64_t callbacksBefore = engine.status().callbacks;
    const uint64_t underrunsBefore = engine.status().underruns;
    const auto wallStart = std::chrono::steady_clock::now();
    check(engine.start(), "playback starts on the output device");
    double firstAdvance = -1.0;
    double anchorWall = -1.0;
    double anchorClock = 0.0;
    while (std::chrono::steady_clock::now() - wallStart < std::chrono::duration<double>(seconds)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - wallStart).count();
        if (firstAdvance < 0.0 && engine.getPlayheadTime() > 0.0) firstAdvance = now;
        if (anchorWall < 0.0 && firstAdvance >= 0.0 && now - firstAdvance > 0.5) {
            anchorWall = now;
            anchorClock = engine.getPlayheadTime();
        }
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - wallStart).count();
    const double clock = engine.getPlayheadTime();
    const AudioEngine::Meters meters = engine.takeMeters();
    status = engine.status();
    std::printf("info: wall %.3f s, audio clock %.3f s, first advance after %.0f ms, callbacks %llu, underruns %llu, peak %.3f\n",
                wall, clock, firstAdvance * 1000.0, static_cast<unsigned long long>(status.callbacks - callbacksBefore),
                static_cast<unsigned long long>(status.underruns - underrunsBefore), status.recentPeak);
    check(status.callbacks > callbacksBefore + 10, "device callbacks are running");
    check(status.audibleCallbacks > 10 && status.recentPeak > 0.1f, "non-silent audio reached the device callback");
    check(firstAdvance >= 0.0 && firstAdvance < 0.5, "audible playback starts within 0.5 s");
    if (anchorWall >= 0.0) {
        const double drift = (wall - anchorWall) - (clock - anchorClock);
        std::printf("info: drift over %.2f s: %.1f ms\n", wall - anchorWall, drift * 1000.0);
        check(std::abs(drift) < 0.02, "audio clock runs at real-time rate (drift < 20 ms)");
    }
    check(status.underruns == underrunsBefore, "no underruns during playback");
    check(std::abs(meters.master[0] - 0.2f) < 0.01f && std::abs(meters.track[0] - 0.2f) < 0.01f && !meters.clipped,
          "live meters: track and master peaks of the played audio (0.2)");
    engine.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    const std::vector<float> captured = engine.takeOutputCapture();

    // What the device received equals the offline (export) render. The tone
    // starts at a zero crossing, so align on the best of a few offsets around
    // the first non-zero captured sample.
    {
        size_t nonZero = 0;
        while (nonZero < captured.size() / 2 && captured[nonZero * 2] == 0.0f && captured[nonZero * 2 + 1] == 0.0f) ++nonZero;
        std::vector<float> offline;
        const int compare = std::min<int>(rate, static_cast<int>(captured.size() / 2 - nonZero) - rate / 10);
        AudioEngine::renderOffline(timeline, rate, 0.0, compare, offline);
        const size_t fade = static_cast<size_t>(std::clamp(rate / 400, 16, 512));
        double worst = 1e9;
        size_t first = nonZero;
        for (size_t candidate = nonZero > 3 ? nonZero - 3 : 0; candidate <= nonZero + 3; ++candidate) {
            double candidateWorst = 0.0;
            for (size_t i = fade; i < static_cast<size_t>(compare); ++i) {
                candidateWorst = std::max(candidateWorst, std::abs(static_cast<double>(captured[(candidate + i) * 2]) - offline[i * 2]));
                candidateWorst = std::max(candidateWorst, std::abs(static_cast<double>(captured[(candidate + i) * 2 + 1]) - offline[i * 2 + 1]));
            }
            if (candidateWorst < worst) {
                worst = candidateWorst;
                first = candidate;
            }
        }
        size_t gapRun = 0;
        size_t longestGap = 0;
        for (size_t i = first; i < first + static_cast<size_t>(compare); ++i) {
            gapRun = std::abs(captured[i * 2]) < 1e-6f ? gapRun + 1 : 0;
            longestGap = std::max(longestGap, gapRun);
        }
        std::printf("info: device capture vs offline render over %.2f s: max difference %.2e, longest zero run %zu frames\n",
                    compare / static_cast<double>(rate), worst, longestGap);
        check(compare > rate / 2 && worst < 1e-6, "the device receives exactly the samples export renders");
        check(longestGap < 8, "no dropouts: the first buffer starts with a whole block (start gate), no gaps");
    }

    // Seek, stop, play and master-gain changes: transitions are smooth and the
    // audio after a seek is the new position's.
    engine.setPlayheadTime(0.5);
    engine.setOutputCapture(rate * 4);
    engine.start(); // immediately after a seek (the case that used to drop out)
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    engine.setPlayheadTime(2.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    engine.setPlayheadTime(1.2);
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    engine.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    engine.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    engine.setMasterGain(0.5f);
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    engine.setPlayheadTime(2.2);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    engine.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    engine.setMasterGain(1.0f);
    const std::vector<float> sequence = engine.takeOutputCapture();
    {
        double maxStep = 0.0;
        size_t lastLoud = 0;
        for (size_t i = 1; i < sequence.size() / 2; ++i) {
            maxStep = std::max(maxStep, static_cast<double>(std::abs(sequence[i * 2] - sequence[(i - 1) * 2])));
            if (std::abs(sequence[i * 2]) > 1e-4f) lastLoud = i;
        }
        // Natural maximum step of a 900 Hz, 0.2 sine: 0.2 x 2 pi x 900 / rate.
        const double natural = 0.2 * 2.0 * kPi * 900.0 / rate;
        std::printf("info: seek/stop/play/gain sequence: max sample step %.4f (natural %.4f, a hard cut would be up to 0.4)\n",
                    maxStep, natural);
        check(maxStep < natural * 2.0, "no clicks: seeks, stops, starts and gain changes are ramped");
        // Last 200 ms before the final stop: 900 Hz (source 2.2 s +), at half level.
        const double endTime = static_cast<double>(lastLoud) / rate;
        const double freq = toneFrequency(sequence, rate, endTime - 0.22, endTime - 0.02);
        const double level = rms(sequence, rate, endTime - 0.22, endTime - 0.02) / (0.2 / std::sqrt(2.0));
        std::printf("info: after the last seek: %.1f Hz (expect 900), level %.3f (expect 0.5)\n", freq, level);
        check(std::abs(freq - 900.0) < 5.0, "after a seek the device plays the new position, not stale audio");
        check(std::abs(level - 0.5) < 0.03, "master gain applies to playback immediately");
    }
    status = engine.status();
    check(status.underruns == underrunsBefore, "no underruns across seeks, stops and restarts");

    engine.stop();
    const double stopped = engine.getPlayheadTime();
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    check(std::abs(engine.getPlayheadTime() - stopped) < 1e-9, "clock holds while stopped");
    engine.shutdown();
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir temp;
    const std::string dir = QDir::toNativeSeparators(temp.path()).toStdString();
    double seconds = 3.0;
    bool device = true;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) seconds = std::atof(argv[++i]);
        if (std::strcmp(argv[i], "--no-device") == 0) device = false;
    }
    testTimelineBuild();
    testReader(dir);
    testMixer(dir);
    testGainAndFades(dir);
    testSplitAndTrim(dir);
    testSoloMuteMasterMeters(dir);
    testTrackPan(dir);
    testLoudness(dir);
    testCrossfades(dir);
    testAudioEffects(dir);
    testReverb(dir);
    testDeNoise(dir);
    testLatencyCompensation(dir);
    testAutoDuck(dir);
    testClipChannels(dir);
    testSilence();
    testVarispeed(dir);
    testTimeStretch(dir);
    testPreviewEqualsExport(dir);
    testCopyPasteDuplicate(dir);
    testWaveforms(dir);
    if (device) testDevice(dir, seconds);
    WaveformCache::instance().shutdown();
    std::printf(failures ? "%d FAILURE(S)\n" : "All audio tests passed\n", failures);
    return failures ? 1 : 0;
}
