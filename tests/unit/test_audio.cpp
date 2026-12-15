// Audio playback tests: segment building (shared with export), streaming
// decode with resampling and channel conversion, sample-accurate seeking,
// mixing of overlapping clips with gain, and - when an output device exists -
// the real-time ring buffer, audible output and the audio clock.
#include "core/audiotimeline.h"
#include "core/project.h"
#include "engine/audioengine.h"
#include "engine/audiosource.h"
#include <QCoreApplication>
#include <QDir>
#include <QTemporaryDir>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <thread>
#include <vector>

namespace {

int failures = 0;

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
    s.sourceStart = sourceStart;
    s.duration = duration;
    s.gain = gain;
    return s;
}

float at(const std::vector<float>& stereo, int rate, double seconds, int channel) {
    const size_t frame = static_cast<size_t>(std::llround(seconds * rate));
    return stereo[frame * 2 + static_cast<size_t>(channel)];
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
    check(segments.size() == 1 && std::abs(segments[0].gain - 0.5f) < 1e-6f, "clip volume becomes gain; zero volume is skipped");
    tracks[1].volume = 0.5;
    tracks[1].clips[0].fadeIn = 0.7;
    segments = AudioTimeline::build(tracks);
    check(segments.size() == 1 && std::abs(segments[0].gain - 0.25f) < 1e-6f && std::abs(segments[0].fadeIn - 0.7) < 1e-9,
          "track volume multiplies clip volume; fades carried");

    std::vector<TimelineTrack> legacy(2);
    legacy[0].clips.push_back(makeClip("x", "x.mp4", 0, 0, 2));
    legacy[1].clips.push_back(makeClip("y", "y.mp4", 1, 0, 2));
    legacy[1].hidden = true;
    segments = AudioTimeline::build(legacy);
    check(segments.size() == 1 && segments[0].clipId == "x", "legacy projects: visible video clips carry audio");

    auto ranged = AudioTimeline::clipToRange({segment("r", "r.wav", 1.0, 0.5, 3.0)}, 2.0, 1.0);
    check(ranged.size() == 1 && std::abs(ranged[0].timelineStart) < 1e-9 && std::abs(ranged[0].sourceStart - 1.5) < 1e-9 &&
          std::abs(ranged[0].duration - 1.0) < 1e-9, "clipToRange trims and rebases segments");

    // Project round trip keeps volume and mute.
    Project::instance().clear();
    Project::instance().getTracks() = tracks;
    Project::instance().fromJson(Project::instance().toJson());
    const auto& loaded = Project::instance().getTracks();
    check(loaded[2].muted && std::abs(loaded[1].clips[0].volume - 0.5) < 1e-9 && std::abs(loaded[1].volume - 0.5) < 1e-9 &&
          std::abs(loaded[1].clips[0].fadeIn - 0.7) < 1e-9, "track mute/volume and clip volume/fades survive save/load");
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
    std::printf("info: mono 0.1 -> L %.4f R %.4f\n", buffer[24000 * 2], buffer[24000 * 2 + 1]);
    // libswresample's mono->stereo upmix uses the -3 dB centre level, the
    // same conversion FFmpeg applies to the exported soundtrack.
    check(std::abs(buffer[24000 * 2] - 0.0707f) < 0.005f && std::abs(buffer[24000 * 2 + 1] - buffer[24000 * 2]) < 1e-6f,
          "mono upmixed equally to both channels (-3 dB centre, as in export)");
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
    std::vector<float> out;
    const int rate = 48000;
    AudioEngine::renderOffline({segment("a", a, 0.0, 0.0, 1.0), segment("b", b, 0.5, 0.0, 1.0, 2.0f)}, rate, 0.0, rate * 2, out);
    check(std::abs(at(out, rate, 0.25, 0) - 0.2f) < 0.01f && std::abs(at(out, rate, 0.25, 1) + 0.2f) < 0.01f, "single clip plays");
    const float monoLevel = 0.1f * 0.70710678f * 2.0f; // gain 2 on an upmixed mono 0.1
    check(std::abs(at(out, rate, 0.75, 0) - (0.2f + monoLevel)) < 0.01f && std::abs(at(out, rate, 0.75, 1) - (-0.2f + monoLevel)) < 0.01f,
          "overlapping clips are summed with gain");
    check(std::abs(at(out, rate, 1.25, 0) - monoLevel) < 0.01f, "second clip continues after the first ends");
    check(std::abs(at(out, rate, 1.75, 0)) < 1e-6f, "gap after the last clip is silent");

    // Fades and track volume: the envelope is defined on the whole clip.
    {
        auto faded = segment("f", a, 0.0, 0.0, 1.0);
        faded.fadeIn = 0.5;
        faded.fadeOut = 0.25;
        faded.clipDuration = 1.0;
        AudioEngine::renderOffline({faded}, rate, 0.0, rate, out);
        check(std::abs(at(out, rate, 0.25, 0) - 0.1f) < 0.01f, "fade in: half level half-way through");
        check(std::abs(at(out, rate, 0.6, 0) - 0.2f) < 0.01f, "full level between the fades");
        check(std::abs(at(out, rate, 0.875, 0) - 0.1f) < 0.01f, "fade out: half level half-way through");
        // An export range starting mid-fade keeps the clip's envelope.
        const auto ranged = AudioTimeline::clipToRange({faded}, 0.25, 0.5);
        check(ranged.size() == 1 && std::abs(ranged[0].envelope(0.0) - 0.5) < 1e-9, "clipped segment keeps its fade position");
    }

    // Trim: sourceStart is honoured, sample accurately, from any timeline start.
    const std::string ramp = dir + "/ramp48k.wav";
    AudioEngine::renderOffline({segment("r", ramp, 1.0, 0.5, 1.0)}, rate, 0.9, rate / 2, out);
    check(std::abs(at(out, rate, 0.05, 0)) < 1e-6f, "silence before a clip starts");
    const float expected = (0.5f * rate + 0.1f * rate) / 96000.0f; // timeline 1.0 -> source 0.5
    check(std::abs(at(out, rate, 0.2, 0) - expected) < 2.0f / 96000.0f, "trimmed clip lands at the right source sample");

    // Starting mid-clip (seek) gives the same samples as playing through.
    std::vector<float> through;
    AudioEngine::renderOffline({segment("r", ramp, 0.0, 0.0, 2.0)}, rate, 0.0, rate * 2, through);
    std::vector<float> seeked;
    AudioEngine::renderOffline({segment("r", ramp, 0.0, 0.0, 2.0)}, rate, 1.3, rate / 4, seeked);
    check(std::abs(seeked[0] - through[static_cast<size_t>(1.3 * rate) * 2]) < 1e-6f, "seeking matches continuous playback");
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
    std::printf("info: device '%s' (%s) %.0f Hz %d ch, latency %.1f ms\n", status.deviceName.c_str(), status.hostApi.c_str(),
                status.sampleRate, status.channels, status.outputLatency * 1000.0);
    const std::string tone = dir + "/tone.wav";
    const int toneRate = 44100;
    const int toneFrames = static_cast<int>(toneRate * (seconds + 2.0));
    writeWav(tone, toneRate, 2, toneFrames, [](int frame, int) {
        return 0.2f * std::sin(2.0f * 3.14159265f * 440.0f * frame / 44100.0f);
    });
    engine.setTimeline({segment("tone", tone, 0.0, 0.0, seconds + 2.0)});
    engine.setPlayheadTime(0.0);
    const uint64_t callbacksBefore = engine.status().callbacks;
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
    status = engine.status();
    std::printf("info: wall %.3f s, audio clock %.3f s, first advance after %.0f ms, callbacks %llu, underruns %llu, peak %.3f\n",
                wall, clock, firstAdvance * 1000.0, static_cast<unsigned long long>(status.callbacks - callbacksBefore),
                static_cast<unsigned long long>(status.underruns), status.recentPeak);
    check(status.callbacks > callbacksBefore + 10, "device callbacks are running");
    check(status.audibleCallbacks > 10 && status.recentPeak > 0.1f, "non-silent audio reached the device callback");
    // Start-up delay (device warm-up + output latency) is reported; drift is
    // measured once playback is running: the audio clock must advance at
    // the same rate as real time.
    check(firstAdvance >= 0.0 && firstAdvance < 0.5, "audible playback starts within 0.5 s");
    if (anchorWall >= 0.0) {
        const double drift = (wall - anchorWall) - (clock - anchorClock);
        std::printf("info: drift over %.2f s: %.1f ms\n", wall - anchorWall, drift * 1000.0);
        check(std::abs(drift) < 0.02, "audio clock runs at real-time rate (drift < 20 ms)");
    }
    check(status.underruns == 0, "no underruns during playback");

    // Seek while playing: the clock restarts at the new position.
    engine.setPlayheadTime(5.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    const double afterSeek = engine.getPlayheadTime();
    check(afterSeek >= 5.0 && afterSeek < 5.45, "seek during playback restarts the clock there");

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
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) seconds = std::atof(argv[++i]);
    }
    testTimelineBuild();
    testReader(dir);
    testMixer(dir);
    testDevice(dir, seconds);
    std::printf(failures ? "%d FAILURE(S)\n" : "All audio tests passed\n", failures);
    return failures ? 1 : 0;
}
