// Functional tests on the real MainWindow: recovery after a crash, autosave,
// saving and backups, damaged projects, missing media, undo/redo, the real
// export dialog (encoders, cancel, failure, A/V sync), invalid data and
// shutdown during background work.
//
// Test media is generated with the FFmpeg CLI into a temporary folder; the
// test skips (exit 0 with [SKIP]) when FFmpeg is not available.

#include "editor_harness.h"

#include "core/appstate.h"
#include "core/logging.h"
#include "core/project.h"
#include "core/recovery.h"
#include "core/shortcutmanager.h"
#include "engine/audioengine.h"
#include <QPushButton>
#include "engine/glwidget.h"
#include "engine/pluginmanager.h"
#include "engine/videodecoder.h"
#include "engine/videoengine.h"
#include "engine/yolomodel.h"
#include "media/exportencoder.h"
#include "ui/components/timeline.h"
#include "ui/thememanager.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileDialog>
#include <QJsonArray>
#include <QInputDialog>
#include <QLabel>
#include <QProgressBar>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QProcess>
#include <QProgressDialog>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <random>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace {

int failures = 0;
int failuresAtLastResult = 0;

#define CHECK(condition, what)                                                                 \
    do {                                                                                       \
        if (!(condition)) {                                                                    \
            ++failures;                                                                        \
            std::printf("[FAIL] %s (%s:%d): %s\n", what, __FILE__, __LINE__, #condition);       \
            std::fflush(stdout);                                                               \
        }                                                                                      \
    } while (0)

// Reports a test's result: PASS only if none of its CHECKs failed.
void pass(const char* name) {
    const int failed = failures - failuresAtLastResult;
    failuresAtLastResult = failures;
    if (failed == 0) {
        std::printf("[PASS] %s\n", name);
    } else {
        std::printf("[FAIL] %s (%d failed check(s))\n", name, failed);
    }
    std::fflush(stdout);
}

bool ffmpeg(const QStringList& args, QByteArray* output = nullptr, int timeoutMs = 120000) {
    QProcess process;
    process.start("ffmpeg", QStringList{"-v", "error", "-y"} + args);
    if (!process.waitForStarted(5000) || !process.waitForFinished(timeoutMs)) return false;
    if (output) *output = process.readAllStandardOutput();
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

QJsonObject ffprobe(const QString& file) {
    QProcess process;
    process.start("ffprobe", {"-v", "error", "-count_frames", "-show_entries",
        "stream=codec_type,codec_name,nb_read_frames,duration,width,height,color_space,color_primaries,color_transfer,color_range,r_frame_rate:format=duration",
        "-of", "json", file});
    if (!process.waitForFinished(120000)) return {};
    return QJsonDocument::fromJson(process.readAllStandardOutput()).object();
}

QByteArray fileHash(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256).toHex();
}

QJsonObject projectJson() {
    return Project::instance().toJson();
}

qint64 privateBytes() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
        return static_cast<qint64>(counters.PrivateUsage);
    }
#endif
    return 0;
}

struct Media {
    QString flash;     // 6 s, 640x360@30, black with a white flash + beep at 2.0 s
    QString tone;      // 6 s, 640x360@30, colour bars + continuous tone
    QString corrupt;   // random bytes with an .mp4 name
};

bool makeMedia(const QString& dir, Media& media) {
    media.flash = dir + "/flash.mp4";
    media.tone = dir + "/tone.mp4";
    media.corrupt = dir + "/corrupt.mp4";
    const bool ok = ffmpeg({"-f", "lavfi", "-i",
            "color=c=black:s=640x360:r=30:d=6,drawbox=enable='between(t,2,2.1)':c=white:t=fill",
            "-f", "lavfi", "-i", "aevalsrc='0.6*sin(2*PI*1000*t)*between(t,2,2.1)':s=48000:d=6",
            "-c:v", "libx264", "-preset", "veryfast", "-g", "15", "-pix_fmt", "yuv420p",
            "-c:a", "aac", "-shortest", media.flash}) &&
        ffmpeg({"-f", "lavfi", "-i", "testsrc2=s=640x360:r=30:d=6", "-f", "lavfi", "-i", "sine=f=440:r=48000:d=6",
            "-c:v", "libx264", "-preset", "veryfast", "-g", "15", "-pix_fmt", "yuv420p", "-c:a", "aac", "-shortest", media.tone});
    QFile corrupt(media.corrupt);
    if (corrupt.open(QIODevice::WriteOnly)) {
        std::mt19937 rng(5);
        QByteArray bytes(256 * 1024, 0);
        for (char& b : bytes) b = static_cast<char>(rng());
        corrupt.write(bytes);
    }
    return ok;
}

ProjectClip clip(const QString& file, const std::string& id, double sourceStart, double duration, double timelineStart) {
    ProjectClip c;
    c.id = id;
    c.mediaId = "m_" + QFileInfo(file).completeBaseName().toStdString();
    c.name = id;
    c.filePath = QFileInfo(file).absoluteFilePath().toStdString();
    c.sourceStart = sourceStart;
    c.sourceDuration = duration;
    c.timelineStart = timelineStart;
    return c;
}

TimelineTrack track(int id, TimelineTrackType type = TimelineTrackType::Video) {
    TimelineTrack t;
    t.id = id;
    t.type = type;
    t.name = (type == TimelineTrackType::Video ? "Video " : "Audio ") + std::to_string(id);
    return t;
}

QString writeProjectFile(const QString& path, std::vector<TimelineTrack> tracks) {
    Project::instance().clear();
    Project::instance().getTracks() = std::move(tracks);
    Project::instance().save(path.toStdString());
    Project::instance().clear();
    return path;
}

QString standardProject(const QString& dir, const Media& media) {
    TimelineTrack v = track(1);
    v.clips.push_back(clip(media.tone, "a", 0.0, 3.0, 0.0));
    v.clips.push_back(clip(media.flash, "b", 0.0, 6.0, 3.0));
    return writeProjectFile(dir + "/standard.json", {v});
}

// ------------------------------------------------------------ crash child

int runCrashChild(const QString& workDir) {
    MainWindow window;
    window.resize(1200, 800);
    window.show();
    EditorHarness h(window);
    h.setDialogPolicy(EditorHarness::DialogPolicy::Discard);
    h.pump(500);
    if (!h.openProject(workDir + "/project.json")) return 10;
    // An edit: split the first clip at 1.0 s.
    h.selectClip(0, 0);
    h.scrub(1.0);
    h.cutAtPlayhead();
    h.pump(200);
    const QJsonObject expected = projectJson();
    {
        QFile out(workDir + "/expected.json");
        if (!out.open(QIODevice::WriteOnly)) return 11;
        out.write(QJsonDocument(expected).toJson());
    }
    // Wait for the autosave snapshot, then die without any cleanup.
    if (!h.waitUntil([&] { return h.autosavedEditCounter() == h.editCounter(); }, 10000)) return 12;
    std::fflush(stdout);
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), 3);
#endif
    std::abort();
}

bool spawnCrashChild(const QString& self, const QString& workDir, const QString& project) {
    QFile::remove(workDir + "/expected.json");
    QFile::copy(project, workDir + "/project.json");
    QProcess child;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("Z_AUTOSAVE_INTERVAL_MS", "200");
    env.insert("Z_AUDIO_MUTED", "1");
    child.setProcessEnvironment(env);
    child.start(self, {"--crash-child", workDir});
    if (!child.waitForFinished(60000)) return false;
    std::printf("crash child exit code %d\n", child.exitCode());
    return child.exitCode() == 3 && QFileInfo::exists(workDir + "/expected.json");
}

// ------------------------------------------------------------ tests

void testRecoveryAfterCrash(EditorHarness& h, const QString& self, const QString& workDir, const QString& project,
                            const QString& originalHash) {
    // The window was created after the crash child: its startup check must
    // have offered recovery, and the harness accepted ("Recover").
    const bool offered = h.waitUntil([&] {
        for (const QString& d : h.dialogLog()) if (d.contains("Recover Unsaved Work")) return true;
        return false;
    }, 5000);
    CHECK(offered, "recovery offered after crash");
    h.waitUntil([&] { return !h.currentProjectPath().isEmpty() || h.projectModified(); }, 5000);
    QJsonObject expected;
    {
        QFile in(workDir + "/expected.json");
        CHECK(in.open(QIODevice::ReadOnly), "expected state written by crash child");
        expected = QJsonDocument::fromJson(in.readAll()).object();
    }
    CHECK(projectJson() == expected, "recovered project equals the state before the crash");
    CHECK(h.currentProjectPath().isEmpty(), "recovered project is untitled (never overwrites the original)");
    CHECK(h.projectModified(), "recovered project is marked unsaved");
    CHECK(fileHash(workDir + "/project.json") == originalHash, "original project file unchanged");
    CHECK(h.recovery()->orphanedSnapshots().empty(), "recovered snapshot consumed");
    pass("Recovery after a crash restores the last autosave");

    // "Not Now" keeps the snapshot; "Discard" removes it.
    CHECK(spawnCrashChild(self, workDir, project), "second crash child");
    h.setDialogPolicy(EditorHarness::DialogPolicy::Reject);
    h.clearDialogLog();
    h.checkForRecovery();
    CHECK(h.recovery()->orphanedSnapshots().size() == 1, "Not Now keeps the snapshot");
    h.setDialogPolicy(EditorHarness::DialogPolicy::Discard);
    h.checkForRecovery();
    CHECK(h.recovery()->orphanedSnapshots().empty(), "Discard removes the snapshot");
    pass("Recovery: Not Now keeps, Discard removes");
}

void testAutosave(EditorHarness& h, const QString& dir, const Media& media) {
    const QString project = standardProject(dir, media);
    CHECK(h.openProject(project), "open standard project");
    h.selectClip(0, 1);
    h.scrub(4.5);
    h.cutAtPlayhead();
    const bool saved = h.waitUntil([&] { return h.autosavedEditCounter() == h.editCounter(); }, 10000);
    CHECK(saved, "autosave snapshot written after an edit");
    QDir recoveryDir(h.recovery()->directory());
    const QStringList snapshots = recoveryDir.entryList({QString("autosave-%1-*.json").arg(h.recovery()->sessionId())}, QDir::Files);
    CHECK(snapshots.size() == 1, "one snapshot for this session");
    if (!snapshots.isEmpty()) {
        QJsonObject recovered;
        CHECK(RecoveryManager::readSnapshot(recoveryDir.filePath(snapshots.front()), recovered), "snapshot readable");
        CHECK(recovered == projectJson(), "snapshot equals the current project");
    }
    CHECK(h.saveStatusText().contains("recoverable"), "status shows the work is recoverable");
    std::printf("autosave: serialize %.2f ms on UI thread, write %.2f ms in background\n",
        h.lastAutosaveSerializeMs(), h.lastAutosaveWriteMs());
    CHECK(h.saveProjectTo(project), "manual save");
    h.waitUntil([&] { return recoveryDir.entryList({QString("autosave-%1-*.json").arg(h.recovery()->sessionId())}, QDir::Files).isEmpty(); }, 5000);
    CHECK(recoveryDir.entryList({QString("autosave-%1-*.json").arg(h.recovery()->sessionId())}, QDir::Files).isEmpty(),
        "snapshot removed after a manual save");
    CHECK(h.saveStatusText().startsWith("Saved"), "status shows saved");
    pass("Autosave writes a snapshot in the background and clears it on save");
}

void testSaveFailureAndBackup(EditorHarness& h, const QString& dir, const Media& media) {
    const QString project = standardProject(dir, media);
    CHECK(h.openProject(project), "open");
    // Two saves leave the previous version as .bak.
    h.selectClip(0, 0);
    h.scrub(1.5);
    h.cutAtPlayhead();
    const QByteArray firstVersion = fileHash(project);
    CHECK(h.saveProjectTo(project), "save 1");
    CHECK(fileHash(project + ".bak") == firstVersion, ".bak holds the previous version");
    // Saving to an impossible location fails without touching anything.
    h.clearDialogLog();
    h.selectClip(0, 0);
    h.scrub(0.5);
    h.cutAtPlayhead();
    const QByteArray before = fileHash(project);
    const bool ok = h.saveProjectTo(dir + "/no/such/folder/project.json");
    CHECK(!ok, "save to a missing folder fails");
    CHECK(h.dialogLog().join(" ").contains("Save Failed"), "failure explained to the user");
    CHECK(h.projectModified(), "project still marked unsaved after a failed save");
    CHECK(fileHash(project) == before, "existing project file untouched by the failed save");
    // A read-only destination.
    const QString readOnly = dir + "/readonly.json";
    CHECK(h.saveProjectTo(readOnly), "save copy");
    QFile::setPermissions(readOnly, QFileDevice::ReadOwner | QFileDevice::ReadUser);
    const QByteArray readOnlyBefore = fileHash(readOnly);
    h.clearDialogLog();
    h.selectClip(0, 0);
    h.scrub(0.25);
    h.cutAtPlayhead();
    CHECK(!h.saveProjectTo(readOnly), "save over a read-only file fails");
    CHECK(fileHash(readOnly) == readOnlyBefore, "read-only file untouched");
    QFile::setPermissions(readOnly, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    pass("Saves are atomic; failures explain themselves and keep the old file");

    // A damaged project file offers the backup.
    QFile damaged(project);
    CHECK(damaged.open(QIODevice::WriteOnly | QIODevice::Truncate), "damage project");
    damaged.write("{ this is not json");
    damaged.close();
    h.clearDialogLog();
    h.setDialogPolicy(EditorHarness::DialogPolicy::Accept);
    const bool opened = h.openProject(project);
    h.setDialogPolicy(EditorHarness::DialogPolicy::Discard);
    CHECK(h.dialogLog().join(" ").contains("backup"), "damaged project: backup offered");
    CHECK(opened, "backup opened");
    CHECK(h.currentProjectPath().isEmpty(), "backup opens as untitled (the damaged file is not overwritten)");
    pass("Damaged project offers the last good backup");
}

void testMissingAndCorruptMedia(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v = track(1);
    v.clips.push_back(clip(media.tone, "ok", 0.0, 2.0, 0.0));
    v.clips.push_back(clip(dir + "/does_not_exist.mp4", "missing", 0.0, 2.0, 2.0));
    v.clips.push_back(clip(media.corrupt, "corrupt", 0.0, 2.0, 4.0));
    const QString project = writeProjectFile(dir + "/missing.json", {v});
    h.clearDialogLog();
    CHECK(h.openProject(project), "project with missing media still opens");
    const QString log = h.dialogLog().join(" ");
    CHECK(log.contains("Missing"), "missing file reported");
    CHECK(log.contains("unreadable"), "corrupt file reported");
    for (double t : {0.5, 2.5, 4.5, 1.0, 3.0, 5.0}) {
        h.scrub(t);
        h.pump(50);
    }
    h.togglePlayback();
    h.pump(1500);
    h.togglePlayback();
    pass("Missing and corrupt media are reported; the project stays usable");

    h.clearDialogLog();
    h.importMedia(media.corrupt);
    h.waitUntil([&] { return !h.importBusy(); }, 30000);
    h.pump(300);
    CHECK(h.dialogLog().join(" ").contains("Import Failed"), "corrupt import reported");
    pass("Importing a corrupt file fails with a message");
}

void testUndoRedo(EditorHarness& h, const QString& dir, const Media& media) {
    CHECK(h.openProject(standardProject(dir, media)), "open");
    auto roundTrip = [&](const char* name, const std::function<void()>& op) {
        const QJsonObject before = projectJson();
        op();
        h.pump(50);
        const QJsonObject after = projectJson();
        CHECK(after != before, name);
        h.undoAction()->trigger();
        h.pump(50);
        CHECK(projectJson() == before, name);
        h.redoAction()->trigger();
        h.pump(50);
        CHECK(projectJson() == after, name);
        std::printf("undo/redo ok: %s\n", name);
    };
    roundTrip("split", [&] {
        h.selectClip(0, 1);
        h.scrub(4.0);
        h.cutAtPlayhead();
    });
    roundTrip("delete clip", [&] {
        h.selectClip(0, 0);
        h.deleteSelectedClip();
    });
    roundTrip("move clip (timeline drag)", [&] {
        Timeline* timeline = h.timeline();
        QPoint pos = h.clipPoint(0, 0);
        QMouseEvent press(QEvent::MouseButtonPress, pos, timeline->mapToGlobal(pos), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(timeline, &press);
        for (int i = 0; i < 5; ++i) {
            pos += QPoint(6, 0);
            QMouseEvent move(QEvent::MouseMove, pos, timeline->mapToGlobal(pos), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(timeline, &move);
        }
        QMouseEvent release(QEvent::MouseButtonRelease, pos, timeline->mapToGlobal(pos), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(timeline, &release);
    });
    roundTrip("hide track", [&] {
        h.selectTrack(0);
        h.toggleTrackHidden();
    });
    roundTrip("duplicate track", [&] {
        h.selectTrack(0);
        h.duplicateTrack();
    });
    roundTrip("add mask", [&] {
        h.selectClip(0, 0);
        h.createMask();
    });
    roundTrip("keyframe mask transform", [&] {
        h.selectClip(0, 0);
        h.scrub(0.5);
        h.keyframeMask();
    });
    {
        // An effect on the first clip, then a parameter edit as its own step.
        auto& clip = Project::instance().getTracks()[0].clips[0];
        for (const auto& plugin : PluginManager::instance().getPlugins()) {
            if (plugin.parameters.empty() || QString::fromStdString(plugin.category).startsWith("Transitions")) continue;
            AppliedEffect effect;
            effect.instanceId = "fx_undo";
            effect.pluginId = plugin.id;
            effect.parameters = plugin.parameters;
            AppState::instance().pushUndoState();
            clip.effects.push_back(effect);
            clip.useClipEffects = true;
            break;
        }
        h.selectClip(0, 0);
        h.pump(1600); // a new parameter-edit step starts after a pause
    }
    roundTrip("effect parameter", [&] {
        const auto& effect = Project::instance().getTracks()[0].clips[0].effects.front();
        const auto& param = effect.parameters.front();
        h.parameterChanged(QString::fromStdString(effect.pluginId), QString::fromStdString(param.name),
            param.currentVal == param.maxVal ? param.minVal : param.maxVal);
    });
    pass("Undo and redo restore the project state");
}

struct ExportRequest {
    ExportEncoder encoder = ExportEncoder::Auto;
    bool audio = true;
    QString output;
    int cancelAfterMs = -1;  // cancel the progress dialog after this long
};

// Drives the real export dialog chain: settings dialog, (non-native) file
// dialog, overwrite confirmation, progress, completion message.
QStringList runExport(EditorHarness& h, const ExportRequest& request) {
    QElapsedTimer progressClock;
    h.setDialogHandler([&](QWidget* modal) {
        if (auto* fileDialog = qobject_cast<QFileDialog*>(modal)) {
            // Type the path into the dialog's file name field, as a user would.
            fileDialog->setDirectory(QFileInfo(request.output).absolutePath());
            if (auto* nameEdit = fileDialog->findChild<QLineEdit*>("fileNameEdit")) {
                nameEdit->setText(QFileInfo(request.output).fileName());
            } else {
                fileDialog->selectFile(request.output);
            }
            QMetaObject::invokeMethod(fileDialog, "accept", Qt::QueuedConnection);
            return true;
        }
        if (auto* progress = qobject_cast<QProgressDialog*>(modal)) {
            if (request.cancelAfterMs >= 0) {
                if (!progressClock.isValid()) progressClock.start();
                if (progressClock.elapsed() > request.cancelAfterMs) progress->cancel();
            }
            return true;
        }
        if (auto* box = qobject_cast<QMessageBox*>(modal)) {
            if (box->windowTitle() == "Export Complete") {
                for (QAbstractButton* button : box->buttons()) {
                    if (box->buttonRole(button) == QMessageBox::RejectRole) {
                        button->click();
                        return true;
                    }
                }
            }
            return false; // default policy (accept overwrite, record text)
        }
        if (auto* dialog = qobject_cast<QDialog*>(modal)) {
            if (dialog->windowTitle() != "Export Video") return false;
            for (QComboBox* combo : dialog->findChildren<QComboBox*>()) {
                const int encoderIndex = combo->findData(static_cast<int>(request.encoder));
                if (combo->itemText(0).startsWith("Auto") && encoderIndex >= 0) combo->setCurrentIndex(encoderIndex);
                if (combo->itemText(0).startsWith("Source Resolution")) combo->setCurrentIndex(0);
                if (combo->itemText(0).startsWith("Source Framerate")) combo->setCurrentIndex(0);
            }
            for (QCheckBox* box : dialog->findChildren<QCheckBox*>()) {
                if (box->text().contains("Audio")) box->setChecked(request.audio);
                if (box->text().contains("transparency")) box->setChecked(false);
            }
            dialog->accept();
            return true;
        }
        return false;
    });
    h.setDialogPolicy(EditorHarness::DialogPolicy::Accept);
    h.clearDialogLog();
    h.exportVideo();
    h.setDialogHandler({});
    h.setDialogPolicy(EditorHarness::DialogPolicy::Discard);
    return h.dialogLog();
}

// First bright frame (video) and first loud sample (audio) of an export.
bool flashAndBeep(const QString& file, double& flashTime, double& beepTime) {
    flashTime = beepTime = -1.0;
    VideoDecoder decoder;
    if (!decoder.openFile(file.toStdString(), false, false)) return false;
    const double fps = decoder.getFps();
    DecodedVideoFrame frame;
    for (int i = 0; i < static_cast<int>(decoder.getDuration() * fps) + 2; ++i) {
        if (!decoder.decodeFrameAt(i / fps, frame) || frame.rgbData.empty()) break;
        double sum = 0.0;
        for (size_t k = 0; k < frame.rgbData.size(); k += 97) sum += frame.rgbData[k];
        if (sum / (frame.rgbData.size() / 97.0) > 128.0) {
            flashTime = frame.timestamp;
            break;
        }
    }
    QByteArray pcm;
    if (!ffmpeg({"-i", file, "-vn", "-ac", "1", "-ar", "48000", "-f", "s16le", "-"}, &pcm)) return false;
    const auto* samples = reinterpret_cast<const int16_t*>(pcm.constData());
    const int count = static_cast<int>(pcm.size() / 2);
    for (int i = 0; i < count; ++i) {
        if (std::abs(samples[i]) > 6000) {
            beepTime = i / 48000.0;
            break;
        }
    }
    return flashTime >= 0.0 && beepTime >= 0.0;
}

void testExportDialog(EditorHarness& h, const QString& dir, const Media& media) {
    // Edited timeline: the flash/beep (source 2.0 s) is placed at timeline 0.5 s.
    TimelineTrack v = track(1);
    v.clips.push_back(clip(media.flash, "cut", 1.5, 2.5, 0.0));
    v.clips.push_back(clip(media.tone, "tail", 0.0, 2.0, 2.5));
    CHECK(h.openProject(writeProjectFile(dir + "/export.json", {v})), "open export project");
    h.setMarks(-1.0, -1.0);
    const QString outDir = dir + "/exports";
    QDir().mkpath(outDir);

    struct Case { const char* name; ExportEncoder encoder; };
    for (const Case& c : {Case{"nvenc", ExportEncoder::Nvenc}, Case{"x264", ExportEncoder::X264}}) {
        ExportRequest request;
        request.encoder = c.encoder;
        request.output = outDir + QString("/edited_%1.mp4").arg(c.name);
        QElapsedTimer timer;
        timer.start();
        const QStringList dialogs = runExport(h, request);
        const double seconds = timer.elapsed() / 1000.0;
        CHECK(QFileInfo::exists(request.output), "export file written");
        CHECK(!QFileInfo::exists(outDir + QString("/edited_%1.partial.mp4").arg(c.name)), "no partial file left");
        const QJsonObject probe = ffprobe(request.output);
        const QJsonArray streams = probe.value("streams").toArray();
        int frames = -1;
        double audioDuration = -1.0;
        QString colourSpace;
        for (const auto& value : streams) {
            const QJsonObject stream = value.toObject();
            if (stream.value("codec_type").toString() == "video") {
                frames = stream.value("nb_read_frames").toString().toInt();
                colourSpace = stream.value("color_space").toString();
            } else if (stream.value("codec_type").toString() == "audio") {
                audioDuration = stream.value("duration").toString().toDouble();
            }
        }
        const QString keep = qEnvironmentVariable("Z_EDITOR_KEEP_OUTPUTS");
        if (!keep.isEmpty()) {
            QDir().mkpath(keep);
            QFile::remove(keep + "/" + QFileInfo(request.output).fileName());
            QFile::copy(request.output, keep + "/" + QFileInfo(request.output).fileName());
        }
        double flash = -1.0;
        double beep = -1.0;
        const bool found = flashAndBeep(request.output, flash, beep);
        std::printf("export %s: %.1f s, frames %d (expect 135), audio %.3f s, colour %s, flash %.3f s, beep %.3f s, dialogs: %s\n",
            c.name, seconds, frames, audioDuration, colourSpace.toStdString().c_str(), flash, beep,
            dialogs.join(" | ").left(200).toStdString().c_str());
        CHECK(frames == 135, "frame count = 4.5 s x 30 fps");
        CHECK(std::abs(audioDuration - 4.5) < 0.05, "audio covers the whole export");
        CHECK(colourSpace == "smpte170m", "SD export tagged BT.601");
        CHECK(found, "flash and beep found");
        CHECK(std::abs(flash - 0.5) < 0.034, "flash at the edited position (0.5 s)");
        CHECK(std::abs(beep - 0.5) < 0.04, "beep follows the edit (0.5 s)");
        CHECK(std::abs(flash - beep) < 0.045, "audio and video in sync");
    }
    pass("Export dialog: NVENC and x264, frame count, colour tags, A/V sync after an edit");

    // Cancel while rendering, with an existing file at the destination.
    const QString existing = outDir + "/existing.mp4";
    QFile::copy(media.tone, existing);
    const QByteArray existingHash = fileHash(existing);
    ExportRequest cancel;
    cancel.encoder = ExportEncoder::X264;
    cancel.output = existing;
    cancel.cancelAfterMs = 300;
    const QStringList cancelDialogs = runExport(h, cancel);
    CHECK(cancelDialogs.join(" ").contains("Export Canceled"), "cancel acknowledged");
    CHECK(fileHash(existing) == existingHash, "cancel keeps the file that was going to be overwritten");
    CHECK(!QFileInfo::exists(outDir + "/existing.partial.mp4"), "cancel leaves no partial file");
    pass("Cancelling an export keeps existing files and leaves nothing behind");

    // Failure: the temporary output name is blocked by a folder.
    QDir().mkpath(outDir + "/blocked.partial.mp4");
    ExportRequest failing;
    failing.encoder = ExportEncoder::X264;
    failing.output = outDir + "/blocked.mp4";
    const QStringList failDialogs = runExport(h, failing);
    CHECK(failDialogs.join(" ").contains("Export Failed"), "failure reported");
    CHECK(failDialogs.join(" ").contains("not affected"), "message says the project is safe");
    CHECK(!QFileInfo::exists(outDir + "/blocked.mp4"), "no output on failure");
    pass("A failing export explains itself and writes nothing");
}

void testInvalidData(EditorHarness& h, const QString& dir, const Media& media) {
    // Broken shader plugin.
    const QString pluginDir = dir + "/plugins";
    QDir().mkpath(pluginDir);
    QFile broken(pluginDir + "/broken_test.frag");
    if (broken.open(QIODevice::WriteOnly)) {
        broken.write("#version 330 core\n// @name Broken Test\n// @param amount Amount 0.0 1.0 0.5\nvoid main() { this is not glsl }\n");
        broken.close();
    }
    PluginManager::instance().scanPluginsDir(pluginDir.toStdString());
    TimelineTrack v = track(1);
    ProjectClip c = clip(media.tone, "bad", 0.0, 3.0, 0.0);
    if (const ShaderPlugin* plugin = PluginManager::instance().findPlugin("broken_test")) {
        AppliedEffect effect;
        effect.instanceId = "broken_fx";
        effect.pluginId = plugin->id;
        effect.parameters = plugin->parameters;
        effect.parameters.front().currentVal = 1e308;
        c.effects.push_back(effect);
        c.useClipEffects = true;
    }
    ClipMask emptyPolygon;
    emptyPolygon.id = "empty";
    emptyPolygon.shapeType = MaskShapeType::Polygon;
    emptyPolygon.feather = 1e6;
    emptyPolygon.scaleX = -5.0;
    c.masks.push_back(emptyPolygon);
    ClipMask onePoint;
    onePoint.id = "one";
    onePoint.shapeType = MaskShapeType::Bezier;
    onePoint.points.push_back(MaskPoint{});
    onePoint.expansion = -1e9;
    c.masks.push_back(onePoint);
    v.clips.push_back(c);
    CHECK(h.openProject(writeProjectFile(dir + "/invalid.json", {v})), "project with invalid values opens");
    h.selectClip(0, 0);
    for (double t : {0.1, 1.0, 2.0}) {
        h.scrub(t);
        h.pump(100);
    }
    h.gl()->repaint();
    // Put the application's plugins back (the registry is shared state).
    QString appPlugins = QCoreApplication::applicationDirPath() + "/plugins";
    if (!QDir(appPlugins).exists() && QDir(QDir::currentPath() + "/plugins").exists()) {
        appPlugins = QDir::currentPath() + "/plugins";
    }
    PluginManager::instance().scanPluginsDir(appPlugins.toStdString());
    pass("Broken shader, extreme parameters and degenerate masks do not crash");
}

// A preview-quality change while a frame is still being decoded at the old
// scale: that frame must not be cached (it was served as the current frame
// indefinitely before), and the new-scale frame must appear.
void testQualitySwitchDuringDecode(EditorHarness& h, const QString& dir) {
    const QString uhd = dir + "/uhd.mp4";
    // One keyframe for 2 s of 4K: decoding the frame at 1.9 s takes ~57
    // frames, i.e. a few hundred milliseconds in flight.
    CHECK(ffmpeg({"-f", "lavfi", "-i", "testsrc2=s=3840x2160:r=30:d=2", "-c:v", "libx264", "-preset", "ultrafast",
              "-g", "60", "-pix_fmt", "yuv420p", uhd}),
        "make 4K clip");
    TimelineTrack v = track(1);
    v.clips.push_back(clip(uhd, "u", 0.0, 2.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/uhd.json", {v})), "open 4K project");
    h.qualityCombo()->setCurrentIndex(0);
    h.pump(500);
    for (int attempt = 0; attempt < 3; ++attempt) {
        const double t = attempt == 1 ? 1.2 : 1.9;
        h.qualityCombo()->setCurrentIndex(0);
        h.pump(400);
        h.scrub(0.0);
        h.waitUntil([&] { return h.gl()->getLastFrameWidth() == 3840; }, 5000);
        h.scrub(t);
        h.pump(30); // full-resolution decode of t now in flight
        h.qualityCombo()->setCurrentIndex(1);
        const bool shown = h.waitUntil([&] { return h.gl()->getLastFrameWidth() == 1920; }, 5000);
        CHECK(shown, "half-resolution frame shown after switching quality mid-decode");
        h.pump(300);
        const auto cached = VideoEngine::instance().tryGetCachedFramePtr("m_uhd", t);
        CHECK(!cached || cached->width == 1920, "no full-resolution frame cached after the switch");
        CHECK(h.gl()->getLastFrameWidth() == 1920, "preview stays at the new resolution");
    }
    h.qualityCombo()->setCurrentIndex(0);
    h.pump(200);
    pass("Preview quality change during an in-flight decode never serves the old resolution");
}

// The two datamosh styles share the packet engine but are separate effects
// with their own names and defaults; legacy and modern logic effects are
// separate too (the GPU versions used to share the CPU ids and never ran).
void testEffectVariants(EditorHarness& h, const QString& dir, const Media& media) {
    CHECK(h.openProject(standardProject(dir, media)), "open");
    h.selectClip(0, 0);
    h.scrub(1.0);
    const std::string mediaId = "m_tone";

    h.applyEffect("datamosh");
    h.pump(200);
    const auto& effects = Project::instance().getTracks()[0].clips[0].effects;
    CHECK(!effects.empty() && effects.back().pluginId == "datamosh" && effects.back().parameters.size() == 4,
          "Datamoshing keeps its four packet controls");
    CHECK(h.activeEffectsText().contains("Datamoshing"), "listed as Datamoshing");
    CHECK(!h.datamoshPacketSourceRequested(mediaId), "Datamoshing with its default (all off) settings stays inert");

    h.applyEffect("datamosh_bloom");
    h.pump(300);
    const auto& after = Project::instance().getTracks()[0].clips[0].effects;
    const AppliedEffect* bloom = nullptr;
    for (const auto& effect : after) {
        if (effect.pluginId == "datamosh_bloom") bloom = &effect;
    }
    CHECK(bloom && bloom->parameters.size() == 3 && bloom->parameters[0].defaultVal > 0.0 &&
              bloom->parameters[1].defaultVal > 1.0 && bloom->parameters[2].isBool,
          "Datamosh Bloom has its own controls with working defaults");
    CHECK(h.activeEffectsText().contains("Datamosh Bloom"), "listed as Datamosh Bloom");
    CHECK(h.datamoshPacketSourceRequested(mediaId), "Datamosh Bloom drives the packet engine");

    h.applyEffect("cpu_xor");
    h.applyEffect("gpu_xor");
    h.pump(100);
    CHECK(h.activeEffectsText().contains("XOR (Legacy CPU)") && h.activeEffectsText().contains("XOR (Modern GPU)"),
          "legacy CPU and modern GPU XOR are separate effects");
    h.markSaved();
    pass("Datamosh styles and legacy/modern logic effects are distinct effects");
}

void testStressAndMemory(EditorHarness& h, const QString& dir, const Media& media) {
    const QString project = standardProject(dir, media);
    std::mt19937 rng(11);
    std::uniform_real_distribution<double> anywhere(0.0, 8.9);
    qint64 afterWarmup = 0;
    QElapsedTimer timer;
    timer.start();
    for (int round = 0; round < 4; ++round) {
        CHECK(h.openProject(project), "reopen");
        for (int i = 0; i < 100; ++i) h.scrub(anywhere(rng)); // no waiting between seeks
        for (int i = 0; i < 15; ++i) {
            h.togglePlayback();
            h.pump(40);
        }
        if (h.isPlaying()) h.togglePlayback();
        h.selectClip(0, 0);
        h.scrub(1.0);
        h.cutAtPlayhead();
        h.undoAction()->trigger();
        h.pump(200);
        if (round == 0) afterWarmup = privateBytes();
    }
    const qint64 end = privateBytes();
    std::printf("stress: %.1f s, private memory after warm-up %.1f MB, at end %.1f MB\n",
        timer.elapsed() / 1000.0, afterWarmup / 1048576.0, end / 1048576.0);
    CHECK(end - afterWarmup < 150ll * 1024 * 1024, "no runaway memory growth over repeated open/seek/play");
    pass("Rapid seeks, play/stop and reopen cycles");
}

void testShutdownDuringWork(EditorHarness& h, const QString& dir, const Media& media) {
    CHECK(h.openProject(standardProject(dir, media)), "open");
    h.selectClip(0, 1);
    h.scrub(5.0);
    h.cutAtPlayhead(); // unsaved change -> close prompts; harness discards
    h.togglePlayback();
    h.pump(300);
    h.runAutosave();
    const QString lock = h.recovery()->directory() + "/session-" + h.recovery()->sessionId() + ".lock";
    CHECK(QFileInfo::exists(lock), "session lock while running");
    h.setDialogPolicy(EditorHarness::DialogPolicy::Discard);
    h.closeWindow();
    h.pump(300);
    CHECK(!QFileInfo::exists(lock), "clean close removes the session lock");
    pass("Closing while playing and autosaving ends the session cleanly");
}

} // namespace


// ------------------------------------------------------------ editing systems overhaul

double clipStart(const std::string& id) {
    for (const auto& t : Project::instance().getTracks())
        for (const auto& c : t.clips)
            if (c.id == id) return c.timelineStart;
    return -1.0;
}

void testTimelineLinkingAndSelection(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v = track(1);
    TimelineTrack a = track(2, TimelineTrackType::Audio);
    ProjectClip video = clip(media.tone, "v", 0.0, 3.0, 1.0);
    ProjectClip audio = clip(media.tone, "va", 0.0, 3.0, 1.0);
    video.linkId = audio.linkId = "L1";
    v.clips.push_back(video);
    v.clips.push_back(clip(media.flash, "w", 0.0, 2.0, 6.0));
    a.clips.push_back(audio);
    CHECK(h.openProject(writeProjectFile(dir + "/linked.json", {v, a})), "open linked project");
    Timeline* tl = h.timeline();
    h.pump(200);

    // Selecting either side selects both.
    h.click(tl, h.clipPoint(1, 0, 1.0));
    CHECK(tl->selectedClips() == std::set<std::string>({"v", "va"}), "clicking the audio clip selects the linked pair");

    // Dragging one side moves both, in sync, as one undo step.
    const QPoint from = h.clipPoint(0, 0, 1.0);
    h.drag(tl, from, from + QPoint(60, 0), Qt::ShiftModifier); // Shift: no snapping
    h.pump(100);
    const double moved = clipStart("v") - 1.0;
    CHECK(moved > 0.5 && std::abs(clipStart("va") - clipStart("v")) < 1e-9, "linked pair moved together");
    h.undo()->trigger();
    h.pump(100);
    CHECK(std::abs(clipStart("v") - 1.0) < 1e-9 && std::abs(clipStart("va") - 1.0) < 1e-9, "one undo restores the pair");
    CHECK(tl->selectedClips().size() == 2, "selection survives undo");

    // Ctrl+click adds the other clip; the group keeps its spacing.
    h.clickWith(tl, h.clipPoint(0, 1, 1.0), Qt::ControlModifier);
    CHECK(tl->selectedClips().size() == 3, "Ctrl+click adds to the selection");
    h.drag(tl, h.clipPoint(0, 0, 1.0), h.clipPoint(0, 0, 1.0) + QPoint(40, 0), Qt::ShiftModifier);
    h.pump(100);
    CHECK(std::abs((clipStart("w") - clipStart("v")) - 5.0) < 1e-6 && clipStart("v") > 1.0, "group move keeps relative spacing");
    h.undo()->trigger();
    h.pump(100);

    // Linked trim: dragging the video's right edge trims the audio too.
    {
        double durationV = 0.0;
        double durationA = 0.0;
        const auto durations = [&] {
            for (const auto& t : Project::instance().getTracks())
                for (const auto& c : t.clips) {
                    if (c.id == "v") durationV = c.sourceDuration;
                    if (c.id == "va") durationA = c.sourceDuration;
                }
        };
        const QPoint edge = h.clipEdgePoint(0, 0, true);
        h.drag(tl, edge, edge - QPoint(20, 0), Qt::ShiftModifier);
        h.pump(100);
        durations();
        std::printf("trim: video %.3f s, audio %.3f s\n", durationV, durationA);
        CHECK(durationV < 2.95 && std::abs(durationV - durationA) < 1e-9, "linked right-edge trim keeps audio and video equal");
        h.undo()->trigger();
        h.pump(100);
        durations();
        CHECK(std::abs(durationV - 3.0) < 1e-9 && std::abs(durationA - 3.0) < 1e-9, "undo restores the trim");
    }

    // Marquee: drag over empty space at the top of both tracks' clips.
    tl->clearSelection();
    const QPoint emptyStart = h.clipPoint(0, 0, -1.0) + QPoint(-30, -8);
    h.drag(tl, QPoint(85, emptyStart.y()), h.clipPoint(1, 0, 2.0));
    CHECK(tl->selectedClips() == std::set<std::string>({"v", "va"}), "selection box selects the clips it touches");

    // Unlink, then each side selects alone; relink.
    h.click(tl, h.clipPoint(0, 0, 1.0));
    h.editCommand("unlink");
    h.click(tl, h.clipPoint(0, 0, 1.0));
    CHECK(tl->selectedClips() == std::set<std::string>({"v"}), "after unlinking, the video clip selects alone");
    h.clickWith(tl, h.clipPoint(1, 0, 1.0), Qt::ControlModifier);
    h.editCommand("link");
    h.click(tl, h.clipPoint(0, 1, 1.0));
    h.click(tl, h.clipPoint(0, 0, 1.0));
    CHECK(tl->selectedClips() == std::set<std::string>({"v", "va"}), "relinked clips select together");

    // Copy/paste keeps the pair linked to each other only.
    h.editCommand("copy");
    h.scrub(10.0);
    h.editCommand("paste");
    h.pump(100);
    const auto pasted = tl->selectedClips();
    CHECK(pasted.size() == 2 && !pasted.count("v") && !pasted.count("va"), "paste creates a new pair and selects it");
    std::set<std::string> pastedLinks;
    for (const auto& t : Project::instance().getTracks())
        for (const auto& c : t.clips)
            if (pasted.count(c.id)) pastedLinks.insert(c.linkId);
    CHECK(pastedLinks.size() == 1 && !pastedLinks.begin()->empty(), "pasted clips share one new link");

    // Delete removes the whole selection; undo brings it back.
    h.deleteSelection();
    h.pump(100);
    int count = 0;
    for (const auto& t : Project::instance().getTracks()) count += static_cast<int>(t.clips.size());
    CHECK(count == 3, "delete removed both pasted clips");
    h.undo()->trigger();
    h.pump(100);
    count = 0;
    for (const auto& t : Project::instance().getTracks()) count += static_cast<int>(t.clips.size());
    CHECK(count == 5, "undo restored them");

    // Save and reopen keeps link groups.
    CHECK(h.saveProjectTo(dir + "/linked_saved.json"), "save");
    CHECK(h.openProject(dir + "/linked_saved.json"), "reopen");
    h.click(h.timeline(), h.clipPoint(1, 0, 1.0));
    CHECK(h.timeline()->selectedClips() == std::set<std::string>({"v", "va"}), "links survive save and reopen");
    h.markSaved();
    pass("Timeline linking, multi-selection, group move, clipboard, undo, persistence");
}

void testShortcutTooltips(EditorHarness& h) {
    QPushButton* cutButton = nullptr;
    for (QPushButton* button : h.window().findChildren<QPushButton*>()) {
        if (button->text() == "Cut Clip") cutButton = button;
    }
    CHECK(cutButton != nullptr, "Cut Clip button exists");
    if (!cutButton) return;
    auto& sm = ShortcutManager::instance();
    const QKeySequence original = sm.getShortcut("edit.cut_clip");
    CHECK(cutButton->toolTip().contains(original.toString(QKeySequence::NativeText)), "tooltip shows the active binding");
    CHECK(!cutButton->toolTip().contains("(C)") || original.toString() == "C", "no stale hardcoded key");
    sm.setShortcut("edit.cut_clip", QKeySequence("Shift+B"));
    sm.saveToSettings();
    CHECK(cutButton->toolTip().contains("Shift+B"), "tooltip follows a changed binding without restart");
    CHECK(h.cutAction()->shortcut() == QKeySequence("Shift+B"), "the action uses the same binding");
    sm.setShortcut("edit.cut_clip", QKeySequence());
    sm.saveToSettings();
    CHECK(cutButton->toolTip().endsWith("at the playhead"), "an unassigned shortcut shows no key");
    sm.setShortcut("edit.cut_clip", original);
    sm.saveToSettings();
    CHECK(sm.conflicts().isEmpty(), "default bindings have no conflicts");
    pass("Shortcut tooltips follow the preferences");
}

void testAudioPlaybackInEditor(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v = track(1);
    TimelineTrack a = track(2, TimelineTrackType::Audio);
    v.clips.push_back(clip(media.tone, "v", 0.0, 4.0, 0.0));
    a.clips.push_back(clip(media.tone, "a1", 0.0, 4.0, 0.0));
    a.clips.push_back(clip(media.tone, "a2", 1.0, 2.0, 1.0)); // overlapping second clip
    CHECK(h.openProject(writeProjectFile(dir + "/audio.json", {v, a})), "open audio project");
    h.scrub(0.0);
    const auto before = AudioEngine::instance().status();
    CHECK(before.segmentCount == 2, "both audio clips are in the playback mix");
    if (!before.streamOpen) {
        std::printf("[SKIP] Audio playback in editor (no output device: %s)\n", before.error.c_str());
        return;
    }
    h.togglePlayback();
    h.pump(1500);
    const double playhead = h.playhead();
    const auto during = AudioEngine::instance().status();
    h.togglePlayback();
    std::printf("audio in editor: playhead %.3f s after 1.5 s, callbacks %llu, audible %llu, underruns %llu\n", playhead,
                static_cast<unsigned long long>(during.callbacks - before.callbacks),
                static_cast<unsigned long long>(during.audibleCallbacks - before.audibleCallbacks),
                static_cast<unsigned long long>(during.underruns - before.underruns));
    CHECK(during.audibleCallbacks > before.audibleCallbacks + 10, "timeline audio reached the device");
    CHECK(playhead > 1.0 && playhead < 1.7, "playhead follows the audio clock");
    CHECK(during.underruns == before.underruns, "no underruns, including where the second clip starts");
    h.markSaved();
    pass("Audio plays inside the editor (mixed timeline clips)");
}

static void testClipScan(EditorHarness& h, const QString& dir) {
    auto* start = h.window().findChild<QPushButton*>("scanEntireClip");
    auto* cancel = h.window().findChild<QPushButton*>("cancelScan");
    auto* bar = h.window().findChild<QProgressBar*>("scanProgress");
    auto* objects = h.window().findChild<QListWidget*>("scanObjects");
    auto* rename = h.window().findChild<QPushButton*>("renameDetection");
    CHECK(start && cancel && bar && objects && rename, "scan controls exist");
    if (!start || !cancel || !bar || !objects || !rename) return;
    const auto reference = qEnvironmentVariable("Z_SCAN_REFERENCE");
    const QString testVideo = dir + "/scan.mp4";
    // Known high-contrast target on the first frame for the region detector;
    // real named-image fixtures are also supported with Z_TEST_YOLO_MODELS.
    const auto input = reference.isEmpty()
        ? QStringList{"-f", "lavfi", "-i", "nullsrc=s=640x360:r=30,geq=lum='if(between(X,100,280)*between(Y,80,260),255*mod(floor(X/3)+floor(Y/3),2),0)':cb=128:cr=128"}
        : QStringList{"-loop", "1", "-i", reference};
    CHECK(ffmpeg(input + QStringList{"-t", "3", "-c:v", "libx264", "-preset", "veryfast", "-pix_fmt", "yuv420p", testVideo}), "create scan fixture");
    auto video = track(1);
    video.clips.push_back(clip(testVideo, "scan", 0.0, 3.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/scan.json", {video})), "open scan project");
    h.scrub(0.25);
    h.pump(250);
    start->click();
    CHECK(!start->isEnabled() && cancel->isEnabled(), "scan queued");
    h.scrub(1.25);
    CHECK(h.waitUntil([&] { return start->isEnabled(); }, 90000), "scan finishes while scrubbing");
    const auto* status = h.window().findChild<QLabel*>("scanStatus");
    if (status) std::printf("[INFO] %s\n", qPrintable(status->text()));
    CHECK(bar->maximum() == 3 && bar->value() == 3, "progress covers all three seconds, not the exclusive out point");
    auto scan = [] { return Project::instance().getTracks().front().clips.front().detectionScan; };
    CHECK(scan().value("samples").toArray().size() == 3, "scan committed to clip");
    h.scrub(0.25);
    h.pump(250);
    for (const auto& value : scan().value("samples").toArray()) {
        const auto row = value.toArray();
        std::printf("[INFO] sample %.2f: %d objects\n", row.at(0).toDouble(), int(row.at(3).toArray().size()));
    }
    CHECK(objects->count() > 0, "completed scan populates tracks");
    if (objects->count() > 0) {
        objects->setCurrentRow(0);
        QTimer::singleShot(0, [] {
            if (auto* input = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
                input->setTextValue("Lead");
                input->accept();
            }
        });
        rename->click();
        CHECK(objects->item(0)->text().contains("Lead"), "renamed track shown in review");
        objects->item(0)->setCheckState(Qt::Unchecked);
    }
    const auto saved = scan();
    const auto path = dir + "/scanned.json";
    CHECK(Project::instance().save(path.toStdString()), "save scan");
    CHECK(h.openProject(path), "reopen scan project");
    CHECK(scan() == saved, "all saved scan data round trips");
    h.scrub(0.25);
    h.pump(250);
    CHECK(objects->count() > 0 && objects->item(0)->text().contains("Lead") &&
        objects->item(0)->checkState() == Qt::Unchecked, "name and visibility restored on playback");
    start->click();
    cancel->click();
    h.pump(350);
    CHECK(start->isEnabled() && !cancel->isEnabled() && scan() == saved, "cancel keeps previous scan");
    pass("testClipScan");
}

// Optional integration test: pass named ONNX files via Z_TEST_YOLO_MODELS.
static void testModelClasses(EditorHarness& h, const QStringList& paths) {
    auto* dock = h.window().findChild<QDockWidget*>("panelDetect");
    auto* combo = h.window().findChild<QComboBox*>("yoloModelCombo");
    auto* classes = h.window().findChild<QListWidget*>("detectionClassList");
    auto* search = h.window().findChild<QLineEdit*>("detectionClassFilterEdit");
    CHECK(dock && combo && classes && search, "Detect controls exist");
    if (!dock || !combo || !classes || !search) return;
    dock->show();
    dock->raise();
    for (const auto& path : paths) {
        const auto expected = YoloModel::inspect(path.toStdString()).classNames;
        const int index = combo->findData(path);
        CHECK(index >= 0 && !expected.empty(), "discovered model with names");
        if (index < 0 || expected.empty()) continue;
        combo->setCurrentIndex(index);
        const bool ready = h.waitUntil([&] {
            return classes->isEnabled() && combo->currentData().toString() == path &&
                combo->currentText().contains("loaded") && classes->count() == int(expected.size());
        }, 20000);
        CHECK(ready, "opening Detect or switching model activates the named class list without clicking Load");
        if (!ready) continue;
        CHECK(classes->isVisible() && classes->height() >= 150, "class checklist has room to display rows");
        for (int i = 0; i < classes->count(); ++i) {
            CHECK(classes->item(i)->text() == QString::fromStdString(expected[i]), "class name matches model ID");
            CHECK(classes->item(i)->checkState() == Qt::Checked, "new model starts with all classes selected");
        }
        classes->item(0)->setCheckState(Qt::Unchecked);
        search->setText(classes->item(0)->text().toUpper());
        for (int i = 0; i < classes->count(); ++i) {
            auto* item = classes->item(i);
            CHECK(item->isHidden() == !item->text().contains(search->text(), Qt::CaseInsensitive), "class search filters rows");
        }
        search->clear();
        CHECK(classes->item(0)->checkState() == Qt::Unchecked, "search does not change class selections");
        std::printf("[INFO] %s: %d named classes\n", qPrintable(combo->currentText()), classes->count());
    }
    pass("testModelClasses");
}

int main(int argc, char** argv) {
    QApplication::setOrganizationName("Z-Creative");
    QApplication::setApplicationName("Z-EditorTest"); // own settings, logs and recovery folder
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs); // file dialogs the harness can drive
    QApplication app(argc, argv);
    AppLogging::install();
    qputenv("Z_AUDIO_MUTED", "1");
    qputenv("Z_AUTOSAVE_INTERVAL_MS", "200");
    ThemeManager::instance().initialize(app);

    if (argc >= 3 && QString(argv[1]) == "--crash-child") {
        return runCrashChild(QString::fromLocal8Bit(argv[2]));
    }

    QTemporaryDir temp;
    if (!temp.isValid()) return 2;
    const QString dir = temp.path();
    Media media;
    if (!makeMedia(dir, media)) {
        std::printf("[SKIP] Editor tests need the FFmpeg CLI (with libx264) on PATH\n");
        return 0;
    }
    // Start from an empty recovery folder (this test's own app data).
    QDir(RecoveryManager::defaultDirectory()).removeRecursively();

    // Z_EDITOR_TESTS=recovery,autosave,... runs a subset (default: all).
    const QStringList only = qEnvironmentVariable("Z_EDITOR_TESTS").split(',', Qt::SkipEmptyParts);
    auto wants = [&](const char* name) { return only.isEmpty() || only.contains(QString::fromLatin1(name)); };

    QStringList modelPaths;
    if (wants("models")) {
        for (const auto& path : qEnvironmentVariable("Z_TEST_YOLO_MODELS").split(';', Qt::SkipEmptyParts)) {
            modelPaths << QFileInfo(path).absoluteFilePath();
        }
        if (!modelPaths.isEmpty()) {
            QSettings settings;
            settings.remove("Detection");
            settings.setValue("Detection/KnownModels", modelPaths);
        }
    }

    // Crash a child editor first, so this process's window starts with a
    // session to recover.
    const QString crashDir = dir + "/crash";
    QDir().mkpath(crashDir);
    const QString crashProject = standardProject(dir, media);
    const QString self = QCoreApplication::applicationFilePath();
    bool crashed = false;
    QString originalHash;
    if (wants("recovery")) {
        crashed = spawnCrashChild(self, crashDir, crashProject);
        CHECK(crashed, "crash child ran, autosaved and terminated");
        originalHash = fileHash(crashDir + "/project.json");
    }

    {
        MainWindow window;
        window.resize(1400, 850);
        window.setAttribute(Qt::WA_ShowWithoutActivating);
        window.show();
        EditorHarness h(window);
        h.setDialogPolicy(EditorHarness::DialogPolicy::Accept); // "Recover"
        h.pump(800);
        if (crashed) testRecoveryAfterCrash(h, self, crashDir, crashProject, originalHash);
        h.setDialogPolicy(EditorHarness::DialogPolicy::Discard);
        if (!modelPaths.isEmpty()) testModelClasses(h, modelPaths);
        if (wants("scan")) testClipScan(h, dir);
        if (wants("autosave")) testAutosave(h, dir, media);
        if (wants("save")) testSaveFailureAndBackup(h, dir, media);
        if (wants("media")) testMissingAndCorruptMedia(h, dir, media);
        if (wants("undo")) testUndoRedo(h, dir, media);
        if (wants("export")) testExportDialog(h, dir, media);
        if (wants("invalid")) testInvalidData(h, dir, media);
        if (wants("quality")) testQualitySwitchDuringDecode(h, dir);
        if (wants("variants")) testEffectVariants(h, dir, media);
        if (wants("timeline")) testTimelineLinkingAndSelection(h, dir, media);
        if (wants("shortcuts")) testShortcutTooltips(h);
        if (wants("audio")) testAudioPlaybackInEditor(h, dir, media);
        if (wants("stress")) testStressAndMemory(h, dir, media);
        if (wants("shutdown")) testShutdownDuringWork(h, dir, media);
    }
    if (!modelPaths.isEmpty()) QSettings().remove("Detection");
    std::printf(failures == 0 ? "[PASS] Editor tests\n" : "[FAIL] Editor tests: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
