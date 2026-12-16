#include "core/edl.h"

#include "core/audiotransitions.h"
#include "core/project.h"

#include <QFileInfo>

#include <algorithm>
#include <cmath>
#include <tuple>

namespace Edl {

QString timecode(double seconds, int fps) {
    fps = std::max(1, fps);
    const long long frames = std::llround(std::max(0.0, seconds) * fps);
    const long long totalSeconds = frames / fps;
    return QString("%1:%2:%3:%4")
        .arg(totalSeconds / 3600, 2, 10, QChar('0'))
        .arg((totalSeconds / 60) % 60, 2, 10, QChar('0'))
        .arg(totalSeconds % 60, 2, 10, QChar('0'))
        .arg(frames % fps, 2, 10, QChar('0'));
}

namespace {

struct Event {
    double recordIn = 0.0;
    int channelOrder = 0;      // V before A, A2, ...
    QStringList lines;         // the event line, then M2 and comment lines
};

// "001  AX       V     C        00:00:01:00 00:00:03:00 00:00:00:00 00:00:02:00"
QString eventLine(const QString& reel, const QString& channel, double srcIn, double srcOut, double recIn, double recOut, int fps) {
    return QString("%1  %2 %3 %4 %5 %6 %7 %8 %9")
        .arg(QStringLiteral("###"))
        .arg(reel.leftJustified(8, ' ', true))
        .arg(channel.leftJustified(5, ' ', true))
        .arg(QStringLiteral("C   "))
        .arg(QStringLiteral("   "))
        .arg(timecode(srcIn, fps), timecode(srcOut, fps), timecode(recIn, fps), timecode(recOut, fps));
}

// "M2   AX       060.0                00:00:01:00": speed in frames per second.
QString motionLine(const QString& reel, double framesPerSecond, double entry, int fps) {
    QString speed = QString::number(std::abs(framesPerSecond), 'f', 1).rightJustified(5, '0');
    if (framesPerSecond < 0.0) speed = "-" + QString::number(std::abs(framesPerSecond), 'f', 1).rightJustified(4, '0');
    return QString("M2   %1 %2%3%4").arg(reel.leftJustified(8, ' ', true), speed, QString(16, ' '), timecode(entry, fps));
}

QString transitionName(const ProjectTransition& transition) {
    if (const auto* audio = AudioTransitions::find(transition.pluginId)) return QString::fromUtf8(audio->name);
    if (const ShaderPlugin* plugin = PluginManager::instance().findPlugin(transition.pluginId)) {
        return QString::fromStdString(plugin->name);
    }
    return QString::fromStdString(transition.pluginId);
}

} // namespace

Result exportCmx3600(const std::vector<TimelineTrack>& tracks, const Options& options) {
    Result result;
    const int fps = std::max(1, static_cast<int>(std::lround(options.fps > 0.0 ? options.fps : 30.0)));
    if (options.fps > 0.0 && std::abs(options.fps - fps) > 1e-3) {
        result.notes << QString("%1 fps is written as %2 fps non-drop-frame timecode.").arg(options.fps, 0, 'f', 3).arg(fps);
    }
    // The tracks: one video, up to four audio.
    int video = options.videoTrack;
    if (video < 0 || video >= static_cast<int>(tracks.size()) || tracks[static_cast<size_t>(video)].type != TimelineTrackType::Video) {
        video = -1;
        for (int t = 0; t < static_cast<int>(tracks.size()) && video < 0; ++t) {
            if (tracks[static_cast<size_t>(t)].type == TimelineTrackType::Video) video = t;
        }
    }
    std::vector<int> audio;
    for (int index : options.audioTracks) {
        if (index >= 0 && index < static_cast<int>(tracks.size()) &&
            tracks[static_cast<size_t>(index)].type == TimelineTrackType::Audio && audio.size() < 4) {
            audio.push_back(index);
        }
    }
    if (options.audioTracks.empty()) {
        for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
            if (tracks[static_cast<size_t>(t)].type != TimelineTrackType::Audio) continue;
            if (audio.size() == 4) {
                result.notes << "CMX 3600 holds four audio channels: audio tracks after the fourth are left out.";
                break;
            }
            audio.push_back(t);
        }
    }
    int videoTracks = 0;
    for (const TimelineTrack& track : tracks) videoTracks += track.type == TimelineTrackType::Video ? 1 : 0;
    if (videoTracks > 1) {
        result.notes << QString("CMX 3600 holds one video track: only \"%1\" is exported.")
                            .arg(video >= 0 ? QString::fromStdString(tracks[static_cast<size_t>(video)].name) : QString());
    }

    std::vector<Event> events;
    int skippedGenerated = 0;
    int ramps = 0;
    const auto addTrack = [&](int trackIndex, const QString& channel, int order) {
        const TimelineTrack& track = tracks[static_cast<size_t>(trackIndex)];
        for (const ProjectClip& clip : track.clips) {
            if (!clip.enabled || clip.sourceDuration <= 1e-6) continue;
            const double recIn = clip.timelineStart;
            const double recOut = clip.timelineStart + clip.sourceDuration;
            Event event;
            event.recordIn = recIn;
            event.channelOrder = order;
            if (!clip.generator.empty()) {
                const bool black = clip.generator == "color" &&
                    clip.generatorSettings.value("color").toString().compare("#000000", Qt::CaseInsensitive) == 0;
                if (!black) {
                    ++skippedGenerated;
                    continue;
                }
                event.lines << eventLine("BL", channel, 0.0, clip.sourceDuration, recIn, recOut, fps);
                events.push_back(std::move(event));
                continue;
            }
            const ClipTimeMap map = clip.timeMap();
            const double entry = map.sourceAt(0.0); // the first frame shown
            // Motion events keep the record length on the source side; the
            // M2 line says how fast the source plays.
            event.lines << eventLine("AX", channel, entry, entry + clip.sourceDuration, recIn, recOut, fps);
            if (!map.identity()) {
                double speed = map.hold() ? 0.0 : map.sourceSpan() / clip.sourceDuration;
                if (map.reversed()) speed = -speed;
                if (map.isRamp()) ++ramps;
                event.lines << motionLine("AX", speed * fps, entry, fps);
            }
            const QString name = QFileInfo(QString::fromStdString(clip.filePath)).fileName();
            event.lines << QString("* FROM CLIP NAME: %1").arg(name.isEmpty() ? QString::fromStdString(clip.name) : name);
            event.lines << QString("* SOURCE FILE: %1").arg(QString::fromStdString(clip.filePath));
            for (const ProjectTransition& transition : track.transitions) {
                if (transition.leftClipId != clip.id) continue;
                event.lines << QString("* TRANSITION: %1 %2 s at %3 (written as a cut)")
                                   .arg(transitionName(transition)).arg(transition.duration, 0, 'f', 2)
                                   .arg(timecode(transition.cutTime, fps));
            }
            events.push_back(std::move(event));
        }
    };
    if (video >= 0) addTrack(video, "V", 0);
    const QStringList channels = {"A", "A2", "A3", "A4"};
    for (size_t i = 0; i < audio.size(); ++i) addTrack(audio[i], channels[static_cast<int>(i)], static_cast<int>(i) + 1);
    std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
        return std::tie(a.recordIn, a.channelOrder) < std::tie(b.recordIn, b.channelOrder);
    });
    if (skippedGenerated > 0) {
        result.notes << QString("%1 generated clip%2 (titles, shapes, mattes) left out: an EDL only lists media.")
                            .arg(skippedGenerated).arg(skippedGenerated == 1 ? "" : "s");
    }
    if (ramps > 0) result.notes << QString("%1 speed ramp%2 written as the average speed.").arg(ramps).arg(ramps == 1 ? "" : "s");

    QStringList out;
    out << QString("TITLE: %1").arg(options.title.isEmpty() ? QString("Sequence") : options.title.left(70));
    out << "FCM: NON-DROP FRAME";
    out << QString();
    int number = 0;
    for (Event& event : events) {
        ++number;
        event.lines[0].replace(0, 3, QString("%1").arg(number, 3, 10, QChar('0')));
        out << event.lines;
        out << QString();
    }
    result.events = number;
    result.text = out.join("\r\n");
    return result;
}

} // namespace Edl
