// Editing-experience benchmarks: preview playback, seeking, scrubbing,
// timeline interaction and project open/save, measured on the real
// MainWindow. Results are CSV files in <outDir>; analysis lives in
// tests/editor/analyze_editor_bench.py.
//
//   editor_bench <mediaDir> <outDir> [scenario ...]
//   scenarios: open playback seek scrub params quality timeline save (default: all)
//
// Set Z_AUDIO_MUTED=1 so playback benchmarks don't play sound.

#include "editor_harness.h"

#include "core/appstate.h"
#include "core/logging.h"
#include "core/project.h"
#include "engine/glwidget.h"
#include "engine/pluginmanager.h"
#include "engine/videoengine.h"
#include "ui/components/timeline.h"
#include "ui/thememanager.h"

#include <QAction>
#include "media/exportencoder.h"
#include <QProgressDialog>
#include <QMessageBox>
#include <QLineEdit>
#include <QFileDialog>
#include <QDialog>
#include <QCheckBox>
#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QListWidget>
#include <QMouseEvent>
#include <QScreen>
#include <QTextStream>
#include <QWheelEvent>
#include <QPaintEvent>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <map>
#include <cmath>
#include <cstdio>
#include <random>

#include "stack_sampler.h"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#endif

namespace {

// Times every event dispatch on the UI thread; slow ones are recorded with the
// receiver and event type, which is how UI stalls are attributed.
class TimedApplication : public QApplication {
public:
    using QApplication::QApplication;
    struct Slow {
        qint64 startNs;
        qint64 endNs;
        double ms;
        QString receiver;
        int eventType;
        int depth;
    };
    std::vector<Slow> slow;
    QElapsedTimer clock;
    int depth = 0;
    // Start of the outermost event being dispatched on the UI thread (-1 when
    // idle); read by the diagnostic stack sampler to attribute samples.
    std::atomic<qint64> topEventStart{-1};
    // Paint census (diagnostic): which widgets repaint, and how much area.
    bool censusEnabled = false;
    struct CensusEntry {
        int paints = 0;
        double area = 0.0;
        double ms = 0.0;
    };
    std::map<QString, CensusEntry> census;
    static QString widgetPath(QObject* object) {
        QStringList parts;
        for (QObject* o = object; o && parts.size() < 4; o = o->parent()) {
            QString part = QString::fromLatin1(o->metaObject()->className());
            if (!o->objectName().isEmpty()) part += "#" + o->objectName();
            parts.prepend(part);
        }
        return parts.join(" > ");
    }
    bool notify(QObject* receiver, QEvent* event) override {
        // Only the UI thread is timed; other threads' event loops are not
        // what makes the editor feel frozen.
        if (QThread::currentThread() != thread()) return QApplication::notify(receiver, event);
        if (censusEnabled && event->type() == QEvent::UpdateRequest && depth == 0) {
            const qint64 u0 = clock.nsecsElapsed();
            ++depth;
            const bool result = QApplication::notify(receiver, event);
            --depth;
            CensusEntry& entry = census[QStringLiteral("<UpdateRequest total> ") + receiver->metaObject()->className()];
            entry.paints += 1;
            entry.ms += (clock.nsecsElapsed() - u0) / 1.0e6;
            return result;
        }
        if (censusEnabled && event->type() == QEvent::Paint && receiver->isWidgetType()) {
            const QRect r = static_cast<QPaintEvent*>(event)->rect();
            const qint64 p0 = clock.isValid() ? clock.nsecsElapsed() : 0;
            const bool result = QApplication::notify(receiver, event);
            CensusEntry& entry = census[widgetPath(receiver)];
            entry.paints += 1;
            entry.area += static_cast<double>(r.width()) * r.height();
            entry.ms += (clock.nsecsElapsed() - p0) / 1.0e6;
            return result;
        }
        if (!clock.isValid()) clock.start();
        const qint64 t0 = clock.nsecsElapsed();
        const bool outermost = depth == 0;
        if (outermost) topEventStart.store(t0, std::memory_order_relaxed);
        ++depth;
        const bool result = QApplication::notify(receiver, event);
        --depth;
        if (outermost) topEventStart.store(-1, std::memory_order_relaxed);
        const qint64 t1 = clock.nsecsElapsed();
        const double ms = (t1 - t0) / 1.0e6;
        if (ms > 30.0) {
            QString name = QString::fromLatin1(receiver->metaObject()->className());
            if (!receiver->objectName().isEmpty()) name += "/" + receiver->objectName();
            slow.push_back({t0, t1, ms, name, static_cast<int>(event->type()), depth});
        }
        return result;
    }
};

double processCpuSeconds() {
#ifdef _WIN32
    FILETIME creation, exitTime, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exitTime, &kernel, &user)) return 0.0;
    auto toSeconds = [](const FILETIME& t) {
        return (static_cast<double>(t.dwHighDateTime) * 4294967296.0 + t.dwLowDateTime) / 1.0e7;
    };
    return toSeconds(kernel) + toSeconds(user);
#else
    return 0.0;
#endif
}

class Csv {
public:
    Csv(const QString& path, const QString& header) : file(path) {
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            std::fprintf(stderr, "cannot write %s\n", path.toStdString().c_str());
        }
        out.setDevice(&file);
        out << header << "\n";
    }
    template <typename... Args>
    void row(const Args&... values) {
        QStringList cells;
        (cells << ... << cell(values));
        out << cells.join(',') << "\n";
        out.flush();
    }
private:
    QFile file;
    QTextStream out;
    static QString cell(const QString& v) { return v; }
    static QString cell(const char* v) { return QString::fromUtf8(v); }
    static QString cell(const std::string& v) { return QString::fromStdString(v); }
    static QString cell(double v) { return QString::number(v, 'f', 4); }
    static QString cell(int v) { return QString::number(v); }
    static QString cell(qint64 v) { return QString::number(v); }
    static QString cell(size_t v) { return QString::number(v); }
    static QString cell(bool v) { return v ? "1" : "0"; }
};

ProjectClip makeClip(const QString& file, const std::string& id, double sourceStart, double duration, double timelineStart) {
    ProjectClip clip;
    clip.id = id;
    clip.mediaId = "media_" + QFileInfo(file).completeBaseName().toStdString();
    clip.name = id;
    clip.filePath = QFileInfo(file).absoluteFilePath().toStdString();
    clip.sourceStart = sourceStart;
    clip.sourceDuration = duration;
    clip.timelineStart = timelineStart;
    return clip;
}

AppliedEffect makeEffect(const ShaderPlugin& plugin, const std::string& instanceId) {
    AppliedEffect effect;
    effect.instanceId = instanceId;
    effect.pluginId = plugin.id;
    effect.parameters = plugin.parameters;
    return effect;
}

// Plugins with at least one numeric parameter, excluding transitions.
std::vector<ShaderPlugin> usableEffects() {
    std::vector<ShaderPlugin> result;
    for (const auto& plugin : PluginManager::instance().getPlugins()) {
        if (QString::fromStdString(plugin.category).startsWith("Transitions", Qt::CaseInsensitive)) continue;
        if (plugin.parameters.empty()) continue;
        result.push_back(plugin);
    }
    std::sort(result.begin(), result.end(), [](const ShaderPlugin& a, const ShaderPlugin& b) { return a.id < b.id; });
    return result;
}

QString writeProject(const QString& path, const std::vector<TimelineTrack>& tracks) {
    Project::instance().clear();
    Project::instance().getTracks() = tracks;
    Project::instance().save(path.toStdString());
    Project::instance().clear();
    return path;
}

TimelineTrack videoTrack(int id) {
    TimelineTrack track;
    track.id = id;
    track.name = "Video " + std::to_string(id);
    track.type = TimelineTrackType::Video;
    return track;
}

struct Projects {
    QString small;   // one 720p30 clip (30 s)
    QString longClip; // the 21:57 source as one clip
    QString uhd;     // one 4K30 clip
    QString hfr;     // one 1080p60 clip
    QString large;   // 6 video tracks x 40 clips, effects and masks
};

Projects buildProjects(const QString& mediaDir, const QString& sourceVideo, const QString& projectDir) {
    Projects p;
    const QString clip720 = mediaDir + "/clip720_30s.mp4";
    const QString clip4k = mediaDir + "/clip4k_15s.mp4";
    const QString clip60 = mediaDir + "/clip1080p60_10s.mp4";

    {
        TimelineTrack t = videoTrack(1);
        t.clips.push_back(makeClip(clip720, "clip_720", 0.0, 29.0, 0.0));
        p.small = writeProject(projectDir + "/small.json", {t});
    }
    if (QFileInfo::exists(sourceVideo)) {
        TimelineTrack t = videoTrack(1);
        t.clips.push_back(makeClip(sourceVideo, "clip_long", 0.0, 1317.0, 0.0));
        p.longClip = writeProject(projectDir + "/long.json", {t});
    }
    {
        TimelineTrack t = videoTrack(1);
        t.clips.push_back(makeClip(clip4k, "clip_4k", 0.0, 14.5, 0.0));
        p.uhd = writeProject(projectDir + "/uhd.json", {t});
    }
    {
        TimelineTrack t = videoTrack(1);
        t.clips.push_back(makeClip(clip60, "clip_60", 0.0, 9.5, 0.0));
        p.hfr = writeProject(projectDir + "/hfr.json", {t});
    }
    {
        const auto effects = usableEffects();
        std::vector<TimelineTrack> tracks;
        const QString media[] = {clip720, clip60, clip720};
        int effectCursor = 0;
        for (int trackIndex = 0; trackIndex < 6; ++trackIndex) {
            TimelineTrack t = videoTrack(trackIndex + 1);
            double cursor = 0.0;
            for (int clipIndex = 0; clipIndex < 40; ++clipIndex) {
                const QString& file = media[(trackIndex + clipIndex) % 3];
                const double duration = 2.0 + (clipIndex % 3);
                ProjectClip clip = makeClip(file, "c" + std::to_string(trackIndex) + "_" + std::to_string(clipIndex),
                    std::fmod(clipIndex * 1.7, 5.0), duration, cursor);
                cursor += duration;
                const int effectCount = (clipIndex == 5 && trackIndex == 0) ? 20 : 2;
                for (int e = 0; e < effectCount && !effects.empty(); ++e) {
                    clip.effects.push_back(makeEffect(effects[effectCursor++ % effects.size()],
                        clip.id + "_fx" + std::to_string(e)));
                }
                clip.useClipEffects = true;
                if (clipIndex % 5 == 0) {
                    ClipMask mask;
                    mask.id = clip.id + "_mask";
                    mask.shapeType = MaskShapeType::Ellipse;
                    mask.scaleX = 0.5;
                    mask.scaleY = 0.5;
                    mask.posXCurve.insertKeyframe(0.0, 0.3);
                    mask.posXCurve.insertKeyframe(duration, 0.7);
                    clip.masks.push_back(mask);
                }
                t.clips.push_back(clip);
            }
            tracks.push_back(t);
        }
        p.large = writeProject(projectDir + "/large.json", tracks);
    }
    return p;
}

double fpsOfFirstClip() {
    const auto& tracks = Project::instance().getTracks();
    for (const auto& t : tracks) {
        for (const auto& c : t.clips) {
            const std::string mediaId = c.mediaId.empty() ? c.id : c.mediaId;
            return VideoEngine::instance().getFps(mediaId);
        }
    }
    return 0.0;
}

const ProjectClip* firstClip() {
    for (const auto& t : Project::instance().getTracks()) {
        if (!t.clips.empty()) return &t.clips.front();
    }
    return nullptr;
}

// Source time shown at timeline time t for a single clip project.
double sourceTimeAt(double timelineTime) {
    const ProjectClip* clip = firstClip();
    return clip ? clip->sourceStart + (timelineTime - clip->timelineStart) : timelineTime;
}

void writeHeartbeat(const EditorHarness& h, Csv& csv, const QString& scenario, qint64 originNs = 0) {
    const auto& gaps = h.heartbeatGapsMs();
    const auto& ends = h.heartbeatGapEndsNs();
    for (size_t i = 0; i < gaps.size(); ++i) {
        if (gaps[i] > 8.0) csv.row(scenario, gaps[i], (ends[i] - originNs) / 1.0e6);
    }
}

double percentile(std::vector<double> values, double p) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const size_t index = std::min(values.size() - 1, static_cast<size_t>(std::ceil(p * values.size())) - (p > 0 ? 1 : 0));
    return values[index];
}

// ---------------------------------------------------------------- scenarios

void benchOpen(EditorHarness& h, const Projects& p, const QString& outDir) {
    Csv csv(outDir + "/project_open.csv", "project,attempt,kind,open_ms,ok,tracks,clips,json_bytes,max_ui_gap_ms");
    const std::vector<std::pair<QString, QString>> projects = {
        {"small", p.small}, {"long", p.longClip}, {"large", p.large}};
    for (const auto& [name, path] : projects) {
        if (path.isEmpty()) continue;
        for (int attempt = 0; attempt < 6; ++attempt) {
            h.startHeartbeat();
            const qint64 t0 = h.nowNs();
            const bool ok = h.openProject(path);
            const double ms = (h.nowNs() - t0) / 1.0e6;
            h.stopHeartbeat();
            const auto& gaps = h.heartbeatGapsMs();
            const double maxGap = gaps.empty() ? 0.0 : *std::max_element(gaps.begin(), gaps.end());
            int clips = 0;
            for (const auto& t : Project::instance().getTracks()) clips += static_cast<int>(t.clips.size());
            csv.row(name, attempt, attempt == 0 ? "first_in_process" : "repeat", ms, ok,
                static_cast<int>(Project::instance().getTracks().size()), clips,
                static_cast<qint64>(QFileInfo(path).size()), maxGap);
            h.pump(200);
        }
    }
}

void benchPlayback(EditorHarness& h, const Projects& p, const QString& outDir, Csv& beats) {
    Csv summary(outDir + "/playback_runs.csv", "project,run,start_s,duration_s,fps,first_paint_ms,first_advance_ms,cpu_percent_of_one_core,max_ui_gap_ms,exact_hits,nearest_hits,sync_decodes,missing,sync_ms_total,sync_ms_max,cache_frames");
    struct Case { QString name; QString path; double start; double seconds; };
    std::vector<Case> cases = {
        {"720p30", p.small, 2.0, 10.0},
        {"2160p30", p.uhd, 1.0, 10.0},
        {"1080p60", p.hfr, 0.5, 8.0},
    };
    if (!p.longClip.isEmpty()) cases.push_back({"720p30_long_at_600s", p.longClip, 600.0, 10.0});
    const QString only = qEnvironmentVariable("Z_BENCH_ONLY");
    for (const auto& c : cases) {
        if (!only.isEmpty() && !c.name.contains(only)) continue;
        if (!h.openProject(c.path)) continue;
        const double fps = fpsOfFirstClip();
        for (int run = 0; run < 3; ++run) {
                        h.scrub(c.start);
            h.waitForPaint(0, [&](const EditorHarness::Paint& paint) {
                return EditorHarness::covers(paint.pts, sourceTimeAt(c.start), fps);
            }, 5000);
            h.pump(400);
            h.clearPaints();
            h.previewStats() = {};
            h.startHeartbeat();
            const double cpu0 = processCpuSeconds();
            const qint64 t0 = h.nowNs();
            h.togglePlayback();
            h.pump(static_cast<int>(c.seconds * 1000));
            h.togglePlayback();
            const double wall = (h.nowNs() - t0) / 1.0e9;
            const double cpu = (processCpuSeconds() - cpu0) / wall * 100.0;
            h.stopHeartbeat();
            h.pump(300);
            const QString tag = QString("%1_run%2").arg(c.name).arg(run);
            Csv raw(outDir + QString("/playback_paints_%1.csv").arg(tag), "t_ms,pts,timeline,playhead");
            double firstPaint = -1.0;
            double firstAdvance = -1.0;
            const double startPts = sourceTimeAt(c.start);
            for (const auto& paint : h.paints()) {
                const double t = (paint.ns - t0) / 1.0e6;
                raw.row(t, paint.pts, paint.timeline, paint.playhead);
                if (t >= 0 && firstPaint < 0) firstPaint = t;
                if (t >= 0 && firstAdvance < 0 && std::isfinite(paint.pts) && paint.pts > startPts + 0.5 / fps) firstAdvance = t;
            }
            const auto& gaps = h.heartbeatGapsMs();
            const double maxGap = gaps.empty() ? 0.0 : *std::max_element(gaps.begin(), gaps.end());
            const auto stats = h.previewStats();
            summary.row(c.name, run, c.start, c.seconds, fps, firstPaint, firstAdvance, cpu, maxGap,
                stats.exact, stats.nearest, stats.synchronous, stats.missing, stats.synchronousMsTotal,
                stats.synchronousMsMax, VideoEngine::instance().getCacheFrameCount());
            writeHeartbeat(h, beats, "playback_" + tag, t0);
        }
    }
}

void benchSeek(EditorHarness& h, const Projects& p, const QString& outDir, Csv& beats) {
    Csv csv(outDir + "/seek.csv", "project,kind,index,from_s,to_s,ui_block_ms,correct_frame_ms,ok");
    const std::vector<std::pair<QString, QString>> projects = {{"long", p.longClip}, {"2160p30", p.uhd}};
    const QString only = qEnvironmentVariable("Z_BENCH_SEEK_PROJECTS");
    for (const auto& [name, path] : projects) {
        if (!only.isEmpty() && !only.contains(name)) continue;
        if (path.isEmpty() || !h.openProject(path)) continue;
        const double fps = fpsOfFirstClip();
        const double duration = firstClip()->sourceDuration;
        std::mt19937 rng(42);
        std::uniform_real_distribution<double> anywhere(0.0, duration - 1.0);
                double from = 0.0;
        h.scrub(0.0);
        h.pump(300);
        h.startHeartbeat();
        auto seekTo = [&](const QString& kind, int index, double target) {
            const qint64 t0 = h.nowNs();
            h.scrub(target);
            const double blockMs = (h.nowNs() - t0) / 1.0e6;
            const qint64 at = h.waitForPaint(t0, [&](const EditorHarness::Paint& paint) {
                return EditorHarness::covers(paint.pts, sourceTimeAt(target), fps);
            }, 8000);
            csv.row(name, kind, index, from, target, blockMs, at < 0 ? -1.0 : (at - t0) / 1.0e6, at >= 0);
            from = target;
            h.pump(30);
        };
        for (int i = 0; i < 30; ++i) seekTo("random", i, anywhere(rng));
        for (int i = 0; i < 20; ++i) seekTo("nearby_+1s", i, std::min(duration - 1.0, from + 1.0));
        for (int i = 0; i < 30; ++i) seekTo("frame_step", i, from + 1.0 / fps);
        h.stopHeartbeat();
        writeHeartbeat(h, beats, "seek_" + name);
    }
}

void benchScrub(EditorHarness& h, const Projects& p, const QString& outDir, Csv& beats) {
    Csv csv(outDir + "/scrub.csv", "project,pass,event,target_s,handle_ms,correct_after_ms");
    const std::vector<std::pair<QString, QString>> projects = {{"720p30", p.small}, {"long", p.longClip}, {"2160p30", p.uhd}};
    for (const auto& [name, path] : projects) {
        if (path.isEmpty() || !h.openProject(path)) continue;
        const double fps = fpsOfFirstClip();
                Timeline* timeline = h.timeline();
        timeline->setDuration(std::max(10.0, Project::instance().getDuration() + 5.0));
        const double span = std::min(10.0, firstClip()->sourceDuration - 1.0);
        for (int pass = 0; pass < 3; ++pass) {
            const double base = pass == 0 ? 0.5 : (pass == 1 ? span * 0.2 : 0.5);
            h.startHeartbeat();
            QPoint pos = h.rulerPoint(base);
            QMouseEvent press(QEvent::MouseButtonPress, pos, timeline->mapToGlobal(pos), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(timeline, &press);
            const int steps = 90;
            for (int i = 1; i <= steps; ++i) {
                const double target = base + span * 0.8 * i / steps;
                pos = h.rulerPoint(target);
                const double actual = timeline->xToTime(pos.x());
                QMouseEvent move(QEvent::MouseMove, pos, timeline->mapToGlobal(pos), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                const qint64 t0 = h.nowNs();
                QApplication::sendEvent(timeline, &move);
                const double handle = (h.nowNs() - t0) / 1.0e6;
                const qint64 at = h.waitForPaint(t0, [&](const EditorHarness::Paint& paint) {
                    return EditorHarness::covers(paint.pts, sourceTimeAt(actual), fps);
                }, 2000);
                csv.row(name, pass, i, actual, handle, at < 0 ? -1.0 : (at - t0) / 1.0e6);
                // ~60 Hz pointer: wait out the rest of a 16 ms frame.
                const qint64 elapsed = (h.nowNs() - t0) / 1000000;
                if (elapsed < 16) h.pump(static_cast<int>(16 - elapsed));
            }
            QMouseEvent release(QEvent::MouseButtonRelease, pos, timeline->mapToGlobal(pos), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(timeline, &release);
            h.stopHeartbeat();
            writeHeartbeat(h, beats, QString("scrub_%1_pass%2").arg(name).arg(pass));
            h.pump(200);
        }
    }
}

void benchParams(EditorHarness& h, const Projects& p, const QString& outDir) {
    Csv csv(outDir + "/param_change.csv", "playing,index,handle_ms,next_paint_ms");
    if (!h.openProject(p.small)) return;
        // Put one effect with a numeric parameter on the clip through the real slot.
    const auto effects = usableEffects();
    if (effects.empty()) return;
    const ShaderPlugin plugin = effects.front();
    auto& clip = Project::instance().getTracks()[0].clips[0];
    clip.effects.push_back(makeEffect(plugin, "bench_fx"));
    clip.useClipEffects = true;
    h.selectClip(0, 0);
    h.refreshEffects();
    const ShaderParameter param = plugin.parameters.front();
    h.scrub(3.0);
    h.pump(300);
    for (int playing = 0; playing < 2; ++playing) {
        if (playing) h.togglePlayback();
        h.pump(300);
        for (int i = 0; i < 30; ++i) {
            const double value = param.minVal + (param.maxVal - param.minVal) * ((i % 10) / 10.0);
            const qint64 t0 = h.nowNs();
            h.parameterChanged(QString::fromStdString(plugin.id), QString::fromStdString(param.name), value);
            const double handle = (h.nowNs() - t0) / 1.0e6;
            const qint64 at = h.waitForPaint(t0, [](const EditorHarness::Paint&) { return true; }, 2000);
            csv.row(playing == 1, i, handle, at < 0 ? -1.0 : (at - t0) / 1.0e6);
            h.pump(40);
        }
        if (playing) h.togglePlayback();
    }
}

void benchQuality(EditorHarness& h, const Projects& p, const QString& outDir) {
    Csv csv(outDir + "/quality_switch.csv", "project,index,from_scale,to_scale,ui_block_ms,expected_width,paint_ms,ok");
    const std::vector<std::pair<QString, QString>> projects = {{"720p30", p.small}, {"2160p30", p.uhd}};
    for (const auto& [name, path] : projects) {
        if (!h.openProject(path)) continue;
                int nativeW = 0;
        int nativeH = 0;
        const ProjectClip* clip = firstClip();
        VideoEngine::instance().getVideoSize(clip->mediaId, nativeW, nativeH);
        h.scrub(4.0);
        h.pump(300);
        const int scales[] = {1, 2, 4, 1, 4, 2, 1};
        int previous = 1;
        for (int i = 1; i < 7; ++i) {
            const int scale = scales[i];
            const int index = scale == 1 ? 0 : (scale == 2 ? 1 : 2);
            const int expectedWidth = std::max(2, ((nativeW / scale) / 2) * 2);
            const qint64 t0 = h.nowNs();
            h.qualityCombo()->setCurrentIndex(index);
            const double block = (h.nowNs() - t0) / 1.0e6;
            const bool ok = h.waitUntil([&] { return h.gl()->getLastFrameWidth() == expectedWidth; }, 5000);
            csv.row(name, i, previous, scale, block, expectedWidth, (h.nowNs() - t0) / 1.0e6, ok);
            previous = scale;
            h.pump(200);
        }
        h.qualityCombo()->setCurrentIndex(0);
        h.pump(200);
    }
}

void benchTimeline(EditorHarness& h, const Projects& p, const QString& outDir, Csv& beats) {
    Csv csv(outDir + "/timeline_ops.csv", "op,index,handle_ms,settle_ms");
    if (!h.openProject(p.large)) return;
        Timeline* timeline = h.timeline();
    std::mt19937 rng(7);
    auto settle = [&](qint64 t0) {
        // Drain posted events (queued slots, paints) until the queue is idle.
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        timeline->repaint();
        h.gl()->repaint();
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        return (h.nowNs() - t0) / 1.0e6;
    };
    h.startHeartbeat();
    auto& tracks = Project::instance().getTracks();
    // Click-to-select random clips.
    for (int i = 0; i < 40; ++i) {
        const int ti = static_cast<int>(rng() % tracks.size());
        const int ci = static_cast<int>(rng() % 12); // stay in the visible part
        const qint64 t0 = h.nowNs();
        h.click(timeline, h.clipPoint(ti, ci));
        const double handle = (h.nowNs() - t0) / 1.0e6;
        csv.row("select_clip", i, handle, settle(t0));
    }
    // Clip with 20 effects (track 0, clip 5).
    for (int i = 0; i < 10; ++i) {
        h.click(timeline, h.clipPoint(1, 1));
        settle(h.nowNs());
        const qint64 t0 = h.nowNs();
        h.click(timeline, h.clipPoint(0, 5));
        const double handle = (h.nowNs() - t0) / 1.0e6;
        csv.row("select_clip_20_effects", i, handle, settle(t0));
    }
    // Inspector: select each effect in the active list.
    if (h.effectsList() && h.effectsList()->count() > 0) {
        for (int i = 0; i < 20; ++i) {
            QListWidgetItem* item = h.effectsList()->item(i % h.effectsList()->count());
            const qint64 t0 = h.nowNs();
            h.effectsList()->setCurrentItem(item);
            h.activeEffectSelected(item);
            const double handle = (h.nowNs() - t0) / 1.0e6;
            csv.row("open_inspector", i, handle, settle(t0));
        }
    }
    // Drag a clip: press, 12 moves, release.
    for (int i = 0; i < 10; ++i) {
        const int ti = 2 + (i % 3);
        QPoint pos = h.clipPoint(ti, 3);
        QMouseEvent press(QEvent::MouseButtonPress, pos, timeline->mapToGlobal(pos), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        qint64 t0 = h.nowNs();
        QApplication::sendEvent(timeline, &press);
        {
            const double handleMs = (h.nowNs() - t0) / 1.0e6;
            csv.row("drag_press", i, handleMs, settle(t0));
        }
        for (int m = 1; m <= 12; ++m) {
            pos += QPoint(3, 0);
            QMouseEvent move(QEvent::MouseMove, pos, timeline->mapToGlobal(pos), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            t0 = h.nowNs();
            QApplication::sendEvent(timeline, &move);
            {
            const double handleMs = (h.nowNs() - t0) / 1.0e6;
            csv.row("drag_move", i * 12 + m, handleMs, settle(t0));
        }
        }
        QMouseEvent release(QEvent::MouseButtonRelease, pos, timeline->mapToGlobal(pos), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        t0 = h.nowNs();
        QApplication::sendEvent(timeline, &release);
        {
            const double handleMs = (h.nowNs() - t0) / 1.0e6;
            csv.row("drag_release", i, handleMs, settle(t0));
        }
    }
    // Split at the playhead.
    QAction* cut = h.cutAction();
    for (int i = 0; i < 10; ++i) {
        const int ti = i % 6;
        const auto& clip = tracks[ti].clips[6 + i];
        h.selectClip(ti, 6 + i);
        h.scrub(clip.timelineStart + clip.sourceDuration * 0.5);
        settle(h.nowNs());
        const qint64 t0 = h.nowNs();
        cut->trigger();
        {
            const double handleMs = (h.nowNs() - t0) / 1.0e6;
            csv.row("split", i, handleMs, settle(t0));
        }
    }
    // Undo / redo.
    for (int i = 0; i < 10; ++i) {
        qint64 t0 = h.nowNs();
        h.undoAction()->trigger();
        {
            const double handleMs = (h.nowNs() - t0) / 1.0e6;
            csv.row("undo", i, handleMs, settle(t0));
        }
    }
    for (int i = 0; i < 10; ++i) {
        const qint64 t0 = h.nowNs();
        h.redoAction()->trigger();
        {
            const double handleMs = (h.nowNs() - t0) / 1.0e6;
            csv.row("redo", i, handleMs, settle(t0));
        }
    }
    // Zoom and scroll.
    for (int i = 0; i < 20; ++i) {
        const qint64 t0 = h.nowNs();
        (i % 2 ? h.zoomOutAction() : h.zoomInAction())->trigger();
        {
            const double handleMs = (h.nowNs() - t0) / 1.0e6;
            csv.row("zoom", i, handleMs, settle(t0));
        }
    }
    for (int i = 0; i < 20; ++i) {
        const QPoint pos(400, 60);
        QWheelEvent wheel(pos, timeline->mapToGlobal(pos), QPoint(), QPoint(0, i % 2 ? 120 : -120),
            Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        const qint64 t0 = h.nowNs();
        QApplication::sendEvent(timeline, &wheel);
        {
            const double handleMs = (h.nowNs() - t0) / 1.0e6;
            csv.row("wheel", i, handleMs, settle(t0));
        }
    }
    // Undo snapshot cost on this project (AppState::pushUndoState).
    for (int i = 0; i < 10; ++i) {
        const qint64 t0 = h.nowNs();
        AppState::instance().pushUndoState();
        csv.row("push_undo_state", i, (h.nowNs() - t0) / 1.0e6, 0.0);
    }
    h.stopHeartbeat();
    writeHeartbeat(h, beats, "timeline_ops");
}

// Diagnostic: which widgets repaint after each kind of timeline operation.
void benchPaintCensus(EditorHarness& h, const Projects& p, const QString& outDir, TimedApplication& app) {
    Csv csv(outDir + "/paint_census.csv", "op,widget,paints,area_px,paint_ms");
    if (!h.openProject(p.large)) return;
    Timeline* timeline = h.timeline();
    h.pump(500);
    auto measure = [&](const QString& op, const std::function<void()>& action) {
        h.pump(300);
        app.census.clear();
        app.censusEnabled = true;
        action();
        h.pump(250); // let queued updates paint
        app.censusEnabled = false;
        for (const auto& [path, entry] : app.census) {
            csv.row(op, QString(path).replace(',', ';'), entry.paints, entry.area, entry.ms);
        }
    };
    measure("idle", [] {});
    measure("select_clip", [&] { h.click(timeline, h.clipPoint(2, 3)); });
    measure("select_other_clip", [&] { h.click(timeline, h.clipPoint(3, 4)); });
    measure("drag_move", [&] {
        QPoint pos = h.clipPoint(2, 3);
        QMouseEvent press(QEvent::MouseButtonPress, pos, timeline->mapToGlobal(pos), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(timeline, &press);
        h.pump(100);
        app.census.clear();
        for (int m = 1; m <= 6; ++m) {
            pos += QPoint(3, 0);
            QMouseEvent move(QEvent::MouseMove, pos, timeline->mapToGlobal(pos), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(timeline, &move);
            h.pump(20);
        }
        app.censusEnabled = false;
        QMouseEvent release(QEvent::MouseButtonRelease, pos, timeline->mapToGlobal(pos), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(timeline, &release);
    });
    measure("split", [&] {
        auto& tracks = Project::instance().getTracks();
        const auto& clip = tracks[1].clips[6];
        h.selectClip(1, 6);
        h.scrub(clip.timelineStart + clip.sourceDuration * 0.5);
        h.pump(200);
        app.census.clear();
        h.cutAction()->trigger();
    });
    measure("undo", [&] { h.undoAction()->trigger(); });
    measure("zoom", [&] { h.zoomInAction()->trigger(); });
    measure("scrub", [&] { h.scrub(12.0); });
    measure("select_clip_20_effects", [&] { h.click(timeline, h.clipPoint(0, 5)); });
    if (h.effectsList() && h.effectsList()->count() > 1) {
        measure("open_inspector", [&] {
            QListWidgetItem* item = h.effectsList()->item(1);
            h.effectsList()->setCurrentItem(item);
            h.activeEffectSelected(item);
        });
    }
}

// Renders regions of the timeline to PNG files (used to check that paint
// optimisations leave the pixels unchanged) and times full repaints.
void benchTimelineGrab(EditorHarness& h, const Projects& p, const QString& outDir, const TimedApplication& app) {
    if (!h.openProject(p.large)) return;
    Timeline* timeline = h.timeline();
    h.click(timeline, h.clipPoint(2, 3)); // a selected clip
    h.scrub(7.3);
    h.pump(500);
    QDir().mkpath(outDir + "/timeline_grabs");
    Csv csv(outDir + "/timeline_grab.csv", "zoom_step,region,x,width,paint_ms");
    for (int zoomStep = 0; zoomStep < 3; ++zoomStep) {
        if (zoomStep == 1) h.zoomInAction()->trigger();
        if (zoomStep == 2) {
            h.zoomOutAction()->trigger();
            h.zoomOutAction()->trigger();
        }
        h.pump(200);
        const int w = timeline->width();
        const int hgt = timeline->height();
        const int regions[][2] = {{0, 1400}, {std::max(0, w / 2 - 700), 1400}, {std::max(0, w - 1400), 1400}, {333, 517}};
        for (int r = 0; r < 4; ++r) {
            const QRect rect(regions[r][0], 0, std::min(regions[r][1], w - regions[r][0]), hgt);
            const qint64 t0 = h.nowNs();
            const QPixmap image = timeline->grab(rect);
            csv.row(zoomStep, r, rect.x(), rect.width(), (h.nowNs() - t0) / 1.0e6);
            image.save(QString("%1/timeline_grabs/z%2_r%3.png").arg(outDir).arg(zoomStep).arg(r));
        }
    }
    // Repeated paints of the visible region, for profiling (Z_BENCH_SAMPLE=1).
    Csv window(outDir + "/timeline_grab_window.csv", "start_ns,end_ns,paints,mean_ms");
    const QRect visible(0, 0, std::min(1400, timeline->width()), timeline->height());
    // Sampler timestamps use the application's clock.
    const qint64 start = app.clock.nsecsElapsed();
    for (int i = 0; i < 300; ++i) timeline->grab(visible);
    const qint64 end = app.clock.nsecsElapsed();
    window.row(start, end, 300, (end - start) / 300.0e6);
}

void benchSave(EditorHarness& h, const Projects& p, const QString& outDir) {
    Csv csv(outDir + "/project_save.csv", "project,index,save_ms,to_json_ms,bytes,ok");
    const std::vector<std::pair<QString, QString>> projects = {{"small", p.small}, {"large", p.large}};
    for (const auto& [name, path] : projects) {
        if (!h.openProject(path)) continue;
        const QString target = outDir + QString("/saved_%1.json").arg(name);
        for (int i = 0; i < 10; ++i) {
            qint64 t0 = h.nowNs();
            const QByteArray json = QJsonDocument(Project::instance().toJson()).toJson(QJsonDocument::Compact);
            const double toJson = (h.nowNs() - t0) / 1.0e6;
            t0 = h.nowNs();
            const bool ok = h.saveProjectTo(target);
            csv.row(name, i, (h.nowNs() - t0) / 1.0e6, toJson, static_cast<qint64>(json.size()), ok);
        }
    }
}


#ifdef _WIN32
int processThreadCount() {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return -1;
    THREADENTRY32 entry;
    entry.dwSize = sizeof(entry);
    int count = 0;
    const DWORD pid = GetCurrentProcessId();
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID == pid) ++count;
        } while (Thread32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return count;
}
#endif

// Long session: playback, seeks, scrubs, edits with undo, parameter changes,
// quality switches and autosaves in a loop, sampling resources every 30 s.
void benchSoak(EditorHarness& h, const Projects& p, const QString& outDir) {
    const double minutes = qEnvironmentVariableIsSet("Z_SOAK_MINUTES") ? qEnvironmentVariable("Z_SOAK_MINUTES").toDouble() : 10.0;
    Csv csv(outDir + "/soak.csv", "elapsed_s,cycles,private_mb,working_set_mb,handles,threads,cache_frames,max_ui_gap_ms,ui_gaps_over_100ms,exact,late,sync,deferred,watchdog");
    std::mt19937 rng(99);
    QElapsedTimer total;
    total.start();
    qint64 nextSample = 0;
    int cycles = 0;
    h.startHeartbeat();
    const auto effects = usableEffects();
    while (total.elapsed() < minutes * 60000.0) {
        const bool useLarge = cycles % 2 == 0;
        if (!h.openProject(useLarge ? p.large : (p.longClip.isEmpty() ? p.small : p.longClip))) break;
        const double length = std::max(5.0, Project::instance().getDuration() - 5.0);
        std::uniform_real_distribution<double> anywhere(0.0, length);
        // Playback from a random position.
        h.scrub(anywhere(rng));
        h.togglePlayback();
        h.pump(4000);
        h.togglePlayback();
        // Paused seeks.
        for (int i = 0; i < 15; ++i) {
            h.scrub(anywhere(rng));
            h.pump(60);
        }
        // Scrub drag on the ruler.
        Timeline* timeline = h.timeline();
        QPoint pos = h.rulerPoint(std::min(length, 2.0));
        QMouseEvent press(QEvent::MouseButtonPress, pos, timeline->mapToGlobal(pos), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(timeline, &press);
        for (int i = 0; i < 30; ++i) {
            pos += QPoint(4, 0);
            QMouseEvent move(QEvent::MouseMove, pos, timeline->mapToGlobal(pos), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(timeline, &move);
            h.pump(16);
        }
        QMouseEvent release(QEvent::MouseButtonRelease, pos, timeline->mapToGlobal(pos), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(timeline, &release);
        // Edit + undo/redo, parameter change, quality switch.
        h.selectClip(0, 0);
        const auto& clip = Project::instance().getTracks()[0].clips[0];
        h.scrub(clip.timelineStart + clip.sourceDuration * 0.5);
        h.cutAction()->trigger();
        h.undoAction()->trigger();
        h.redoAction()->trigger();
        if (!Project::instance().getTracks()[0].clips[0].effects.empty()) {
            const auto& effect = Project::instance().getTracks()[0].clips[0].effects.front();
            if (!effect.parameters.empty()) {
                const auto& param = effect.parameters.front();
                h.parameterChanged(QString::fromStdString(effect.pluginId), QString::fromStdString(param.name),
                    param.minVal + (param.maxVal - param.minVal) * (cycles % 10) / 10.0);
            }
        }
        h.qualityCombo()->setCurrentIndex(1);
        h.pump(150);
        h.qualityCombo()->setCurrentIndex(0);
        h.pump(150);
        h.runAutosave();
        h.pump(100);
        ++cycles;
        if (total.elapsed() >= nextSample) {
            nextSample = total.elapsed() + 30000;
            double privateMb = 0.0;
            double workingSetMb = 0.0;
            long handles = -1;
            int threads = -1;
#ifdef _WIN32
            PROCESS_MEMORY_COUNTERS_EX counters{};
            if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
                privateMb = counters.PrivateUsage / 1048576.0;
                workingSetMb = counters.WorkingSetSize / 1048576.0;
            }
            DWORD handleCount = 0;
            if (GetProcessHandleCount(GetCurrentProcess(), &handleCount)) handles = static_cast<long>(handleCount);
            threads = processThreadCount();
#endif
            const auto& gaps = h.heartbeatGapsMs();
            const double maxGap = gaps.empty() ? 0.0 : *std::max_element(gaps.begin(), gaps.end());
            const int over100 = static_cast<int>(std::count_if(gaps.begin(), gaps.end(), [](double g) { return g > 100.0; }));
            const auto stats = h.previewStats();
            csv.row(total.elapsed() / 1000.0, cycles, privateMb, workingSetMb, static_cast<qint64>(handles), threads,
                VideoEngine::instance().getCacheFrameCount(), maxGap, over100, stats.exact, stats.nearest,
                stats.synchronous, stats.deferred, stats.watchdogDecodes);
            h.startHeartbeat(); // per-interval UI gap statistics
        }
    }
    h.stopHeartbeat();
}


// Full-length export through the real dialogs (settings dialog, file
// dialog, progress, completion message) with the 21:57 source.
void benchFullExport(EditorHarness& h, const Projects& p, const QString& outDir, const TimedApplication& app) {
    if (p.longClip.isEmpty() || !h.openProject(p.longClip)) return;
    Csv csv(outDir + "/full_export.csv", "encoder,output,seconds,frames_expected,dialogs");
    const QString encoderName = qEnvironmentVariable("Z_FULL_EXPORT_ENCODER", "nvenc");
    const int encoderValue = encoderName == "x264" ? static_cast<int>(ExportEncoder::X264) : static_cast<int>(ExportEncoder::Nvenc);
    // Z_FULL_EXPORT_SECONDS: export only [60 s, 60 s + N) through the In/Out
    // range option (quicker comparisons of the dialog path).
    const double partialSeconds = qEnvironmentVariable("Z_FULL_EXPORT_SECONDS").toDouble();
    const QString output = outDir + QString("/full_export_%1%2.mp4").arg(encoderName,
        partialSeconds > 0.0 ? QString("_%1s").arg(partialSeconds) : QString());
    QFile::remove(output);
    h.setDialogHandler([&](QWidget* modal) {
        if (auto* fileDialog = qobject_cast<QFileDialog*>(modal)) {
            fileDialog->setDirectory(QFileInfo(output).absolutePath());
            if (auto* nameEdit = fileDialog->findChild<QLineEdit*>("fileNameEdit")) nameEdit->setText(QFileInfo(output).fileName());
            QMetaObject::invokeMethod(fileDialog, "accept", Qt::QueuedConnection);
            return true;
        }
        if (qobject_cast<QProgressDialog*>(modal)) return true;
        if (auto* box = qobject_cast<QMessageBox*>(modal)) {
            if (box->windowTitle() == "Export Complete") {
                for (QAbstractButton* button : box->buttons()) {
                    if (box->buttonRole(button) == QMessageBox::RejectRole) {
                        button->click();
                        return true;
                    }
                }
            }
            return false;
        }
        if (auto* dialog = qobject_cast<QDialog*>(modal)) {
            if (dialog->windowTitle() != "Export Video") return false;
            for (QComboBox* combo : dialog->findChildren<QComboBox*>()) {
                if (combo->itemText(0).startsWith("Auto")) combo->setCurrentIndex(combo->findData(encoderValue));
                if (combo->itemText(0).startsWith("Source")) combo->setCurrentIndex(0);
                if (combo->itemText(0).startsWith("Entire")) combo->setCurrentIndex(partialSeconds > 0.0 ? 1 : 0);
            }
            for (QCheckBox* box : dialog->findChildren<QCheckBox*>()) {
                if (box->text().contains("Audio")) box->setChecked(true);
                if (box->text().contains("transparency")) box->setChecked(false);
            }
            dialog->accept();
            return true;
        }
        return false;
    });
    h.setDialogPolicy(EditorHarness::DialogPolicy::Accept);
    h.clearDialogLog();
    if (partialSeconds > 0.0) {
        h.setMarks(60.0, 60.0 + partialSeconds);
    } else {
        h.setMarks(-1.0, -1.0);
    }
    QElapsedTimer timer;
    timer.start();
    const qint64 appStart = app.clock.nsecsElapsed();
    h.exportVideo();
    const qint64 appEnd = app.clock.nsecsElapsed();
    const double seconds = timer.elapsed() / 1000.0;
    {
        Csv window(outDir + "/full_export_window.csv", "start_ns,end_ns");
        window.row(appStart, appEnd);
    }
    h.setDialogHandler({});
    h.setDialogPolicy(EditorHarness::DialogPolicy::Discard);
    const double exportedSeconds = partialSeconds > 0.0 ? partialSeconds : Project::instance().getDuration();
    csv.row(encoderName, output, seconds, static_cast<qint64>(std::llround(exportedSeconds * fpsOfFirstClip())),
        h.dialogLog().join(" | ").replace(',', ';'));
}

} // namespace

int main(int argc, char** argv) {
    QApplication::setOrganizationName("Z-Creative");
    QApplication::setApplicationName("Z-EditorBench"); // separate settings/app data from the real app
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs); // file dialogs the harness can drive
    TimedApplication app(argc, argv);
    if (!app.clock.isValid()) app.clock.start();
    AppLogging::install(); // same message handler and log file as the app
    // Diagnostic stack sampling of the UI thread (attribution only).
    StackSampler sampler;
    const bool sampling = qEnvironmentVariableIntValue("Z_BENCH_SAMPLE") == 1;
    if (sampling && !sampler.start(&app.clock, &app.topEventStart)) {
        std::fprintf(stderr, "[editor_bench] stack sampler unavailable\n");
    }
    if (argc < 3) {
        std::fprintf(stderr, "usage: editor_bench <mediaDir> <outDir> [scenario ...]\n");
        return 2;
    }
    const QString mediaDir = QFileInfo(argv[1]).absoluteFilePath();
    const QString outDir = QFileInfo(argv[2]).absoluteFilePath();
    QDir().mkpath(outDir);
    QStringList scenarios;
    for (int i = 3; i < argc; ++i) scenarios << argv[i];
    auto wants = [&](const QString& name) { return scenarios.isEmpty() || scenarios.contains(name); };
    const QString sourceVideo = qEnvironmentVariable("Z_BENCH_SOURCE_VIDEO",
        "C:/Users/melon/Videos/2026-11-06 16-42-25.mp4");

    ThemeManager::instance().initialize(app);
    MainWindow window;
    window.resize(1600, 900);
    window.setAttribute(Qt::WA_ShowWithoutActivating);
    window.show();
    EditorHarness h(window);
    h.setDialogPolicy(EditorHarness::DialogPolicy::Discard);
    h.pump(1500);

    const QString projectDir = outDir + "/projects";
    QDir().mkpath(projectDir);
    const Projects projects = buildProjects(mediaDir, sourceVideo, projectDir);

    {
        Csv env(outDir + "/environment.csv", "key,value");
        env.row("screen_refresh_hz", QApplication::primaryScreen() ? QApplication::primaryScreen()->refreshRate() : 0.0);
        env.row("device_pixel_ratio", QApplication::primaryScreen() ? QApplication::primaryScreen()->devicePixelRatio() : 0.0);
        env.row("window_w", window.width());
        env.row("window_h", window.height());
        env.row("preview_w", h.gl()->width());
        env.row("preview_h", h.gl()->height());
    }
    Csv beats(outDir + "/ui_gaps.csv", "scenario,gap_ms,gap_end_ms");
    auto stage = [](const char* name) {
        std::fprintf(stderr, "[editor_bench] %s\n", name);
        std::fflush(stderr);
    };
    if (wants("open")) stage("open");
    if (wants("open")) benchOpen(h, projects, outDir);
    if (wants("playback")) stage("playback");
    if (wants("playback")) benchPlayback(h, projects, outDir, beats);
    if (wants("seek")) stage("seek");
    if (wants("seek")) benchSeek(h, projects, outDir, beats);
    if (wants("scrub")) stage("scrub");
    if (wants("scrub")) benchScrub(h, projects, outDir, beats);
    if (wants("params")) stage("params");
    if (wants("params")) benchParams(h, projects, outDir);
    if (wants("quality")) stage("quality");
    if (wants("quality")) benchQuality(h, projects, outDir);
    if (wants("timeline")) stage("timeline");
    if (wants("timeline")) benchTimeline(h, projects, outDir, beats);
    if (scenarios.contains("paintcensus")) benchPaintCensus(h, projects, outDir, app);
    if (scenarios.contains("timelinegrab")) benchTimelineGrab(h, projects, outDir, app);
    if (scenarios.contains("fullexport")) stage("fullexport");
    if (scenarios.contains("fullexport")) benchFullExport(h, projects, outDir, app);
    if (scenarios.contains("soak")) stage("soak");
    if (scenarios.contains("soak")) benchSoak(h, projects, outDir);
    if (wants("save")) stage("save");
    if (wants("save")) benchSave(h, projects, outDir);
    {
        Csv slowEvents(outDir + "/slow_events.csv", "end_ms,duration_ms,receiver,event_type,depth,start_ns");
        for (const auto& e : app.slow) slowEvents.row(e.endNs / 1.0e6, e.ms, e.receiver, e.eventType, e.depth, e.startNs);
    }
    if (sampling) {
        sampler.stop();
        sampler.write(outDir);
        std::fprintf(stderr, "[editor_bench] %zu stack samples\n", sampler.sampleCount());
    }
    {
        Csv dialogs(outDir + "/dialogs.csv", "dialog");
        for (const QString& d : h.dialogLog()) dialogs.row(QString(d).replace(',', ';').replace('\n', ' '));
    }
    // Leave without a save prompt: the benchmark projects are disposable.
    h.markSaved();
    std::printf("editor_bench done: %s\n", outDir.toStdString().c_str());
    return 0;
}
