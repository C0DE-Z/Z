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
#include "core/effectmasks.h"
#include "core/recovery.h"
#include "core/shortcutmanager.h"
#include "engine/audioengine.h"
#include <QDoubleSpinBox>
#include <QRadioButton>
#include "core/audiotimeline.h"
#include "engine/waveformcache.h"
#include "engine/thumbnailcache.h"
#include "core/appstate.h"
#include <QPushButton>
#include "engine/glwidget.h"
#include "engine/pluginmanager.h"
#include "engine/videodecoder.h"
#include "engine/videoengine.h"
#include "engine/yolomodel.h"
#include "engine/maskgenerator.h"
#include "engine/generators.h"
#include "ui/components/sourcemonitor.h"
#include "ui/components/transformoverlay.h"
#include "ui/components/scopespanel.h"
#include "ui/components/audiomixerpanel.h"
#include "ui/components/motionpanel.h"
#include <QDial>
#include <QSlider>
#include "engine/scenedetect.h"
#include "engine/stabilizer.h"
#include "engine/lut.h"
#include "engine/loudness.h"
#include <QRegularExpression>
#ifdef Z_HAS_OPENCV_DNN
#include <opencv2/imgproc.hpp>
#endif
#include "ui/components/mediapool.h"
#include "core/timelineedit.h"
#include <QMimeData>
#include <QDataStream>
#include <QDropEvent>
#include <QPainter>
#include <QTextStream>
#include "media/exportencoder.h"
#include "ui/components/timeline.h"
#include "ui/thememanager.h"

#include <QAbstractButton>
#include <QPlainTextEdit>
#include <QTreeWidget>
#include <QToolButton>
#include <QStandardItemModel>
#include <QAbstractItemView>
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
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QProcess>
#include <QProgressDialog>
#include <QSettings>
#include <QScrollBar>
#include <QLayout>
#include <QScrollArea>
#include <QSlider>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTemporaryDir>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <thread>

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
    int cancelAfterMs = -1;      // cancel the progress dialog after this long
    int cancelAfterFrames = -1;  // or once this many frames are rendered (independent of machine speed)
    double loudnessTarget = std::numeric_limits<double>::quiet_NaN(); // NaN: no loudness normalization
    QString* completeText = nullptr; // receives the Export Complete message
    QString preset;                  // export preset id (empty: leave the settings)
    bool chapters = false;           // write markers as chapters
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
            if (request.cancelAfterFrames >= 0 && progress->maximum() > request.cancelAfterFrames &&
                progress->value() >= request.cancelAfterFrames) {
                progress->cancel();
            }
            return true;
        }
        if (auto* box = qobject_cast<QMessageBox*>(modal)) {
            if (box->windowTitle() == "Export Complete") {
                if (request.completeText) *request.completeText = box->text();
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
            if (!request.preset.isEmpty()) {
                if (auto* preset = dialog->findChild<QComboBox*>("exportPreset")) preset->setCurrentIndex(preset->findData(request.preset));
            }
            if (auto* chapters = dialog->findChild<QCheckBox*>("exportChapters")) chapters->setChecked(request.chapters);
            if (!request.preset.isEmpty()) {
                dialog->accept();
                return true;
            }
            if (auto* normalize = dialog->findChild<QCheckBox*>("exportNormalizeLoudness")) {
                normalize->setChecked(!std::isnan(request.loudnessTarget));
                if (auto* target = dialog->findChild<QDoubleSpinBox*>("exportLoudnessTarget")) {
                    if (!std::isnan(request.loudnessTarget)) target->setValue(request.loudnessTarget);
                }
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
    // Mid-render: once some frames are encoded (a fixed delay raced fast exports).
    cancel.cancelAfterFrames = 10;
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

    // Retimed export: a linked pair at 2x, the audio time-stretched. The
    // flash and the beep (both at source 2.0 s) must land at 1.0 s, with
    // 90 frames and 3.0 s of audio.
    {
        TimelineTrack vt = track(1);
        TimelineTrack at = track(2, TimelineTrackType::Audio);
        ProjectClip fast = clip(media.flash, "fast", 0.0, 3.0, 0.0);
        fast.speed.speed = 2.0;
        ProjectClip fastAudio = fast;
        fastAudio.id = "fast_a";
        fastAudio.preservePitch = true;
        fast.linkId = fastAudio.linkId = "LF";
        vt.clips.push_back(fast);
        at.clips.push_back(fastAudio);
        CHECK(h.openProject(writeProjectFile(dir + "/export_speed.json", {vt, at})), "open retimed export project");
        h.setMarks(-1.0, -1.0);
        ExportRequest request;
        request.encoder = ExportEncoder::X264;
        request.output = outDir + "/retimed_2x.mp4";
        runExport(h, request);
        CHECK(QFileInfo::exists(request.output), "retimed export written");
        int frames = -1;
        double audioDuration = -1.0;
        for (const auto& value : ffprobe(request.output).value("streams").toArray()) {
            const QJsonObject stream = value.toObject();
            if (stream.value("codec_type").toString() == "video") frames = stream.value("nb_read_frames").toString().toInt();
            if (stream.value("codec_type").toString() == "audio") audioDuration = stream.value("duration").toString().toDouble();
        }
        double flash = -1.0;
        double beep = -1.0;
        const bool found = flashAndBeep(request.output, flash, beep);
        std::printf("retimed export (2x, time-stretched audio): frames %d (expect 90), audio %.3f s, flash %.3f s, beep %.3f s\n",
                    frames, audioDuration, flash, beep);
        CHECK(frames == 90 && std::abs(audioDuration - 3.0) < 0.05, "2x export: 90 frames and 3.0 s of audio");
        CHECK(found && std::abs(flash - 1.0) < 0.034 && std::abs(beep - 1.0) < 0.04, "2x export: flash and beep at the mapped time (1.0 s)");
        h.markSaved();
    }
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
    h.drag(tl, QPoint(Timeline::kHeaderWidth + 5, emptyStart.y()), h.clipPoint(1, 0, 2.0));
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

// Audio on the timeline, driven like a user: waveform, fade handles, the
// volume line and keyframes, track header controls, the speed dialog with
// linked audio, the speed curve, undo, save/load, and what playback hears.
void testAudioTimelineEditing(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v = track(1);
    TimelineTrack a = track(2, TimelineTrackType::Audio);
    ProjectClip video = clip(media.tone, "v", 0.0, 4.0, 1.0);
    ProjectClip audio = clip(media.tone, "va", 0.0, 4.0, 1.0);
    video.linkId = audio.linkId = "L1";
    v.clips.push_back(video);
    a.clips.push_back(audio);
    CHECK(h.openProject(writeProjectFile(dir + "/audio_ui.json", {v, a})), "open audio timeline project");
    Timeline* tl = h.timeline();
    h.scrub(0.0);
    h.pump(300);
    const auto find = [](const std::string& id) -> ProjectClip* {
        for (auto& t : Project::instance().getTracks())
            for (auto& c : t.clips)
                if (c.id == id) return &c;
        return nullptr;
    };
    const auto within = [](double x, double y, double tolerance) { return std::abs(x - y) <= tolerance; };
    const double pps = h.timeX(1.0) - h.timeX(0.0);
    CHECK(tl->trackHeight(1) == Timeline::kAudioTrackHeight && tl->trackHeight(0) == Timeline::kVideoTrackHeight,
          "audio tracks are taller by default (room for the waveform)");

    // Waveform peaks decode in the background (sine at -18 dBFS).
    CHECK(h.waitUntil([&] {
        const auto peaks = WaveformCache::instance().peaks(find("va")->filePath);
        return peaks && peaks->complete();
    }, 15000), "waveform of the clip decoded in the background");
    if (const auto peaks = WaveformCache::instance().peaks(find("va")->filePath)) {
        float low = 0.0f;
        float high = 0.0f;
        const bool ok = peaks->range(1.0, 1.5, -1, low, high);
        std::printf("waveform: %d Hz, %d lane(s), peak %.3f / %.3f\n", peaks->rate(), peaks->channels(), low, high);
        CHECK(ok && high > 0.10f && high < 0.16f && low < -0.10f, "waveform shows the tone's level (0.125 peak)");
    }

    // Fade-in handle: drag it 0.5 s into the clip. The clip neither moves nor trims.
    {
        const QPoint handle = h.fadeHandlePoint(1, 0, true);
        h.drag(tl, handle, handle + QPoint(static_cast<int>(std::round(0.5 * pps)), 0));
        h.pump(50);
        const ProjectClip* c = find("va");
        std::printf("fade drag: fade in %.3f s, start %.3f, duration %.3f\n", c->fadeIn, c->timelineStart, c->sourceDuration);
        CHECK(within(c->fadeIn, 0.5, 1.5 / pps), "dragging the fade handle sets a 0.5 s fade in");
        CHECK(within(c->timelineStart, 1.0, 1e-9) && within(c->sourceDuration, 4.0, 1e-9) && within(find("v")->timelineStart, 1.0, 1e-9),
              "the fade handle does not move or trim the clip");
        const ClipEnvelope env = c->envelope();
        CHECK(env.gain(0.0) == 0.0 && within(env.gain(0.25), 0.5, 0.02) && within(env.gain(1.0), 1.0, 1e-9),
              "the fade is part of the clip's envelope (silence -> full level)");
        h.undo()->trigger();
        h.pump(50);
        CHECK(find("va")->fadeIn == 0.0, "undo removes the fade");
        h.action("Redo") ? h.action("Redo")->trigger() : h.redoAction()->trigger();
        h.pump(50);
        CHECK(within(find("va")->fadeIn, 0.5, 1.5 / pps), "redo restores it");
    }

    // Fade-out handle with the keyboard: select it, Left arrow lengthens it by 10 ms.
    {
        const QPoint handle = h.fadeHandlePoint(1, 0, false);
        h.drag(tl, handle, handle - QPoint(static_cast<int>(std::round(0.25 * pps)), 0));
        const double before = find("va")->fadeOut;
        h.keyPress(tl, Qt::Key_Left);
        h.keyPress(tl, Qt::Key_Left, Qt::ShiftModifier);
        const double after = find("va")->fadeOut;
        std::printf("fade out: %.3f s, after Left + Shift+Left %.3f s\n", before, after);
        CHECK(within(before, 0.25, 1.5 / pps) && within(after - before, 0.11, 1e-6), "fade handles are adjustable with the arrow keys");
    }

    // Volume line: drag it down 12 px -> clip gain in dB from the line scale.
    const int midX = h.timeX(3.0);
    {
        const int y0 = h.volumeLineY(1, 0, 0.0);
        h.drag(tl, QPoint(midX, y0), QPoint(midX, y0 + 12));
        h.pump(50);
        const double db = ClipGain::linearToDb(find("va")->volume);
        const int laneHeight = tl->clipRect(1, *find("va")).height() - 12;
        const double expected = -12.0 * (Timeline::kLineMaxDb - Timeline::kLineMinDb) / laneHeight;
        std::printf("volume line drag: %.2f dB (expected %.2f dB)\n", db, expected);
        CHECK(within(db, expected, 2.0) && db < -5.0, "dragging the volume line lowers the clip gain (shown in dB)");
        CHECK(within(find("va")->timelineStart, 1.0, 1e-9), "volume edits never move the clip");
        h.undo()->trigger();
        h.pump(50);
        CHECK(within(find("va")->volume, 1.0, 1e-9), "undo restores the clip gain");
    }

    // Double-click the line: a keyframe at the current level (nothing audible changes).
    {
        h.doubleClick(tl, QPoint(midX, h.volumeLineY(1, 0, 0.0)));
        h.pump(50);
        ProjectClip* c = find("va");
        CHECK(c->gainKeys.size() == 1 && within(c->gainKeys[0].gainDb, 0.0, 1e-6) &&
              within(c->gainKeys[0].sourceTime, c->sourceAtTimeline(3.0), 2.0 / pps), "double-click adds a volume keyframe at the line's level");
        // Drag it down (Shift: vertical only).
        const QPoint key(midX, h.volumeLineY(1, 0, 0.0));
        h.drag(tl, key, key + QPoint(0, 100), Qt::ShiftModifier);
        h.pump(50);
        c = find("va");
        std::printf("keyframe drag (fine): %.2f dB\n", c->gainKeys.empty() ? 99.0 : c->gainKeys[0].gainDb);
        CHECK(c->gainKeys.size() == 1 && c->gainKeys[0].gainDb < -5.0 && c->gainKeys[0].gainDb > -40.0, "keyframe dragged down");
        // A second keyframe later; the level between them is interpolated.
        h.doubleClick(tl, QPoint(h.timeX(4.0), h.volumeLineY(1, 0, find("va")->envelope().levelDb(3.0))));
        h.pump(50);
        c = find("va");
        CHECK(c->gainKeys.size() == 2, "second keyframe added");
        // Delete removes the selected keyframe.
        h.keyPress(tl, Qt::Key_Delete);
        h.pump(50);
        c = find("va");
        CHECK(c->gainKeys.size() == 1 && c->gainKeys[0].gainDb < -5.0, "Delete removes the selected keyframe, not the clip");
        CHECK(find("v") != nullptr, "the clips are still there");
    }

    // Track header: mute, solo, fader, resize.
    {
        h.click(tl, h.headerButtonPoint(1, "mute"));
        h.pump(50);
        CHECK(Project::instance().getTracks()[1].muted && AudioTimeline::build(Project::instance().getTracks()).empty(),
              "header M mutes the audio track (nothing left in the mix)");
        h.click(tl, h.headerButtonPoint(1, "mute"));
        h.click(tl, h.headerButtonPoint(1, "solo"));
        h.pump(50);
        CHECK(!Project::instance().getTracks()[1].muted && Project::instance().getTracks()[1].solo, "header S solos the track");
        h.click(tl, h.headerButtonPoint(1, "solo"));
        const QPoint knob = h.headerFaderKnob(1);
        h.drag(tl, knob, knob - QPoint(12, 0));
        h.pump(50);
        const double trackDb = ClipGain::linearToDb(Project::instance().getTracks()[1].volume);
        std::printf("track fader: %.2f dB\n", trackDb);
        CHECK(trackDb < -3.0 && trackDb > -30.0, "dragging the header fader sets the track volume");
        h.doubleClick(tl, h.headerFaderKnob(1));
        CHECK(within(Project::instance().getTracks()[1].volume, 1.0, 1e-9), "double-click resets the track to 0 dB");
        const QPoint grip = h.trackResizePoint(1);
        h.drag(tl, grip, grip + QPoint(0, 30));
        h.pump(50);
        CHECK(tl->trackHeight(1) == Timeline::kAudioTrackHeight + 30, "dragging the track's bottom edge resizes it");
        const QPoint master = h.masterFaderKnob();
        h.drag(tl, master, master - QPoint(6, 0));
        h.pump(50);
        CHECK(Project::instance().getMasterVolume() < 0.9, "master fader in the timeline corner sets the master volume");
        h.doubleClick(tl, h.masterFaderKnob());
        CHECK(within(Project::instance().getMasterVolume(), 1.0, 1e-9), "double-click resets the master volume");
    }

    // Speed dialog: 2x with the linked audio preserving pitch.
    const auto runSpeedDialog = [&](double speed, int audioMode, bool reverse) {
        h.setDialogHandler([&](QWidget* widget) {
            auto* dialog = qobject_cast<QDialog*>(widget);
            if (!dialog || !dialog->windowTitle().startsWith("Clip Speed")) return false;
            for (auto* spin : dialog->findChildren<QDoubleSpinBox*>()) {
                if (spin->suffix().contains(QString::fromUtf8("\xC3\x97"))) spin->setValue(speed);
            }
            for (auto* combo : dialog->findChildren<QComboBox*>()) {
                if (combo->itemText(0).startsWith("Follow the video")) combo->setCurrentIndex(audioMode);
            }
            for (auto* check : dialog->findChildren<QCheckBox*>()) {
                if (check->text().startsWith("Reverse")) check->setChecked(reverse);
            }
            dialog->accept();
            return true;
        });
        h.click(tl, h.clipPoint(0, 0, 1.0));
        h.editCommand("speed");
        h.setDialogHandler({});
        h.pump(50);
    };
    {
        runSpeedDialog(2.0, 1, false);
        const ProjectClip* cv = find("v");
        const ProjectClip* ca = find("va");
        std::printf("speed 2x: video %.3f s, audio %.3f s, audio keeps pitch %d\n", cv->sourceDuration, ca->sourceDuration, ca->preservePitch);
        CHECK(within(cv->sourceDuration, 2.0, 1e-9) && within(ca->sourceDuration, 2.0, 1e-9) && within(cv->sourceSpan(), 4.0, 1e-9),
              "2x halves the duration of the video and its linked audio, same footage");
        CHECK(ca->preservePitch && cv->linkId == ca->linkId && !cv->linkId.empty(), "linked audio follows with pitch preserved, still linked");
        CHECK(within(cv->sourceAtTimeline(2.0), 2.0, 1e-9) && within(ca->sourceAtTimeline(2.0), 2.0, 1e-9),
              "video and audio map the same timeline time to the same source time");
        const auto segments = AudioTimeline::build(Project::instance().getTracks());
        CHECK(segments.size() == 1 && segments[0].preservePitch && within(segments[0].sourceAt(0.5), 1.0, 1e-9),
              "the playback mix plays the retimed audio (time-stretch)");
        h.undo()->trigger();
        h.pump(50);
        CHECK(within(find("v")->sourceDuration, 4.0, 1e-9) && within(find("va")->sourceDuration, 4.0, 1e-9) && !find("va")->preservePitch,
              "undo restores speed, duration and pitch mode");
        runSpeedDialog(0.5, 2, false);
        CHECK(within(find("v")->sourceDuration, 8.0, 1e-9) && within(find("va")->sourceDuration, 4.0, 1e-9) && find("va")->speed.isIdentity() &&
              find("v")->linkId == find("va")->linkId, "keep original speed: audio stays 1x and linked, video becomes 8 s");
        h.undo()->trigger();
        runSpeedDialog(1.0, 0, true);
        CHECK(find("v")->speed.reverse && find("va")->speed.reverse && within(find("v")->sourceAtTimeline(1.0), 4.0, 1e-9),
              "reverse plays the footage backwards (video and linked audio)");
        h.undo()->trigger();
        h.pump(50);
    }

    // Speed curve: double-click adds a point; dragging it up speeds the clip up.
    {
        tl->setSpeedCurveVisible("v", true);
        CHECK(tl->trackHeight(0) >= 96, "showing a speed curve gives a short track room for it");
        h.doubleClick(tl, QPoint(h.timeX(3.0), h.speedLineY(0, 0, 1.0)));
        h.pump(50);
        CHECK(find("v")->speed.points.size() == 1 && within(find("v")->sourceDuration, 4.0, 1e-9),
              "double-click on the speed curve adds a point (no timing change yet)");
        const QPoint point(h.timeX(3.0), h.speedLineY(0, 0, 1.0));
        h.drag(tl, point, QPoint(point.x(), h.speedLineY(0, 0, 2.0)));
        h.pump(50);
        const ProjectClip* cv = find("v");
        std::printf("speed curve drag: %zu point(s), speed %.2f, duration %.3f s (audio %.3f s)\n", cv->speed.points.size(),
                    cv->speed.points.empty() ? 0.0 : cv->speed.points[0].speed, cv->sourceDuration, find("va")->sourceDuration);
        CHECK(cv->speed.points.size() == 1 && cv->speed.points[0].speed > 1.3 && cv->sourceDuration < 3.2,
              "dragging the speed point up shortens the clip");
        CHECK(within(find("va")->sourceDuration, cv->sourceDuration, 1e-9), "the linked audio follows the speed curve");
        h.undo()->trigger(); // the drag
        h.undo()->trigger(); // the added point
        h.pump(50);
        CHECK(find("v")->speed.isIdentity() && within(find("v")->sourceDuration, 4.0, 1e-9), "undo restores constant speed");
        h.undo()->trigger(); // the track height for the curve
        h.pump(50);
        CHECK(tl->trackHeight(0) == Timeline::kVideoTrackHeight, "undo restores the track height");
        tl->setSpeedCurveVisible("v", false);
    }

    // What playback hears: the fade in and the clip keyframe level, through
    // the device path (capture tap), against the envelope.
    const auto status = AudioEngine::instance().status();
    if (status.streamOpen) {
        ProjectClip* c = find("va");
        c->gainKeys.clear();
        c->volume = 1.0;
        c->fadeIn = 1.0;
        c->fadeInOutside = 0.0;
        c->fadeOut = 0.0;
        h.scrub(1.0);
        h.pump(200);
        AudioEngine::instance().setOutputCapture(static_cast<int>(status.sampleRate * 3));
        h.togglePlayback();
        h.pump(1600);
        h.togglePlayback();
        const std::vector<float> captured = AudioEngine::instance().takeOutputCapture();
        size_t first = 0;
        while (first < captured.size() / 2 && std::abs(captured[first * 2]) < 1e-6f) ++first;
        const auto rmsAt = [&](double from, double to) {
            double sum = 0.0;
            int count = 0;
            for (size_t i = first + static_cast<size_t>(from * status.sampleRate);
                 i < first + static_cast<size_t>(to * status.sampleRate) && i < captured.size() / 2; ++i) {
                sum += static_cast<double>(captured[i * 2]) * captured[i * 2];
                ++count;
            }
            return count ? std::sqrt(sum / count) : 0.0;
        };
        const double early = rmsAt(0.15, 0.25);   // fade at ~20%
        const double late = rmsAt(1.1, 1.3);      // after the fade
        std::printf("playback of the fade: rms %.4f at 0.2 s, %.4f at 1.2 s (ratio %.3f, expected ~0.2)\n", early, late,
                    late > 0.0 ? early / late : 0.0);
        CHECK(late > 0.05 && early / late > 0.12 && early / late < 0.28, "playback applies the fade drawn on the timeline");
        CHECK(h.trackMeterLevel(1) > 0.01f || h.masterMeterLevel() > 0.01f, "track / master meters showed the played audio");
        c = find("va");
        c->fadeIn = 0.0;
    } else {
        std::printf("[SKIP] audio timeline playback check (no output device)\n");
    }

    // Save and reopen keeps fades, keyframes, heights and the pitch mode.
    {
        ProjectClip* c = find("va");
        c->fadeIn = 0.4;
        c->fadeOutShape = FadeShape::EqualPower;
        c->gainKeys = {{2.0, -6.0, true}};
        c->preservePitch = true;
        CHECK(h.saveProjectTo(dir + "/audio_ui_saved.json"), "save audio project");
        CHECK(h.openProject(dir + "/audio_ui_saved.json"), "reopen audio project");
        const ProjectClip* r = find("va");
        CHECK(r && within(r->fadeIn, 0.4, 1e-9) && r->fadeOutShape == FadeShape::EqualPower && r->gainKeys.size() == 1 &&
              r->gainKeys[0].smooth && r->preservePitch && tl->trackHeight(1) == Timeline::kAudioTrackHeight + 30,
              "fades, keyframes, pitch mode and track height survive save and reopen");
    }
    // Sticky header: scrolled sideways, the header column stays at the view's
    // left edge and clicks there reach the header, not the clip underneath.
    if (auto* scroll = qobject_cast<QScrollArea*>(tl->parentWidget() ? tl->parentWidget()->parentWidget() : nullptr)) {
        for (int i = 0; i < 22; ++i) tl->zoomIn();
        h.pump(150);
        QScrollBar* bar = scroll->horizontalScrollBar();
        bar->setValue(std::min(bar->maximum(), h.timeX(1.5) - Timeline::kHeaderWidth - 40));
        h.pump(150);
        const int left = bar->value();
        std::printf("sticky header: scrolled to %d px, header at %d px\n", left, tl->headerLeft());
        CHECK(left > 0 && tl->headerLeft() == left, "the track header column stays visible when the timeline is scrolled");
        const bool mutedBefore = Project::instance().getTracks()[1].muted;
        h.click(tl, h.headerButtonPoint(1, "mute"));
        CHECK(Project::instance().getTracks()[1].muted != mutedBefore, "header buttons work while scrolled (above the clips)");
        h.click(tl, h.headerButtonPoint(1, "mute"));
        bar->setValue(0);
        for (int i = 0; i < 22; ++i) tl->zoomOut();
        h.pump(100);
    }

    // Paint cost on a busier timeline: 6 audio tracks x 10 clips with
    // waveforms, keyframes and fades, plus the video track (info only).
    {
        auto tracksBackup = Project::instance().getTracks();
        auto& tracks = Project::instance().getTracks();
        for (int t = 0; t < 6; ++t) {
            TimelineTrack extra = track(10 + t, TimelineTrackType::Audio);
            for (int k = 0; k < 10; ++k) {
                ProjectClip piece = clip(media.tone, "busy" + std::to_string(t) + "_" + std::to_string(k), 0.5, 2.0, k * 2.0);
                piece.fadeIn = 0.2;
                piece.fadeOut = 0.3;
                piece.gainKeys = {{1.0, -6.0, false}, {2.0, -2.0, true}};
                extra.clips.push_back(piece);
            }
            tracks.push_back(extra);
        }
        tl->zoomFit(tl->visibleRegion().boundingRect().width());
        h.pump(200);
        QElapsedTimer paintTimer;
        paintTimer.start();
        for (int i = 0; i < 20; ++i) tl->repaint();
        std::printf("timeline paint, 7 tracks / 61 clips with waveforms and automation (%d x %d px view): %.2f ms per frame\n",
                    tl->visibleRegion().boundingRect().width(), tl->visibleRegion().boundingRect().height(),
                    paintTimer.nsecsElapsed() / 1.0e6 / 20.0);
        // Whole widget (every track drawn, as when the timeline panel is tall).
        paintTimer.restart();
        QSize full;
        for (int i = 0; i < 5; ++i) full = tl->grab().size();
        std::printf("timeline full render, 7 tracks / 61 clips (%d x %d px): %.2f ms per frame\n", full.width(), full.height(),
                    paintTimer.nsecsElapsed() / 1.0e6 / 5.0);
        // What playback repaints per frame: the strips under the old and new playhead.
        paintTimer.restart();
        for (int i = 0; i < 40; ++i) {
            const int x = h.timeX(2.0 + i * 0.033);
            tl->repaint(QRect(x - 8, 0, 17, tl->height()));
        }
        std::printf("timeline playhead update (one strip, all tracks): %.3f ms per frame\n", paintTimer.nsecsElapsed() / 1.0e6 / 40.0);
        tracks = tracksBackup;
        tl->pruneSelection();
        h.pump(100);
    }

    // Opt-in screenshots of the timeline (Z_EDITOR_SCREENSHOTS=<folder>).
    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        tl->setDuration(6.5);
        tl->zoomFit(tl->visibleRegion().boundingRect().width());
        auto& tracks = Project::instance().getTracks();
        tracks[1].height = 110;
        ProjectClip* c = find("va");
        c->fadeIn = 0.6;
        c->fadeInOutside = 0.0;
        c->fadeOut = 0.8;
        c->fadeOutShape = FadeShape::EqualPower;
        c->gainKeys = {{1.4, -3.0, false}, {2.2, -14.0, true}, {3.0, -2.0, false}};
        c->volume = 1.0;
        h.scrub(2.0);
        h.pump(400);
        tl->grab().save(shots + "/timeline_audio.png");
        // A speed ramp on the linked pair (slow into 0.4x, then 2x).
        ClipSpeed ramp;
        ramp.points = {{0.8, 1.0}, {1.6, 0.4}, {2.6, 2.0}};
        for (const char* id : {"v", "va"}) {
            ProjectClip* clipToRamp = find(id);
            clipToRamp->speed = ramp;
            clipToRamp->sourceDuration = ClipTime::durationForSpan(clipToRamp->sourceStart, 4.0, ramp);
        }
        tl->setSpeedCurveVisible("v", true);
        tl->setDuration(12.0);
        h.scrub(2.0);
        h.pump(400);
        tl->grab().save(shots + "/timeline_speed.png");
        std::printf("screenshots saved to %s\n", qPrintable(shots));
        // Paint cost of the visible timeline with waveforms, keys and a speed curve.
        QElapsedTimer paintTimer;
        paintTimer.start();
        for (int i = 0; i < 20; ++i) tl->repaint();
        std::printf("timeline paint (waveform, automation, speed curve, %d px wide view): %.2f ms per frame\n",
                    tl->visibleRegion().boundingRect().width(), paintTimer.nsecsElapsed() / 1.0e6 / 20.0);
    }
    h.markSaved();
    pass("Audio timeline: waveform, fade handles, volume line and keyframes, header controls, speed dialog, speed curve, playback");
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

// Opt-in diagnostic (Z_EDITOR_TESTS=audiodiag), not part of the default run.
// Repeats the scenario of testAudioPlaybackInEditor and timestamps every
// underrun against the moment Play was pressed, with the audio position at
// that moment. Z_AUDIO_TRIALS sets the repetitions (default 10) and
// Z_AUDIO_SETTLE_MS a pause between the scrub and Play (the test uses none).
static void diagnoseAudioUnderruns(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v = track(1);
    TimelineTrack a = track(2, TimelineTrackType::Audio);
    v.clips.push_back(clip(media.tone, "v", 0.0, 4.0, 0.0));
    a.clips.push_back(clip(media.tone, "a1", 0.0, 4.0, 0.0));
    a.clips.push_back(clip(media.tone, "a2", 1.0, 2.0, 1.0));
    const QString project = writeProjectFile(dir + "/audiodiag.json", {v, a});
    const int requestedTrials = qEnvironmentVariableIntValue("Z_AUDIO_TRIALS");
    const int trials = requestedTrials > 0 ? requestedTrials : 10;
    const int settleMs = qEnvironmentVariableIntValue("Z_AUDIO_SETTLE_MS");
    int failing = 0;
    for (int trial = 0; trial < trials; ++trial) {
        if (!h.openProject(project)) {
            std::printf("[AUDIODIAG] could not open the project\n");
            return;
        }
        h.scrub(0.0);
        if (settleMs > 0) h.pump(settleMs);
        const auto before = AudioEngine::instance().status();
        if (!before.streamOpen) {
            std::printf("[AUDIODIAG] no output device: %s\n", before.error.c_str());
            return;
        }
        struct Sample {
            double ms = 0.0;
            uint64_t audible = 0;
            uint64_t underruns = 0;
            double playhead = 0.0;
        };
        std::vector<Sample> samples;
        samples.reserve(4096);
        std::atomic<bool> sampling{true};
        QElapsedTimer clock;
        clock.start();
        std::thread sampler([&] {
            while (sampling.load(std::memory_order_acquire)) {
                const auto status = AudioEngine::instance().status();
                samples.push_back({clock.nsecsElapsed() / 1.0e6, status.audibleCallbacks, status.underruns,
                                   AudioEngine::instance().getPlayheadTime()});
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        const double playAt = clock.nsecsElapsed() / 1.0e6;
        h.togglePlayback();
        h.pump(1500);
        sampling.store(false, std::memory_order_release);
        sampler.join();
        h.togglePlayback();
        h.markSaved();
        double firstAudible = -1.0;
        QStringList events;
        uint64_t previousUnderruns = before.underruns;
        for (const Sample& sample : samples) {
            if (firstAudible < 0.0 && sample.ms >= playAt && sample.audible > before.audibleCallbacks) {
                firstAudible = sample.ms - playAt;
            }
            if (sample.underruns > previousUnderruns) {
                events << QString("+%1 ms (audio at %2 s)").arg(sample.ms - playAt, 0, 'f', 1).arg(sample.playhead, 0, 'f', 3);
                previousUnderruns = sample.underruns;
            }
        }
        const uint64_t underruns = AudioEngine::instance().status().underruns - before.underruns;
        if (underruns > 0) ++failing;
        std::printf("[AUDIODIAG] trial %d, settle %d ms: underruns %llu, first audible +%.1f ms%s%s\n", trial + 1,
            settleMs, static_cast<unsigned long long>(underruns), firstAudible, events.isEmpty() ? "" : ", underrun ",
            qPrintable(events.join(", ")));
        std::fflush(stdout);
    }
    std::printf("[AUDIODIAG] %d of %d trials had underruns (settle %d ms)\n", failing, trials, settleMs);
}

#ifdef Z_HAS_OPENCV_DNN
static void testPointMotion(EditorHarness& h, const QString& dir) {
    const auto video = dir + "/tracking.mp4";
    CHECK(ffmpeg({"-f", "lavfi", "-i", "color=c=black:s=768x360:d=2:r=25,drawgrid=w=27:h=19:t=2:c=white,crop=640:360:2*n:0",
        "-c:v", "libx264", "-g", "12", "-pix_fmt", "yuv420p", video}), "generate moving texture");
    auto layer = track(1);
    layer.clips.push_back(clip(video, "point", 0, 2, 0));
    CHECK(h.openProject(writeProjectFile(dir + "/point.json", {layer})), "open point project");
    h.selectClip(0, 0);
    h.scrub(1.0);
    h.pump(200);
    auto* cancel = h.window().findChild<QPushButton*>("cancelScan");
    auto* pause = h.window().findChild<QPushButton*>("pauseScan");
    auto* status = h.window().findChild<QLabel*>("pointStatus");
    for (bool backwards : {false, true}) {
        h.createMask();
        auto& masks = Project::instance().getTracks().front().clips.front().masks;
        const auto before = masks.size();
        auto* button = h.window().findChild<QPushButton*>(backwards ? "followBackward" : "followForward");
        button->click();
        CHECK(cancel->isEnabled(), "point job starts");
        pause->click();
        h.pump(80);
        CHECK(pause->isChecked() && masks.size() == before, "paused job does not publish partial keys");
        pause->click();
        CHECK(h.waitUntil([&] { return !cancel->isEnabled(); }, 15000), "feature job settles");
        std::printf("[INFO] %s\n", qPrintable(status->text()));
        CHECK(masks.size() == before + 1, "tracking adds a separate mask");
        if (masks.size() != before + 1) continue;
        const auto& keys = masks.back().posXCurve.getKeyframes();
        CHECK(keys.size() >= 10, "at least ten solved positions");
        double worst = 0.0;
        for (const auto& k : keys) {
            if (std::abs(k.time * 25 - std::round(k.time * 25)) > 0.001) continue; // range guard, not a sample
            const double expected = 320.0 - 50.0 * (k.time - 1.0);
            worst = std::max(worst, std::abs(640.0 * k.value - expected));
        }
        std::printf("[INFO] point max error %.2f px\n", worst);
        CHECK(worst <= 3.0, "point follows known motion within three pixels");
    }
    pass("testPointMotion");
}
#endif

static void measureAnalysis(EditorHarness& h, const QString& dir, const QString& input, double length) {
    auto trackVideo = track(1);
    const double start = qEnvironmentVariable("Z_SCAN_START").toDouble();
    trackVideo.clips.push_back(clip(input, "long-run", start, length, 0));
    CHECK(h.openProject(writeProjectFile(dir + "/long.json", {trackVideo})), "open analysis fixture");
    h.selectClip(0,0);
    auto* mode = h.window().findChild<QCheckBox*>("scanEveryFrame");
    auto* run = h.window().findChild<QPushButton*>("scanEntireClip");
    mode->setChecked(true);
    h.pump(500);
    h.clearPaints();
    h.startHeartbeat();
    QElapsedTimer timer;
    timer.start();
    run->click();
    std::vector<double> paints;
    int missed = 0;
    const auto initial = privateBytes();
    qint64 peak = initial;
    for (int i = 1; !run->isEnabled() && timer.elapsed() < 180000; ++i) {
        h.pump(350);
        if (run->isEnabled()) break;
        const double target = std::fmod(i * 1.7, length - 0.2);
        const auto since = h.nowNs();
        h.scrub(target);
        const auto painted = h.waitForPaint(since, [&](const EditorHarness::Paint& p) {
            return std::isfinite(p.pts) && std::abs(start+target-p.pts) < .041 && std::abs(target-p.playhead) < .001;
        }, 1000);
        if (painted < 0) ++missed;
        else paints.push_back((painted-since)/1e6);
        peak = std::max(peak, privateBytes());
    }
    h.stopHeartbeat();
    auto gaps = h.heartbeatGapsMs();
    std::sort(paints.begin(), paints.end());
    std::sort(gaps.begin(), gaps.end());
    auto pct = [](const auto& samples, double p) {
        return samples.empty() ? -1.0 : samples[size_t((samples.size()-1)*p)];
    };
    const auto elapsed = timer.elapsed();
    const auto scan = Project::instance().getTracks().front().clips.front().detectionScan;
    const ScanPages::View rows(scan);
    const auto subjects = ScanPages::subjects(rows,start,start+length);
    int people=0, visible=0;
    for (const auto& s : subjects) if (s.label == "person") ++people;
    for (int i=0; i<rows.size(); ++i) {
        bool person=false;
        for (const auto& b : ScanPages::boxes(rows.at(i))) person |= b.toArray().at(1).toString()=="person";
        visible += person;
    }
    std::printf("[LONG] frames=%d pages=%d wallMs=%lld paints=%d missed=%d paint50=%.2f paint95=%.2f gap95=%.2f maxGap=%.2f peakMiB=%.1f personIDs=%d personFrames=%d\n",
        int(rows.size()),int(rows.pageList().size()),(long long)elapsed,int(paints.size()),missed,pct(paints,.5),pct(paints,.95),pct(gaps,.95),pct(gaps,1),peak/1048576.0,people,visible);
    CHECK(!rows.isEmpty() && run->isEnabled(), "long scan finished");
    if (qEnvironmentVariableIsSet("Z_EXPECT_SCAN_COUNT")) {
        CHECK(rows.size() == qEnvironmentVariableIntValue("Z_EXPECT_SCAN_COUNT"), "all requested source frames scanned");
    }
    mode->setChecked(false);
    pass("measureAnalysis");
}

static void testScanPages() {
    const auto sample = [](int t, int id, double x=.1) {
        return QJsonArray{t, 640, 360, QJsonArray{QJsonArray{id, "person", .8, x, .2, .3, .4}}};
    };
    ScanPages::Builder original, incoming;
    for (int i=0; i<200; ++i) original.append(sample(i, 42));
    for (int i=70; i<90; ++i) incoming.append(sample(i, 1));
    const QJsonObject baseline{{"pages",original.finish()}, {"interval",1}};
    const QJsonObject patch{{"pages", incoming.finish()}};
    int detached = 0;
    const auto merged = ScanPages::replace(baseline, ScanPages::View(patch), 70, 90, detached);
    const ScanPages::View before(baseline), after(merged);
    CHECK(after.size() == 200 && detached == 0, "both seams agree on the same identity");
    for (int i=0; i<200; ++i) CHECK(before.at(i) == after.at(i), "sample time and identity preserved");
    CHECK(before.pageList().first() == after.pageList().first(), "untouched first page preserved");
    CHECK(before.pageList().last() == after.pageList().last(), "untouched last page preserved");
    ScanPages::Builder conflict;
    for (int i=0; i<200; ++i) conflict.append(sample(i, i<80 ? 42 : 43));
    const auto split = ScanPages::replace(QJsonObject{{"pages",conflict.finish()}}, ScanPages::View(patch),70,90,detached);
    CHECK(detached==1 && ScanPages::boxes(ScanPages::View(split).at(75)).first().toArray().at(0).toInt() > 43,
        "disagreement creates a fresh identity rather than stealing either name");
    const ScanPages::View legacy(QJsonObject{{"samples",QJsonArray{sample(0,7)}}});
    CHECK(legacy.size()==1 && legacy.at(0)==sample(0,7), "read existing unpaged projects");
    YoloModelInfo unsupported;
    unsupported.task = "pose";
    CHECK(!unsupported.incompatibility().empty(), "reject pose before loading");
    unsupported.task = "segment";
    unsupported.inputs.push_back({"image", "FP32", {"1","3","height","width"}});
    CHECK(unsupported.incompatibility().empty(), "symbolic dimensions accepted");
    unsupported.inputs[0].precision = "UINT8";
    CHECK(!unsupported.incompatibility().empty(), "unsupported input type rejected");
    pass("testScanPages");
}

static void testVariableRate(EditorHarness& h, const QString& dir) {
    const auto file = dir + "/variable.mp4";
    CHECK(ffmpeg({"-f","lavfi","-i","testsrc2=s=320x180:r=30:d=3", "-vf", "select='lt(n,30)+gte(n,30)*not(mod(n,3))'",
                  "-fps_mode","vfr", "-c:v","libx264","-bf","3","-g","60",file}), "generated variable-rate B-frame clip");
    auto layer = track(1);
    layer.clips.push_back(clip(file, "variable", 0, 2.95, 0));
    CHECK(h.openProject(writeProjectFile(dir+"/vfr.json",{layer})), "open VFR project");
    h.selectClip(0,0);
    auto* mode = h.window().findChild<QCheckBox*>("scanEveryFrame");
    auto* run = h.window().findChild<QPushButton*>("scanEntireClip");
    mode->setChecked(true);
    run->click();
    CHECK(h.waitUntil([&]{ return run->isEnabled(); },30000), "every-frame scan settled");
    const ScanPages::View scan(Project::instance().getTracks().front().clips.front().detectionScan);
    std::printf("[VFR] %d rows: %s\n", int(scan.size()), qPrintable(h.window().findChild<QLabel*>("scanStatus")->text()));
    CHECK(scan.size()==50, "VFR sample count includes delayed frames");
    for (int i=0; i<scan.size(); ++i) {
        const double expected = i<30 ? i/30.0 : 1.0 + (i-30)/10.0;
        CHECK(std::abs(ScanPages::timeOf(scan.at(i))-expected)<1e-6,"VFR source presentation time");
    }
    mode->setChecked(false);
    pass("testVariableRate");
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
    const bool fullRate = qEnvironmentVariableIsSet("Z_SCAN_25FPS") && !reference.isEmpty();
    const int expectedSamples = fullRate ? 75 : 3;
    if (fullRate) h.window().findChild<QSlider*>("scanIntervalMs")->setValue(40);
    h.scrub(0.25);
    h.pump(250);
    start->click();
    CHECK(!start->isEnabled() && cancel->isEnabled(), "scan queued");
    h.scrub(1.25);
    CHECK(h.waitUntil([&] { return start->isEnabled(); }, 90000), "scan finishes while scrubbing");
    const auto* status = h.window().findChild<QLabel*>("scanStatus");
    if (status) std::printf("[INFO] %s\n", qPrintable(status->text()));
    CHECK(bar->maximum() == expectedSamples && bar->value() == expectedSamples, "progress covers all three seconds, not the exclusive out point");
    auto scan = [] { return Project::instance().getTracks().front().clips.front().detectionScan; };
    CHECK(ScanPages::View(scan()).size() == expectedSamples, "scan committed to clip");
    h.scrub(0.25);
    h.pump(250);
    const ScanPages::View stored(scan());
    for (qsizetype i = 0; i < stored.size(); ++i) {
        const auto row = stored.at(i).toArray();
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
        if (!reference.isEmpty()) {
            const auto* make = h.window().findChild<QPushButton*>("createSubjectMask");
            CHECK(make, "subject mask action available");
            if (make) h.window().findChild<QPushButton*>("createSubjectMask")->click();
            const auto& masks = Project::instance().getTracks().front().clips.front().masks;
            CHECK(!masks.empty() && !masks.front().pathKeyframes.empty(), "selected track produces editable path keys");
            if (!masks.empty() && masks.front().name.find("silhouette") != std::string::npos) {
                CHECK(masks.front().pathKeyframes.size() >= 2, "segmentation uses changing paths, not just a transform");
            }
        }
        objects->item(0)->setCheckState(Qt::Unchecked);
    }
    h.markRange(1.0, 2.0);
    auto* browse = h.window().findChild<QPushButton*>("browseSubjects");
    browse->click();
    CHECK(h.window().findChild<QListWidget*>("rangeSubjects")->count() > 0, "subjects indexed inside marked range");
    const auto oldScan = scan();
    h.window().findChild<QPushButton*>("scanMarkedRange")->click();
    CHECK(h.waitUntil([&] { return start->isEnabled(); }, 30000), "interval completed");
    CHECK(scan().value("revision") != oldScan.value("revision"), "interval was committed");
    CHECK(scan().value("names") == oldScan.value("names"), "interval retains aliases");
    const ScanPages::View revised(scan());
    CHECK(revised.at(0) == stored.at(0) && revised.at(revised.size()-1) == stored.at(stored.size()-1), "unmarked samples unchanged");
    h.markRange(-1, -1);
    auto* maskOn = h.window().findChild<QCheckBox*>("maskTrackedSubjects");
    auto* shape = h.window().findChild<QComboBox*>("effectMaskShape");
    auto* guides = h.window().findChild<QComboBox*>("guideStyle");
    CHECK(maskOn->isChecked(), "a successful scan automatically enables effect masking");
    CHECK(guides->currentData().toInt() == -1, "guides follow mask geometry by default");
    DetectionBox subject;
    subject.x = subject.y = .1f;
    subject.w = subject.h = .8f;
    subject.outlineIsSemantic = true;
    subject.outline = {{.5f,.1f},{.9f,.5f},{.5f,.9f},{.1f,.5f}};
    const auto matte = [&] {
        return Detector::buildMaskFromBoxes(100,100,{subject},0,static_cast<DetectionShape>(shape->currentData().toInt()));
    };
    CHECK(!matte()[15*100+15] && matte()[50*100+50], "Auto follows a segmentation contour");
    shape->setCurrentIndex(shape->findData(int(DetectionShape::Ellipse)));
    CHECK(!matte()[15*100+15] && matte()[25*100+25], "Ellipse does not inherit the contour");
    shape->setCurrentIndex(shape->findData(int(DetectionShape::Rectangle)));
    CHECK(matte()[15*100+15] && matte()[50*100+50], "Box fills corners instead of following the contour");
    CHECK(scan().value("effectMask").toObject().value("shape").toInt(-1) == int(DetectionShape::Rectangle), "Box changes the actual clip setting");
    const auto saved = scan();
    const auto beforeMasks = Project::instance().getTracks().front().clips.front().masks;
    const auto path = dir + "/scanned.json";
    CHECK(Project::instance().save(path.toStdString()), "save scan");
    CHECK(h.openProject(path), "reopen scan project");
    CHECK(scan() == saved, "all saved scan data round trips");
    h.scrub(0.1);
    h.pump(200);
    CHECK(maskOn->isChecked() && shape->currentData().toInt() == int(DetectionShape::Rectangle), "automatic box mask restored");
    const auto& reopened = Project::instance().getTracks().front().clips.front().masks;
    CHECK(reopened.size() == beforeMasks.size(), "subject mask count round trips");
    if (!beforeMasks.empty() && !reopened.empty()) {
        CHECK(reopened.front().pathKeyframes.size() == beforeMasks.front().pathKeyframes.size(), "all silhouette keys restored");
        for (double localTime : {0.0, 1.1, 2.2}) {
            const auto original = MaskGenerator::renderMask(640, 360, beforeMasks, localTime);
            CHECK(original == MaskGenerator::renderMask(640, 360, reopened, localTime), "subject matte pixels restored");
        }
    }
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

// ------------------------------------------------------------ tracked mask modes
//
// Opt-in (Z_EDITOR_TESTS=maskmodes) on real footage (Z_MASK_FOOTAGE, from
// Z_MASK_START source seconds for Z_MASK_SECONDS) with a segmentation model
// (first entry of Z_TEST_YOLO_MODELS). The clip is scanned frame by frame,
// one tracked person is kept, Thermal Vision is applied, and the share of the
// effect in every rendered pixel is measured against the subject's box for
// Box border and Invert: full-size render, preview widget, a real export and
// save/reopen. Z_MASK_MODES_OUT keeps the frames and a metrics JSON.

namespace maskmodes {

struct Frame {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba; // top-down rows

    bool valid() const {
        return width > 0 && height > 0 && rgba.size() == size_t(width) * size_t(height) * 4;
    }
    const uint8_t* at(int x, int y) const {
        return rgba.data() + (size_t(y) * size_t(width) + size_t(x)) * 4;
    }
    QImage image() const {
        return valid() ? QImage(rgba.data(), width, height, width * 4, QImage::Format_RGBA8888).copy() : QImage();
    }
};

Frame fromImage(const QImage& source) {
    const QImage converted = source.convertToFormat(QImage::Format_RGBA8888);
    Frame frame;
    frame.width = converted.width();
    frame.height = converted.height();
    frame.rgba.resize(size_t(frame.width) * size_t(frame.height) * 4);
    for (int y = 0; y < frame.height; ++y) {
        std::memcpy(frame.rgba.data() + size_t(y) * size_t(frame.width) * 4,
            converted.constScanLine(y), size_t(frame.width) * 4);
    }
    return frame;
}

// The export render path (same pipeline as preview) at an exact size.
Frame render(EditorHarness& h, QSize size) {
    Frame frame;
    frame.width = size.width();
    frame.height = size.height();
    if (!h.gl()->renderExportFrame(frame.width, frame.height, frame.rgba)) frame.rgba.clear();
    return frame;
}

// Share of the effect in each pixel of `out`: 0 = untouched source, 1 = the
// full-frame effect. NaN where the effect hardly changes the pixel.
std::vector<float> effectShare(const Frame& source, const Frame& effected, const Frame& out) {
    std::vector<float> share(size_t(source.width) * size_t(source.height), std::numeric_limits<float>::quiet_NaN());
    if (!source.valid() || !effected.valid() || !out.valid()) return share;
    for (int y = 0; y < source.height; ++y) {
        for (int x = 0; x < source.width; ++x) {
            const uint8_t* s = source.at(x, y);
            const uint8_t* e = effected.at(x, y);
            const uint8_t* o = out.at(x, y);
            float dot = 0.0f;
            float norm = 0.0f;
            for (int c = 0; c < 3; ++c) {
                const float d = float(e[c]) - float(s[c]);
                dot += (float(o[c]) - float(s[c])) * d;
                norm += d * d;
            }
            if (norm >= 40.0f * 40.0f) share[size_t(y) * size_t(source.width) + size_t(x)] = dot / norm;
        }
    }
    return share;
}

// Detector boxes are normalized with y=0 at the bottom; frames are top-down.
struct PixelBox {
    double left = 0.0;
    double top = 0.0;
    double right = 0.0;
    double bottom = 0.0;
};

PixelBox pixelBox(const DetectionBox& box, int width, int height, double padding) {
    return {box.x * width - padding, (1.0 - box.y - box.h) * height - padding,
            (box.x + box.w) * width + padding, (1.0 - box.y) * height + padding};
}

// Positive: distance from the pixel centre to the nearest edge, inside the
// box. Negative: distance to the box, outside it.
double depth(const PixelBox& b, int x, int y) {
    const double px = x + 0.5;
    const double py = y + 0.5;
    const double inside = std::min(std::min(px - b.left, b.right - px), std::min(py - b.top, b.bottom - py));
    if (inside >= 0.0) return inside;
    const double dx = std::max({b.left - px, 0.0, px - b.right});
    const double dy = std::max({b.top - py, 0.0, py - b.bottom});
    return -std::hypot(dx, dy);
}

struct Region {
    long measured = 0;
    long effected = 0; // share above one half
    double shareSum = 0.0;

    void add(float share) {
        if (std::isnan(share)) return;
        ++measured;
        if (share > 0.5f) ++effected;
        shareSum += share;
    }
    double effectedFraction() const { return measured ? double(effected) / double(measured) : 0.0; }
    double untouchedFraction() const { return measured ? 1.0 - effectedFraction() : 0.0; }
    double mean() const { return measured ? shareSum / double(measured) : 0.0; }
};

// Pixels whose depth relative to `box` lies in [lo, hi).
Region band(const std::vector<float>& share, int width, int height, const PixelBox& box, double lo, double hi) {
    Region region;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const double d = depth(box, x, y);
            if (d >= lo && d < hi) region.add(share[size_t(y) * size_t(width) + size_t(x)]);
        }
    }
    return region;
}

Region whole(const std::vector<float>& share) {
    Region region;
    for (float value : share) region.add(value);
    return region;
}

// Mean |inverted - (1 - normal)| and the fraction of pixels within 0.1.
std::pair<double, double> complementError(const std::vector<float>& inverted, const std::vector<float>& normal) {
    double sum = 0.0;
    long count = 0;
    long close = 0;
    for (size_t i = 0; i < inverted.size() && i < normal.size(); ++i) {
        if (std::isnan(inverted[i]) || std::isnan(normal[i])) continue;
        const double error = std::abs(double(inverted[i]) - (1.0 - double(normal[i])));
        sum += error;
        ++count;
        if (error <= 0.1) ++close;
    }
    return {count ? sum / double(count) : 1.0, count ? double(close) / double(count) : 0.0};
}

// Median effected run, in pixels, across the box's left and right edges on the
// middle half of its rows (the visible thickness of a vertical border).
double borderThickness(const std::vector<float>& share, int width, int height, const PixelBox& box) {
    std::vector<int> runs;
    const int top = std::max(0, int(std::floor(box.top + (box.bottom - box.top) * 0.25)));
    const int bottom = std::min(height, int(std::ceil(box.bottom - (box.bottom - box.top) * 0.25)));
    const double middle = (box.left + box.right) * 0.5;
    for (int y = top; y < bottom; ++y) {
        for (int side = 0; side < 2; ++side) {
            const double edge = side == 0 ? box.left : box.right;
            if (edge < 0.0 || edge > width) continue;
            int run = 0;
            bool unknown = false;
            const int from = std::max(0, int(std::floor(std::min(edge, middle))) - 4);
            const int to = std::min(width, int(std::ceil(std::max(edge, middle))) + 4);
            for (int x = from; x < to; ++x) {
                if (std::abs(x + 0.5 - edge) > std::abs(x + 0.5 - middle)) continue; // this edge's half only
                const float value = share[size_t(y) * size_t(width) + size_t(x)];
                if (std::isnan(value)) {
                    unknown = true;
                    break;
                }
                if (value > 0.5f) ++run;
            }
            if (!unknown) runs.push_back(run);
        }
    }
    if (runs.empty()) return -1.0;
    std::nth_element(runs.begin(), runs.begin() + runs.size() / 2, runs.end());
    return runs[runs.size() / 2];
}

// Area-averages a full-size share map to another size (NaNs skipped).
std::vector<float> resample(const std::vector<float>& share, QSize from, QSize to) {
    std::vector<float> out(size_t(to.width()) * size_t(to.height()), std::numeric_limits<float>::quiet_NaN());
    for (int y = 0; y < to.height(); ++y) {
        const int y0 = y * from.height() / to.height();
        const int y1 = std::max(y0 + 1, (y + 1) * from.height() / to.height());
        for (int x = 0; x < to.width(); ++x) {
            const int x0 = x * from.width() / to.width();
            const int x1 = std::max(x0 + 1, (x + 1) * from.width() / to.width());
            double sum = 0.0;
            int count = 0;
            for (int sy = y0; sy < y1; ++sy) {
                for (int sx = x0; sx < x1; ++sx) {
                    const float value = share[size_t(sy) * size_t(from.width()) + size_t(sx)];
                    if (std::isnan(value)) continue;
                    sum += value;
                    ++count;
                }
            }
            if (count > 0) out[size_t(y) * size_t(to.width()) + size_t(x)] = float(sum / count);
        }
    }
    return out;
}

QJsonObject regionJson(const Region& region) {
    return {{"measured", qint64(region.measured)}, {"effected", region.effectedFraction()}, {"mean", region.mean()}};
}

QJsonObject boxJson(const PixelBox& box) {
    return {{"left", box.left}, {"top", box.top}, {"right", box.right}, {"bottom", box.bottom}};
}

struct Mode {
    DetectionShape shape = DetectionShape::Outline;
    bool inverted = false;
    int width = 6;
    int feather = 0;
    int padding = 0;
};

} // namespace maskmodes

static void testTrackedMaskModes(EditorHarness& h, const QString& dir, const QString& footage, const QString& model) {
    using namespace maskmodes;
    std::setvbuf(stdout, nullptr, _IONBF, 0); // progress is visible while the scan runs
    const QString outDir = qEnvironmentVariable("Z_MASK_MODES_OUT");
    if (!outDir.isEmpty()) QDir().mkpath(outDir);
    QJsonObject metrics;
    const auto keep = [&](const QString& name, const QImage& image) {
        if (!outDir.isEmpty() && !image.isNull()) image.save(outDir + "/" + name + ".png");
    };

    // Choose the model in the Detect panel, as a user would.
    auto* dock = h.window().findChild<QDockWidget*>("panelDetect");
    auto* combo = h.window().findChild<QComboBox*>("yoloModelCombo");
    CHECK(dock && combo, "Detect panel exists");
    if (!dock || !combo) return;
    dock->show();
    dock->raise();
    const int modelIndex = combo->findData(model);
    std::printf("[MASK] model entry %d of %d: %s\n", modelIndex, combo->count(), qPrintable(combo->itemText(std::max(0, modelIndex))));
    CHECK(modelIndex >= 0, "segmentation model discovered");
    if (modelIndex < 0) return;
    combo->setCurrentIndex(modelIndex);
    CHECK(h.waitUntil([&] { return combo->currentText().contains("loaded"); }, 90000), "segmentation model loaded");
    std::printf("[MASK] model: %s\n", qPrintable(combo->currentText()));

    const double sourceStart = qEnvironmentVariable("Z_MASK_START", "337").toDouble();
    const double length = qEnvironmentVariable("Z_MASK_SECONDS", "5").toDouble();
    constexpr double fps = 30.0;
    auto layer = track(1);
    layer.clips.push_back(clip(footage, "footage", sourceStart, length, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/maskmodes.json", {layer})), "open footage project");
    const auto footageClip = []() -> ProjectClip& { return Project::instance().getTracks().front().clips.front(); };
    h.selectClip(0, 0);
    h.applyEffect("thermal_vision");
    CHECK(!footageClip().effects.empty() && footageClip().effects.front().pluginId == "thermal_vision",
        "Thermal Vision applied to the clip");

    // Every source frame, so the mask is frame-accurate.
    auto* everyFrame = h.window().findChild<QCheckBox*>("scanEveryFrame");
    auto* scanButton = h.window().findChild<QPushButton*>("scanEntireClip");
    auto* objects = h.window().findChild<QListWidget*>("scanObjects");
    CHECK(everyFrame && scanButton && objects, "scan controls exist");
    if (!everyFrame || !scanButton || !objects) return;
    everyFrame->setChecked(true);
    h.scrub(0.5);
    h.pump(300);
    QElapsedTimer scanClock;
    scanClock.start();
    scanButton->click();
    std::printf("[MASK] scan started: %s\n", scanButton->isEnabled() ? "button still enabled" : "running");
    auto* scanStatus = h.window().findChild<QLabel*>("scanStatus");
    CHECK(h.waitUntil([&] { return scanButton->isEnabled(); }, 900000), "footage scan finished");
    if (scanStatus) std::printf("[MASK] scan status: %s\n", qPrintable(scanStatus->text()));
    everyFrame->setChecked(false);
    const ScanPages::View scan(footageClip().detectionScan);
    std::printf("[MASK] scanned %d frames in %.1f s\n", int(scan.size()), scanClock.elapsed() / 1000.0);
    CHECK(scan.size() >= qsizetype(length * fps) - 1, "every source frame scanned");
    if (scan.isEmpty()) return;

    // The person present in most frames is the subject.
    std::map<int, int> personFrames;
    for (qsizetype i = 0; i < scan.size(); ++i) {
        for (const auto& value : ScanPages::boxes(scan.at(i))) {
            const auto fields = value.toArray();
            if (fields.at(1).toString() == "person") ++personFrames[fields.at(0).toInt()];
        }
    }
    int subject = -1;
    for (const auto& [id, frames] : personFrames) {
        if (subject < 0 || frames > personFrames[subject]) subject = id;
    }
    CHECK(subject > 0, "a tracked person in the footage");
    if (subject <= 0) return;
    std::printf("[MASK] subject #%d in %d of %d frames\n", subject, personFrames[subject], int(scan.size()));

    // Test frames: the largest fully visible subject box, a frame without the
    // subject, and a frame where its box meets the frame edge.
    double mainTime = -1.0;
    double absentTime = -1.0;
    double edgeTime = -1.0;
    double bestArea = 0.0;
    for (qsizetype i = 0; i < scan.size(); ++i) {
        const double timelineTime = ScanPages::timeOf(scan.at(i)) - sourceStart + 0.25 / fps;
        if (timelineTime <= 0.0 || timelineTime >= length) continue;
        bool present = false;
        for (const auto& value : ScanPages::boxes(scan.at(i))) {
            const auto fields = value.toArray();
            if (fields.at(0).toInt() != subject) continue;
            present = true;
            const double x = fields.at(3).toDouble();
            const double y = fields.at(4).toDouble();
            const double w = fields.at(5).toDouble();
            const double hgt = fields.at(6).toDouble();
            const bool inside = x > 0.02 && y > 0.02 && x + w < 0.98 && y + hgt < 0.98;
            if (inside && w * hgt > bestArea) {
                bestArea = w * hgt;
                mainTime = timelineTime;
            }
            const bool touches = x <= 0.002 || y <= 0.002 || x + w >= 0.998 || y + hgt >= 0.998;
            if (touches && edgeTime < 0.0) edgeTime = timelineTime;
        }
        if (!present && absentTime < 0.0) absentTime = timelineTime;
    }
    std::printf("[MASK] frames: main %.3f, absent %.3f, edge %.3f (timeline s)\n", mainTime, absentTime, edgeTime);
    CHECK(mainTime >= 0.0, "a frame with the whole subject in view");
    if (mainTime < 0.0) return;

    auto* maskOn = h.window().findChild<QCheckBox*>("maskTrackedSubjects");
    auto* shape = h.window().findChild<QComboBox*>("effectMaskShape");
    auto* invert = h.window().findChild<QCheckBox*>("invertTrackedMask");
    auto* feather = h.window().findChild<QSlider*>("trackedMaskFeather");
    auto* padding = h.window().findChild<QSlider*>("trackedMaskPadding");
    auto* border = h.window().findChild<QSlider*>("trackedMaskBorderWidth");
    auto* guides = h.window().findChild<QCheckBox*>("showDetectionGuides");
    CHECK(maskOn && shape && invert && feather && padding && border && guides, "mask controls exist");
    if (!maskOn || !shape || !invert || !feather || !padding || !border || !guides) return;
    CHECK(maskOn->isChecked(), "the scan enabled the tracked effect mask");
    guides->setChecked(false); // guides are drawn lines, not the mask under test

    const auto maskCurrent = [&] { return h.waitUntil([&] { return h.trackedMaskCurrent(); }, 30000); };
    // Hide every other subject visible at the playhead, as in Subjects.
    const auto solo = [&] {
        for (int guard = 0; guard < 64; ++guard) {
            QListWidgetItem* other = nullptr;
            for (int i = 0; i < objects->count() && !other; ++i) {
                bool ok = false;
                const int id = objects->item(i)->data(Qt::UserRole).toInt(&ok);
                if (ok && id > 0 && id != subject && objects->item(i)->checkState() == Qt::Checked) other = objects->item(i);
            }
            if (!other) return;
            other->setCheckState(Qt::Unchecked);
        }
    };
    const auto settle = [&](double time) {
        const qint64 since = h.nowNs();
        h.scrub(time);
        const qint64 painted = h.waitForPaint(since, [&](const EditorHarness::Paint& paint) {
            return EditorHarness::covers(paint.pts, sourceStart + time, fps);
        }, 30000);
        // The frame on screen can predate a reopen (same timestamp), so also
        // wait for the scan sample of exactly this source time.
        const bool applied = h.waitUntil([&] {
            return h.showingScan() && std::abs(h.detectionSourceTime() - (sourceStart + time)) < 1e-6;
        }, 30000);
        solo();
        const bool masked = maskCurrent();
        h.pump(100);
        return painted >= 0 && applied && masked;
    };
    const auto apply = [&](const Mode& mode) {
        shape->setCurrentIndex(shape->findData(int(mode.shape)));
        invert->setChecked(mode.inverted);
        border->setValue(mode.width);
        feather->setValue(mode.feather);
        padding->setValue(mode.padding);
        maskOn->setChecked(true);
        return maskCurrent();
    };
    const auto subjectBox = [&](DetectionBox& out) {
        for (const auto& box : h.trackedSubjects()) {
            if (box.trackId == subject) {
                out = box;
                return true;
            }
        }
        return false;
    };

    struct Shot {
        double time = 0.0;
        QSize size;
        Frame source;
        Frame effect;
        DetectionBox box;
        bool present = false;
    };
    // Untouched source and full-frame effect for the frame at `time`.
    const auto capture = [&](double time, Shot& shot) {
        shot.time = time;
        if (!settle(time)) return false;
        shot.size = h.detectionFrameSize();
        shot.present = subjectBox(shot.box);
        h.parameterChanged("thermal_vision", "active", 0.0);
        maskCurrent();
        shot.source = render(h, shot.size);
        h.parameterChanged("thermal_vision", "active", 1.0);
        maskOn->setChecked(false);
        maskCurrent();
        shot.effect = render(h, shot.size);
        maskOn->setChecked(true);
        maskCurrent();
        return shot.source.valid() && shot.effect.valid();
    };
    const auto measure = [&](const Shot& shot, const Mode& mode, const QString& name) {
        CHECK(apply(mode), "mask settings reached the renderer");
        const Frame out = render(h, shot.size);
        keep(name, out.image());
        return effectShare(shot.source, shot.effect, out);
    };

    Shot main;
    CHECK(capture(mainTime, main), "rendered source and full effect for the main frame");
    CHECK(main.present, "subject in the mask input on the main frame");
    if (!main.present || !main.source.valid()) return;
    CHECK(main.size == QSize(1280, 720), "mask built at the source resolution");
    const int W = main.size.width();
    const int H = main.size.height();
    keep("main_source", main.source.image());
    keep("main_full_effect", main.effect.image());
    const PixelBox box = pixelBox(main.box, W, H, 0.0);
    metrics["main"] = QJsonObject{{"time", mainTime}, {"sourceTime", sourceStart + mainTime}, {"box", boxJson(box)},
        {"subject", subject}};
    std::printf("[MASK] main box %.1f,%.1f - %.1f,%.1f px\n", box.left, box.top, box.right, box.bottom);

    // 1. Box border, 6 px: only the rectangular perimeter is affected.
    {
        const auto share = measure(main, {DetectionShape::Outline, false, 6, 0, 0}, "border_w6");
        const Region core = band(share, W, H, box, 1.0, 5.0);
        const Region interior = band(share, W, H, box, 7.0, 1e9);
        const Region exterior = band(share, W, H, box, -1e9, -1.0);
        const double thickness = borderThickness(share, W, H, box);
        std::printf("[MASK] border 6px: core %.4f effected, interior %.4f untouched, exterior %.5f untouched, thickness %.1f px\n",
            core.effectedFraction(), interior.untouchedFraction(), exterior.untouchedFraction(), thickness);
        CHECK(core.measured > 50 && core.effectedFraction() >= 0.97, "Box border: the perimeter band receives the effect");
        CHECK(interior.untouchedFraction() >= 0.99, "Box border: the box interior is untouched");
        CHECK(exterior.untouchedFraction() >= 0.999, "Box border: nothing outside the box is affected");
        CHECK(std::abs(thickness - 6.0) <= 0.5, "Box border: the border is the chosen width");
        metrics["border_w6"] = QJsonObject{{"core", regionJson(core)}, {"interior", regionJson(interior)},
            {"exterior", regionJson(exterior)}, {"thickness", thickness}};
    }
    // 2. Wider border pushed outwards by padding.
    {
        const auto share = measure(main, {DetectionShape::Outline, false, 8, 0, 10}, "border_w8_pad10");
        const PixelBox padded = pixelBox(main.box, W, H, 10.0);
        const Region core = band(share, W, H, padded, 1.0, 7.0);
        const Region interior = band(share, W, H, padded, 9.0, 1e9);
        const Region exterior = band(share, W, H, padded, -1e9, -1.0);
        const double thickness = borderThickness(share, W, H, padded);
        std::printf("[MASK] border 8px pad 10: core %.4f, interior %.4f untouched, exterior %.5f untouched, thickness %.1f px\n",
            core.effectedFraction(), interior.untouchedFraction(), exterior.untouchedFraction(), thickness);
        CHECK(core.effectedFraction() >= 0.97, "padded border band receives the effect");
        CHECK(interior.untouchedFraction() >= 0.99, "padded border keeps the subject untouched");
        CHECK(exterior.untouchedFraction() >= 0.999, "padded border stays inside the padded box");
        CHECK(std::abs(thickness - 8.0) <= 0.5, "padded border is the chosen width");
        metrics["border_w8_pad10"] = QJsonObject{{"core", regionJson(core)}, {"interior", regionJson(interior)},
            {"exterior", regionJson(exterior)}, {"thickness", thickness}};
    }
    // 3. Feathered border: the band stays at full strength and softens on both
    // sides instead of fading away when the feather exceeds the width.
    {
        const auto share = measure(main, {DetectionShape::Outline, false, 4, 16, 0}, "border_w4_feather16");
        const Region core = band(share, W, H, box, 1.0, 3.0);
        const Region innerHalf = band(share, W, H, box, 4.0 + 8.0 - 1.0, 4.0 + 8.0 + 1.0);
        const Region outerHalf = band(share, W, H, box, -8.0 - 1.0, -8.0 + 1.0);
        const Region interior = band(share, W, H, box, 4.0 + 16.0 + 2.0, 1e9);
        const Region exterior = band(share, W, H, box, -1e9, -16.0 - 2.0);
        std::printf("[MASK] border 4px feather 16: core mean %.3f, inner half %.3f, outer half %.3f, interior %.4f untouched, exterior %.5f untouched\n",
            core.mean(), innerHalf.mean(), outerHalf.mean(), interior.untouchedFraction(), exterior.untouchedFraction());
        CHECK(core.mean() >= 0.93, "feathered border keeps full strength on the band");
        CHECK(innerHalf.mean() > 0.3 && innerHalf.mean() < 0.7, "feather ramps down inside the band");
        CHECK(outerHalf.mean() > 0.3 && outerHalf.mean() < 0.7, "feather ramps down outside the band");
        CHECK(interior.untouchedFraction() >= 0.99 && exterior.untouchedFraction() >= 0.999, "feather ends after its width");
        metrics["border_w4_feather16"] = QJsonObject{{"core", regionJson(core)}, {"innerHalf", regionJson(innerHalf)},
            {"outerHalf", regionJson(outerHalf)}, {"interior", regionJson(interior)}, {"exterior", regionJson(exterior)}};
    }
    // 4. Invert complements each mode exactly.
    {
        QJsonObject inverted;
        struct Case { const char* name; Mode mode; };
        for (const Case& c : {Case{"box", {DetectionShape::Rectangle, false, 6, 0, 0}},
                              Case{"auto", {DetectionShape::Segmentation, false, 6, 0, 0}},
                              Case{"border", {DetectionShape::Outline, false, 6, 0, 0}},
                              Case{"border_feather", {DetectionShape::Outline, false, 6, 12, 0}}}) {
            Mode flipped = c.mode;
            flipped.inverted = true;
            const auto normal = measure(main, c.mode, QString("normal_%1").arg(c.name));
            const auto inv = measure(main, flipped, QString("invert_%1").arg(c.name));
            const auto [meanError, within] = complementError(inv, normal);
            const Region affected = whole(normal);
            const Region affectedInverted = whole(inv);
            std::printf("[MASK] invert %s: normal %.4f of frame, inverted %.4f, complement error %.4f, %.4f within 0.1\n",
                c.name, affected.effectedFraction(), affectedInverted.effectedFraction(), meanError, within);
            CHECK(affected.effected > 0, "the normal mask affects the subject");
            CHECK(meanError <= 0.02 && within >= 0.995, "Invert is the exact complement of the mask");
            inverted[c.name] = QJsonObject{{"normal", regionJson(affected)}, {"inverted", regionJson(affectedInverted)},
                {"complementError", meanError}, {"within", within}};
            if (c.mode.shape == DetectionShape::Rectangle) {
                const Region inside = band(inv, W, H, box, 1.0, 1e9);
                const Region outside = band(inv, W, H, box, -1e9, -1.0);
                CHECK(inside.untouchedFraction() >= 0.99, "inverted box leaves the subject untouched");
                CHECK(outside.effectedFraction() >= 0.999, "inverted box affects the whole background");
            }
            if (c.mode.shape == DetectionShape::Segmentation) {
                const Region outsideBox = band(normal, W, H, box, -1e9, -1.0);
                CHECK(outsideBox.untouchedFraction() >= 0.999, "silhouette stays inside the subject box");
            }
        }
        metrics["invert"] = inverted;
    }
    // 5. Tracer: frame bottom-centre to the bottom of the (padded) box.
    {
        // Mask build cost for this subject (the worker builds one per frame;
        // export builds it synchronously).
        std::vector<DetectionBox> subjects;
        DetectionBox one;
        if (subjectBox(one)) subjects.push_back(one);
        struct Cost { const char* name; DetectionShape shape; float feather; float padding; };
        QJsonObject costs;
        for (const Cost& c : {Cost{"box", DetectionShape::Rectangle, 6, 0}, Cost{"border_feather16", DetectionShape::Outline, 16, 10},
                              Cost{"auto", DetectionShape::Segmentation, 0, 0}, Cost{"auto_feather12", DetectionShape::Segmentation, 12, 0},
                              Cost{"auto_pad20", DetectionShape::Segmentation, 0, 20}, Cost{"auto_feather12_pad40", DetectionShape::Segmentation, 12, 40}}) {
            QElapsedTimer timer;
            timer.start();
            for (int i = 0; i < 5; ++i) Detector::buildMaskFromBoxes(W, H, subjects, c.feather, c.shape, 6.0f, c.padding);
            const double ms = timer.nsecsElapsed() / 5.0e6;
            std::printf("[MASK] mask build %s: %.2f ms (%d outline points)\n", c.name, ms,
                subjects.empty() ? 0 : int(subjects.front().outline.size()));
            costs[c.name] = ms;
        }
        metrics["maskBuildMs"] = costs;
    }
    {
        const auto share = measure(main, {DetectionShape::EspLine, false, 6, 0, 0}, "border_tracer");
        const QPointF from(W * 0.5, H);
        const QPointF to((box.left + box.right) * 0.5, box.bottom);
        const QPointF mid = (from + to) * 0.5;
        Region line;
        for (int y = int(mid.y()) - 1; y <= int(mid.y()) + 1; ++y) {
            for (int x = int(mid.x()) - 1; x <= int(mid.x()) + 1; ++x) line.add(share[size_t(y) * W + x]);
        }
        std::printf("[MASK] tracer midpoint mean %.3f (%ld px)\n", line.mean(), line.measured);
        CHECK(line.measured == 0 || line.mean() > 0.5, "tracer reaches from the frame to the subject");
    }
    // 6. Preview widget shows the same mask as the full-size render.
    {
        const Mode mode{DetectionShape::Outline, true, 8, 0, 10};
        const auto full = measure(main, mode, "preview_reference");
        const auto grab = [&](const std::function<void()>& change) {
            const qint64 since = h.nowNs();
            change();
            maskCurrent();
            h.gl()->update();
            h.waitForPaint(since, [](const EditorHarness::Paint&) { return true; }, 10000);
            h.pump(60);
            return fromImage(h.gl()->grabRenderedFrame());
        };
        const Frame previewOut = grab([] {});
        const Frame previewSource = grab([&] { h.parameterChanged("thermal_vision", "active", 0.0); });
        const Frame previewEffect = grab([&] {
            h.parameterChanged("thermal_vision", "active", 1.0);
            maskOn->setChecked(false);
        });
        maskOn->setChecked(true);
        maskCurrent();
        keep("preview_widget_border_invert", previewOut.image());
        const QSize previewSize(previewOut.width, previewOut.height);
        const auto preview = effectShare(previewSource, previewEffect, previewOut);
        const auto expected = resample(full, main.size, previewSize);
        double sum = 0.0;
        long count = 0;
        long agree = 0;
        for (size_t i = 0; i < preview.size() && i < expected.size(); ++i) {
            if (std::isnan(preview[i]) || std::isnan(expected[i])) continue;
            sum += std::abs(preview[i] - expected[i]);
            ++count;
            if ((preview[i] > 0.5f) == (expected[i] > 0.5f)) ++agree;
        }
        const double meanError = count ? sum / count : 1.0;
        const double agreement = count ? double(agree) / count : 0.0;
        std::printf("[MASK] preview %dx%d vs full render: mean share error %.4f, agreement %.4f\n",
            previewSize.width(), previewSize.height(), meanError, agreement);
        CHECK(count > 1000 && meanError <= 0.06 && agreement >= 0.97, "preview shows the same inverted border");
        metrics["preview"] = QJsonObject{{"width", previewSize.width()}, {"height", previewSize.height()},
            {"meanError", meanError}, {"agreement", agreement}};
    }
    // 6b. "Match mask" guides are drawn on the padded mask, not the raw box.
    {
        CHECK(apply({DetectionShape::Outline, false, 8, 0, 10}), "padded border for the guide check");
        const Frame clean = render(h, main.size);
        guides->setChecked(true);
        maskCurrent();
        const Frame guided = render(h, main.size);
        guides->setChecked(false);
        maskCurrent();
        keep("guide_match_mask_pad10", guided.image());
        const PixelBox padded = pixelBox(main.box, W, H, 10.0);
        std::vector<int> leftmost;
        const int top = int(box.top + (box.bottom - box.top) * 0.4);
        const int bottom = int(box.top + (box.bottom - box.top) * 0.6);
        for (int y = top; y < bottom; ++y) {
            for (int x = 0; x < int((box.left + box.right) * 0.5); ++x) {
                const uint8_t* a = clean.at(x, y);
                const uint8_t* b = guided.at(x, y);
                if (std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]) > 60) {
                    leftmost.push_back(x);
                    break;
                }
            }
        }
        std::sort(leftmost.begin(), leftmost.end());
        const int guideLeft = leftmost.empty() ? -1 : leftmost[leftmost.size() / 2];
        std::printf("[MASK] Match-mask guide: left edge drawn at x=%d, padded box left %.1f, raw box left %.1f\n",
            guideLeft, padded.left, box.left);
        CHECK(guideLeft >= 0 && std::abs(guideLeft - padded.left) <= 3.0, "Match mask guide follows the mask padding");
        metrics["guide"] = QJsonObject{{"left", guideLeft}, {"paddedLeft", padded.left}, {"boxLeft", box.left}};
    }
    // 7. Subject absent: no effect normally; inverted, the whole frame is background.
    if (absentTime >= 0.0) {
        Shot absent;
        CHECK(capture(absentTime, absent), "rendered the frame without the subject");
        CHECK(!absent.present, "the subject is absent from the mask input");
        keep("absent_source", absent.source.image());
        const auto normal = measure(absent, {DetectionShape::Outline, false, 6, 0, 0}, "absent_border");
        const auto inv = measure(absent, {DetectionShape::Outline, true, 6, 0, 0}, "absent_border_invert");
        const Region normalRegion = whole(normal);
        const Region invertedRegion = whole(inv);
        std::printf("[MASK] subject absent: normal %.5f effected, inverted %.5f effected\n",
            normalRegion.effectedFraction(), invertedRegion.effectedFraction());
        CHECK(normalRegion.effectedFraction() <= 0.001, "no subject: the effect is withheld");
        CHECK(invertedRegion.effectedFraction() >= 0.999, "no subject: inverted affects the whole frame");
        metrics["absent"] = QJsonObject{{"time", absentTime}, {"normal", regionJson(normalRegion)},
            {"inverted", regionJson(invertedRegion)}};
    } else {
        std::printf("[MASK] subject never leaves this clip; absent-frame case not measured\n");
    }
    // 8. Box meeting the frame edge: the border is cut by the frame, never
    // redrawn along it.
    if (edgeTime >= 0.0) {
        Shot edge;
        CHECK(capture(edgeTime, edge), "rendered the frame-edge subject");
        if (edge.present) {
            keep("edge_source", edge.source.image());
            const PixelBox edgeBox = pixelBox(edge.box, W, H, 0.0);
            const auto share = measure(edge, {DetectionShape::Outline, false, 6, 0, 0}, "edge_border");
            const Region interior = band(share, W, H, edgeBox, 7.0, 1e9);
            const Region exterior = band(share, W, H, edgeBox, -1e9, -1.0);
            std::printf("[MASK] frame-edge box %.1f,%.1f - %.1f,%.1f: interior %.4f untouched (%ld px), exterior %.5f untouched\n",
                edgeBox.left, edgeBox.top, edgeBox.right, edgeBox.bottom, interior.untouchedFraction(), interior.measured,
                exterior.untouchedFraction());
            CHECK(interior.untouchedFraction() >= 0.99, "frame edge: no border drawn along the frame");
            CHECK(exterior.untouchedFraction() >= 0.999, "frame edge: nothing outside the box");
            // Padding pushes the box past the frame: the off-frame part of the
            // border is simply not visible, and a box keeps full strength there.
            const PixelBox paddedEdge = pixelBox(edge.box, W, H, 10.0);
            const auto paddedShare = measure(edge, {DetectionShape::Outline, false, 6, 0, 10}, "edge_border_pad10");
            const Region paddedInterior = band(paddedShare, W, H, paddedEdge, 7.0, 1e9);
            const auto boxShare = measure(edge, {DetectionShape::Rectangle, false, 6, 6, 10}, "edge_box_feather6_pad10");
            const Region boxCore = band(boxShare, W, H, paddedEdge, 7.0, 1e9);
            // The strip along the frame edge is 8+ px inside the padded box,
            // deeper than the 6 px feather: it must not fade at the frame.
            Region frameStrip;
            const bool leftEdge = paddedEdge.left < 0.0;
            const int stripTop = std::max(0, int(paddedEdge.top + (paddedEdge.bottom - paddedEdge.top) * 0.25));
            const int stripBottom = std::min(H, int(paddedEdge.bottom - (paddedEdge.bottom - paddedEdge.top) * 0.25));
            for (int y = stripTop; y < stripBottom; ++y) {
                for (int i = 0; i < 4; ++i) {
                    const int x = leftEdge ? i : W - 1 - i;
                    if (depth(paddedEdge, x, y) >= 7.0) frameStrip.add(boxShare[size_t(y) * W + x]);
                }
            }
            const auto ellipseShare = measure(edge, {DetectionShape::Ellipse, false, 6, 0, 10}, "edge_ellipse_pad10");
            // Ellipse inscribed in the padded box: its centre and its full
            // height at the centre column must be covered.
            Region ellipseCentre;
            const int centreX = std::clamp(int((paddedEdge.left + paddedEdge.right) * 0.5), 0, W - 1);
            const int centreY = std::clamp(int((paddedEdge.top + paddedEdge.bottom) * 0.5), 0, H - 1);
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    const int x = std::clamp(centreX + dx, 0, W - 1);
                    const int y = std::clamp(centreY + dy, 0, H - 1);
                    ellipseCentre.add(ellipseShare[size_t(y) * W + x]);
                }
            }
            std::printf("[MASK] frame edge + padding 10: padded box %.1f..%.1f, border interior %.4f untouched, "
                        "feathered box core %.3f mean, frame strip %.3f mean (%ld px), ellipse centre (%d,%d) %.3f\n",
                paddedEdge.left, paddedEdge.right, paddedInterior.untouchedFraction(), boxCore.mean(),
                frameStrip.mean(), frameStrip.measured, centreX, centreY, ellipseCentre.mean());
            CHECK(paddedInterior.untouchedFraction() >= 0.99, "padded border is cut by the frame, not redrawn along it");
            CHECK(boxCore.mean() >= 0.95, "padded box keeps full strength where it leaves the frame");
            CHECK(frameStrip.measured == 0 || frameStrip.mean() >= 0.95, "padded box does not fade along the frame edge");
            CHECK(ellipseCentre.mean() >= 0.95, "padded ellipse stays centred on the subject at the frame edge");
            metrics["edge"] = QJsonObject{{"time", edgeTime}, {"box", boxJson(edgeBox)},
                {"interior", regionJson(interior)}, {"exterior", regionJson(exterior)},
                {"paddedBox", boxJson(paddedEdge)}, {"paddedBorderInterior", regionJson(paddedInterior)},
                {"paddedBoxCore", regionJson(boxCore)}, {"ellipseCentre", regionJson(ellipseCentre)}};
        }
    }

    // 9. Real export through the dialog: inverted padded border.
    const Mode exportMode{DetectionShape::Outline, true, 8, 0, 10};
    {
        const int mainFrame = int(std::floor(mainTime * fps));
        const double markIn = (mainFrame - 2) / fps;
        CHECK(settle(mainTime), "main frame again");
        CHECK(apply(exportMode), "export mask settings applied");
        h.setMarks(markIn, markIn + 5.0 / fps);
        ExportRequest request;
        request.encoder = ExportEncoder::X264;
        request.audio = false;
        request.output = dir + "/maskmodes_export.mp4";
        const QStringList dialogs = runExport(h, request);
        h.setMarks(-1.0, -1.0);
        CHECK(QFileInfo::exists(request.output), "export written");
        const QString exported = dir + "/maskmodes_export_frame.png";
        CHECK(ffmpeg({"-i", request.output, "-vf", "select=eq(n\\,2)", "-frames:v", "1", exported}), "export frame decoded");
        const Frame exportFrame = fromImage(QImage(exported));
        keep("export_border_invert", exportFrame.image());
        std::printf("[MASK] export %dx%d, dialogs: %s\n", exportFrame.width, exportFrame.height,
            qPrintable(dialogs.join(" | ").left(160)));
        CHECK(exportFrame.valid(), "export frame readable");
        if (exportFrame.valid()) {
            // Reference renders at the export size, for the same frame.
            const QSize exportSize(exportFrame.width, exportFrame.height);
            CHECK(settle(mainTime), "main frame after export");
            h.parameterChanged("thermal_vision", "active", 0.0);
            maskCurrent();
            const Frame source = render(h, exportSize);
            h.parameterChanged("thermal_vision", "active", 1.0);
            maskOn->setChecked(false);
            maskCurrent();
            const Frame effect = render(h, exportSize);
            maskOn->setChecked(true);
            maskCurrent();
            const Frame preview = render(h, exportSize);
            const auto expected = effectShare(source, effect, preview);
            const auto actual = effectShare(source, effect, exportFrame);
            long count = 0;
            long agree = 0;
            for (size_t i = 0; i < expected.size(); ++i) {
                if (std::isnan(expected[i]) || std::isnan(actual[i])) continue;
                ++count;
                if ((expected[i] > 0.5f) == (actual[i] > 0.5f)) ++agree;
            }
            const double agreement = count ? double(agree) / count : 0.0;
            std::printf("[MASK] export vs preview render: %.4f of %ld measured pixels agree\n", agreement, count);
            CHECK(count > 10000 && agreement >= 0.98, "export applies the same inverted border as the preview");
            metrics["export"] = QJsonObject{{"agreement", agreement}, {"measured", qint64(count)},
                {"width", exportSize.width()}, {"height", exportSize.height()}};
        }
    }

    // 10. Save and reopen: the same mode and the same pixels.
    {
        CHECK(settle(mainTime), "main frame before saving");
        CHECK(apply(exportMode), "mode before saving");
        const Frame before = render(h, main.size);
        const QString saved = dir + "/maskmodes_saved.json";
        CHECK(Project::instance().save(saved.toStdString()), "project saved");
        CHECK(h.openProject(saved), "project reopened");
        CHECK(settle(mainTime), "main frame after reopening");
        {
            const auto& reopened = footageClip();
            const ScanPages::View reopenedScan(reopened.detectionScan);
            const qsizetype after = reopenedScan.lower(sourceStart + mainTime + 1e-8);
            const auto row = reopenedScan.at(std::max<qsizetype>(0, after - 1));
            std::printf("[MASK] reopened scan: %d samples, start %.3f end %.3f, sample %.4f has %d boxes, hidden %s, "
                        "showing scan %d, raw %d, playhead %.4f\n",
                int(reopenedScan.size()), reopened.detectionScan.value("start").toDouble(),
                reopened.detectionScan.value("end").toDouble(), ScanPages::timeOf(row), int(ScanPages::boxes(row).size()),
                QJsonDocument(reopened.detectionScan.value("hidden").toArray()).toJson(QJsonDocument::Compact).constData(),
                int(h.showingScan()), int(h.rawDetectionCount()), h.playhead());
            std::printf("[MASK] reopened: clip '%s', scan path '%s', subjects %d, shape %d, invert %d, width %d, "
                        "padding %d, feather %d, mask %d, saved %s\n",
                reopened.filePath.c_str(), qPrintable(reopened.detectionScan.value("path").toString()),
                int(h.trackedSubjects().size()), shape->currentData().toInt(), int(invert->isChecked()), border->value(),
                padding->value(), feather->value(), int(maskOn->isChecked()),
                QJsonDocument(reopened.detectionScan.value("effectMask").toObject()).toJson(QJsonDocument::Compact).constData());
        }
        CHECK(shape->currentData().toInt() == int(DetectionShape::Outline) && invert->isChecked() &&
            border->value() == 8 && padding->value() == 10 && feather->value() == 0 && maskOn->isChecked(),
            "Box border and Invert settings restored");
        guides->setChecked(false);
        maskCurrent();
        const Frame after = render(h, main.size);
        int maxDifference = 0;
        for (size_t i = 0; i < before.rgba.size() && i < after.rgba.size(); ++i) {
            maxDifference = std::max(maxDifference, std::abs(int(before.rgba[i]) - int(after.rgba[i])));
        }
        std::printf("[MASK] save/reopen max channel difference %d\n", maxDifference);
        CHECK(before.valid() && after.valid() && maxDifference <= 1, "reopened project renders the same masked frame");
        metrics["reopen"] = QJsonObject{{"maxDifference", maxDifference}};
    }

    // 11. Object Mask samples the tracked mask itself: it must isolate the
    // subject (not be masked a second time into a no-op) and follow Invert.
    {
        CHECK(settle(mainTime), "main frame for Object Mask");
        h.parameterChanged("thermal_vision", "active", 0.0);
        CHECK(apply({DetectionShape::Rectangle, false, 6, 0, 0}), "box mask for Object Mask");
        const Frame source = [&] {
            maskOn->setChecked(false);
            maskCurrent();
            Frame frame = render(h, main.size);
            maskOn->setChecked(true);
            maskCurrent();
            return frame;
        }();
        h.selectClip(0, 0);
        h.applyEffect("object_mask");
        const bool added = std::any_of(footageClip().effects.begin(), footageClip().effects.end(),
            [](const AppliedEffect& effect) { return effect.pluginId == "object_mask"; });
        CHECK(added, "Object Mask applied");
        const auto luminance = [](const uint8_t* p) { return 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2]; };
        // Mean output/source luminance inside the subject box and outside it.
        const auto keptRatio = [&](const Frame& out, bool insideBox) {
            double outSum = 0.0;
            double sourceSum = 0.0;
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    const double d = depth(box, x, y);
                    if (insideBox ? d < 2.0 : d > -2.0) continue;
                    const double s = luminance(source.at(x, y));
                    if (s < 20.0) continue;
                    outSum += luminance(out.at(x, y));
                    sourceSum += s;
                }
            }
            return sourceSum > 0.0 ? outSum / sourceSum : -1.0;
        };
        for (const bool inverted : {false, true}) {
            CHECK(apply({DetectionShape::Rectangle, inverted, 6, 0, 0}), "Object Mask settings applied");
            const Frame out = render(h, main.size);
            keep(inverted ? "object_mask_invert" : "object_mask", out.image());
            const double inside = keptRatio(out, true);
            const double outside = keptRatio(out, false);
            std::printf("[MASK] Object Mask%s: subject keeps %.3f of its brightness, background %.3f\n",
                inverted ? " inverted" : "", inside, outside);
            const double subjectExpected = inverted ? 0.15 : 1.0;
            const double backgroundExpected = inverted ? 1.0 : 0.15;
            CHECK(std::abs(inside - subjectExpected) <= 0.06, "Object Mask treats the subject per Invert");
            CHECK(std::abs(outside - backgroundExpected) <= 0.06, "Object Mask treats the background per Invert");
            metrics[inverted ? "objectMaskInverted" : "objectMask"] = QJsonObject{{"subject", inside}, {"background", outside}};
        }
    }

    if (!outDir.isEmpty()) {
        QFile file(outDir + "/maskmodes_metrics.json");
        if (file.open(QIODevice::WriteOnly)) file.write(QJsonDocument(metrics).toJson());
    }
    pass("testTrackedMaskModes");
}

// Optional integration test: pass named ONNX files via Z_TEST_YOLO_MODELS.
// ------------------------------------------------------------ effect regions
//
// Active Effects shows, per effect, where it applies (whole clip, inside or
// outside a mask, the tracked subjects, or the whole layer) and edits it with
// a dropdown. The rendered frame, the Masks panel, undo and save/reopen must
// all agree with it.
static void testActiveEffectRegions(EditorHarness& h, const QString& dir, const Media& media) {
    using namespace maskmodes;
    CHECK(h.openProject(standardProject(dir, media)), "open");
    h.selectClip(0, 0);
    const auto clipA = []() -> ProjectClip& { return Project::instance().getTracks()[0].clips[0]; };
    const auto effectRefs = [&](const std::string& pluginId) {
        for (const auto& effect : clipA().effects) {
            if (effect.pluginId == pluginId) return effect.maskRefs;
        }
        return std::vector<EffectMaskRef>{{"<missing effect>", false}};
    };
    const QSize size(320, 180);
    const auto frameAt = [&] {
        h.scrub(1.0);
        h.pump(250);
        return render(h, size);
    };

    h.applyEffect("thermal_vision");
    h.pump(200);
    CHECK(h.activeEffectsText().contains("Thermal Vision → Whole clip"),
        qPrintable("a new effect applies to the whole clip: " + h.activeEffectsText()));
    h.parameterChanged("thermal_vision", "active", 0.0);
    const Frame source = frameAt();
    h.parameterChanged("thermal_vision", "active", 1.0);
    const Frame full = frameAt();
    CHECK(source.valid() && full.valid(), "frames render");
    if (!source.valid() || !full.valid()) return;

    // Mean share of the effect in the left and right thirds of a frame.
    const auto sides = [&](const Frame& out) {
        const auto share = effectShare(source, full, out);
        double sums[2] = {0, 0};
        int counts[2] = {0, 0};
        for (int y = 0; y < size.height(); ++y) {
            for (int x = 0; x < size.width(); ++x) {
                const int side = x < size.width() / 3 ? 0 : (x >= size.width() * 2 / 3 ? 1 : -1);
                const float value = share[size_t(y) * size_t(size.width()) + size_t(x)];
                if (side < 0 || std::isnan(value)) continue;
                sums[side] += value;
                ++counts[side];
            }
        }
        return std::pair<double, double>{counts[0] ? sums[0] / counts[0] : -1.0, counts[1] ? sums[1] / counts[1] : -1.0};
    };
    const auto [fullLeft, fullRight] = sides(full);
    CHECK(fullLeft > 0.95 && fullRight > 0.95, "whole clip: the effect covers the frame");

    // A new mask on the left half limits the existing effect (as "All effects" did).
    h.addMask(MaskShapeType::Rectangle, 0.25, 0.5, 1.0, 2.0);
    h.pump(200);
    const std::string maskId = clipA().masks.empty() ? std::string() : clipA().masks.front().id;
    CHECK(!maskId.empty() && effectRefs("thermal_vision") == (std::vector<EffectMaskRef>{{maskId, false}}),
        "the new mask limits the effect");
    CHECK(h.activeEffectsText().contains("Inside “Rectangle 1”"), qPrintable("the row shows the mask: " + h.activeEffectsText()));
    const auto [insideLeft, insideRight] = sides(frameAt());
    std::printf("[REGION] inside mask: left %.3f right %.3f\n", insideLeft, insideRight);
    CHECK(insideLeft > 0.95 && insideRight < 0.05, "inside the mask: the effect is on the left only");

    // Outside the same mask, from the dropdown.
    CHECK(h.chooseEffectRegion(0, QString::fromStdString("out:" + maskId)), "choose outside the mask");
    CHECK(effectRefs("thermal_vision") == (std::vector<EffectMaskRef>{{maskId, true}}), "outside reference stored");
    const auto [outsideLeft, outsideRight] = sides(frameAt());
    std::printf("[REGION] outside mask: left %.3f right %.3f\n", outsideLeft, outsideRight);
    CHECK(outsideLeft < 0.05 && outsideRight > 0.95, "outside the mask: the effect is on the right only");
    CHECK(h.maskEffectActionCombo() && h.maskEffectActionCombo()->currentIndex() == 1, "Masks panel shows effects off inside");

    h.undoAction()->trigger();
    h.pump(150);
    CHECK(effectRefs("thermal_vision") == (std::vector<EffectMaskRef>{{maskId, false}}), "undo restores inside");
    h.redoAction()->trigger();
    h.pump(150);
    CHECK(effectRefs("thermal_vision") == (std::vector<EffectMaskRef>{{maskId, true}}), "redo restores outside");

    // A new effect starts with the masks every effect uses; then it is set
    // independently: one mask, two effects on opposite sides.
    h.applyEffect("solarize");
    h.pump(150);
    CHECK(effectRefs("solarize") == (std::vector<EffectMaskRef>{{maskId, true}}), "a new effect inherits the shared mask");
    CHECK(h.chooseEffectRegion(1, QString::fromStdString("in:" + maskId)), "choose inside for the second effect");
    CHECK(effectRefs("solarize") == (std::vector<EffectMaskRef>{{maskId, false}}) &&
          effectRefs("thermal_vision") == (std::vector<EffectMaskRef>{{maskId, true}}), "per-effect sides on one mask");
    h.selectClip(0, 0);
    h.pump(100);
    CHECK(h.maskEffectActionCombo() && h.maskEffectActionCombo()->currentIndex() == 2, "Masks panel shows mixed use");
    CHECK(h.maskList() && h.maskList()->count() == 1 && h.maskList()->item(0)->text().contains("fx in/out"),
        "mask list shows mixed use");

    // Opt-in screenshots (Z_EDITOR_SCREENSHOTS=<folder>): the rows, an open
    // dropdown and the Masks panel showing the same mask's use.
    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        if (auto* dock = h.window().findChild<QDockWidget*>("panelActiveEffects")) {
            dock->show();
            dock->raise();
            h.pump(200);
            dock->grab().save(shots + "/active_effects.png");
        }
        if (QComboBox* combo = h.effectRegionCombo(0)) {
            combo->showPopup();
            h.pump(250);
            if (combo->view()) combo->view()->window()->grab().save(shots + "/active_effects_dropdown.png");
            combo->hidePopup();
            h.pump(100);
        }
        if (auto* dock = h.window().findChild<QDockWidget*>("panelMasks")) {
            dock->show();
            dock->raise();
            h.pump(200);
            dock->grab().save(shots + "/masks_panel.png");
        }
        std::printf("screenshots saved to %s\n", qPrintable(shots));
    }

    // Everything on the layer, and back to the clip.
    CHECK(h.chooseEffectRegion(1, "layer"), "move the second effect to the layer");
    const auto& layerEffects = Project::instance().getTracks()[0].layerEffects;
    CHECK(layerEffects.size() == 1 && layerEffects[0].pluginId == "solarize" && layerEffects[0].maskRefs.empty(),
        "the effect now applies to the whole layer");
    CHECK(effectRefs("solarize").size() == 1 && effectRefs("solarize")[0].maskId == "<missing effect>",
        "and left the clip");
    CHECK(h.effectScopeCombo() && h.effectScopeCombo()->currentIndex() == 1 &&
          h.activeEffectsText().contains("Solarize → Whole layer"), "Active Effects switched to the layer");
    CHECK(h.chooseEffectRegion(0, "clip"), "move it back to the clip");
    CHECK(Project::instance().getTracks()[0].layerEffects.empty() && effectRefs("solarize").empty(),
        "back on the clip, whole clip");
    CHECK(h.effectScopeCombo() && h.effectScopeCombo()->currentIndex() == 0, "Active Effects back on the clip");

    // References survive save and reopen.
    const QString path = dir + "/regions.json";
    CHECK(Project::instance().save(path.toStdString()), "save");
    CHECK(h.openProject(path), "reopen");
    h.selectClip(0, 0);
    h.pump(200);
    CHECK(effectRefs("thermal_vision") == (std::vector<EffectMaskRef>{{maskId, true}}), "outside reference reopened");
    CHECK(h.activeEffectsText().contains("Thermal Vision → Outside “Rectangle 1”"),
        qPrintable("reopened row shows outside: " + h.activeEffectsText()));

    // Duplicating a mask duplicates its use; deleting removes it.
    if (h.maskList() && h.maskList()->count() > 0) h.maskList()->setCurrentRow(0);
    h.duplicateSelectedMask();
    h.pump(100);
    CHECK(clipA().masks.size() == 2 && effectRefs("thermal_vision").size() == 2, "duplicate mask is used the same way");
    h.removeSelectedMask();
    if (h.maskList() && h.maskList()->count() > 0) h.maskList()->setCurrentRow(0);
    h.removeSelectedMask();
    h.pump(100);
    CHECK(clipA().masks.empty() && effectRefs("thermal_vision").empty(), "deleting masks frees the effect");
    CHECK(h.activeEffectsText().contains("Thermal Vision → Whole clip"), "row back to whole clip");

    // The tracked-subject mask: turning it on limits the clip's effects;
    // each can be set inside/outside the subjects or freed.
    auto* subjects = h.window().findChild<QCheckBox*>("maskTrackedSubjects");
    CHECK(subjects != nullptr, "tracked-subject mask control exists");
    if (subjects) {
        subjects->setChecked(true);
        h.pump(200);
        CHECK(EffectMasks::findRef(clipA().effects.front(), EffectMasks::kTrackedSubjects) != nullptr,
            "turning the subject mask on limits the effects");
        CHECK(h.activeEffectsText().contains("Inside tracked subjects"), "row shows tracked subjects");
        CHECK(h.chooseEffectRegion(0, "tracked:out"), "choose outside the subjects");
        const EffectMaskRef* tracked = EffectMasks::findRef(clipA().effects.front(), EffectMasks::kTrackedSubjects);
        CHECK(tracked && tracked->outside, "outside the subjects stored");
        CHECK(h.chooseEffectRegion(0, "whole"), "free the effect");
        CHECK(clipA().effects.front().maskRefs.empty(), "whole clip again");
        subjects->setChecked(false);
        h.pump(100);
    }
    h.markSaved();
    pass("Active Effects shows and edits where each effect applies");
}

// ------------------------------------------------------------ names, colours, markers
//
// Adobe-style organisation: track names (inline rename in the header) and
// colours, Premiere clip labels and Select Label Group, After Effects mask
// colours, effect names and named, coloured sequence markers. All of it is
// undoable and saved with the project.
// Premiere's editing basics through the real window: Ripple Delete (and Sync
// Lock), gap ripple delete, Enable/Disable, Q/W, Lift/Extract, Add Edit to All
// Tracks, the Razor tool, Snap and Linked Selection, edit-point navigation,
// Mark Clip / Go to In/Out, Paste Attributes and Export Frame.
static void testPremiereEditing(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    TimelineTrack v2 = track(3);
    TimelineTrack a1 = track(2, TimelineTrackType::Audio);
    ProjectClip video = clip(media.tone, "v", 0.0, 3.0, 0.0);
    ProjectClip audio = clip(media.tone, "va", 0.0, 3.0, 0.0);
    video.linkId = audio.linkId = "L1";
    v1.clips.push_back(video);
    v1.clips.push_back(clip(media.flash, "w", 0.0, 2.0, 4.0));
    v2.clips.push_back(clip(media.flash, "top", 0.0, 1.5, 0.5));
    a1.clips.push_back(audio);
    CHECK(h.openProject(writeProjectFile(dir + "/premiere.json", {v1, v2, a1})), "open");
    Timeline* tl = h.timeline();
    h.pump(150);
    const auto find = [](const std::string& id) -> ProjectClip* {
        for (auto& t : Project::instance().getTracks()) {
            for (auto& c : t.clips) {
                if (c.id == id) return &c;
            }
        }
        return nullptr;
    };
    const auto approx = [](double a, double b) { return std::abs(a - b) < 1e-3; };
    const auto trigger = [&](const char* text) {
        QAction* action = h.action(text);
        CHECK(action != nullptr, text);
        if (action) action->trigger();
        h.pump(60);
    };
    const auto clipStartingAt = [](int trackIndex, double time, double tolerance = 1e-3) -> const ProjectClip* {
        for (const auto& c : Project::instance().getTracks()[static_cast<size_t>(trackIndex)].clips) {
            if (std::abs(c.timelineStart - time) < tolerance) return &c;
        }
        return nullptr;
    };

    // Ripple Delete: blocked while the sync-locked V2 has a clip in that time,
    // done once V2's Sync Lock is off (V2 then stays put).
    h.click(tl, h.clipPoint(0, 0));
    h.pump(50);
    CHECK(tl->selectedClips() == std::set<std::string>({"v", "va"}), "clicking a linked clip selects both");
    trigger("Ripple Delete");
    CHECK(find("v") && approx(find("w")->timelineStart, 4.0), "ripple delete refused while sync-locked V2 has a clip there");
    h.click(tl, h.headerButtonPoint(1, "sync"));
    h.pump(50);
    CHECK(!Project::instance().getTracks()[1].syncLocked, "the header's sync button turns Sync Lock off");
    h.click(tl, h.clipPoint(0, 0));
    trigger("Ripple Delete");
    CHECK(!find("v") && !find("va") && approx(find("w")->timelineStart, 1.0) && approx(find("top")->timelineStart, 0.5),
          "ripple delete closes the gap; V2 (Sync Lock off) stays");
    h.undo()->trigger();
    h.pump(50);
    CHECK(find("v") && find("va") && approx(find("w")->timelineStart, 4.0), "undo restores the clips and the gap");

    // Gap ripple delete.
    double g0 = 0.0;
    double g1 = 0.0;
    CHECK(TimelineEdit::gapAt(Project::instance().getTracks(), 0, 3.5, g0, g1) && approx(g0, 3.0) && approx(g1, 4.0), "gap found");
    h.rippleDeleteGap(0, g0, g1);
    h.pump(50);
    CHECK(approx(find("w")->timelineStart, 3.0), "Ripple Delete Gap closes it");
    h.undo()->trigger();
    h.pump(50);

    // Enable / Disable: a disabled clip is neither shown nor heard.
    h.scrub(1.0);
    h.pump(100);
    CHECK(h.activeClipId() == "top", "the front clip is shown");
    h.click(tl, h.clipPoint(1, 0));
    trigger("Enable / Disable Clip");
    h.scrub(1.0);
    h.pump(100);
    CHECK(!find("top")->enabled && h.activeClipId() == "v", "a disabled clip lets the track below show through");
    trigger("Enable / Disable Clip");
    CHECK(find("top")->enabled, "enable again");
    h.click(tl, h.clipPoint(0, 0));
    trigger("Enable / Disable Clip");
    h.scrub(1.0);
    h.pump(50);
    const auto audible = h.audibleClipIds();
    CHECK(!find("va")->enabled && std::find(audible.begin(), audible.end(), "va") == audible.end(),
          "a disabled audio clip is not heard (linked pair disabled together)");
    h.undo()->trigger();
    h.pump(50);
    CHECK(find("va")->enabled && find("v")->enabled, "undo re-enables");

    // Q / W at the playhead (selected v + va).
    h.scrub(1.0);
    h.click(tl, h.clipPoint(0, 0));
    trigger("Ripple Trim Next Edit to Playhead");
    CHECK(approx(find("v")->sourceDuration, 1.0) && approx(find("va")->sourceDuration, 1.0) && approx(find("w")->timelineStart, 2.0) &&
          approx(find("top")->timelineStart, 0.5), "W trims from the playhead to the clip end and closes the gap");
    h.undo()->trigger();
    h.pump(50);
    h.scrub(1.0);
    h.click(tl, h.clipPoint(0, 0));
    trigger("Ripple Trim Previous Edit to Playhead");
    const ProjectClip* qClip = clipStartingAt(0, 0.0);
    CHECK(qClip && approx(qClip->sourceStart, 1.0) && approx(qClip->sourceDuration, 2.0) && approx(find("w")->timelineStart, 3.0) &&
          approx(h.playhead(), 0.0), "Q trims from the clip start to the playhead; the playhead goes to the edit");
    h.undo()->trigger();
    h.pump(50);

    // Lift / Extract with In and Out.
    h.setMarks(1.0, 2.0);
    trigger("Extract");
    const ProjectClip* extracted = clipStartingAt(0, 1.0);
    CHECK(extracted && approx(extracted->sourceStart, 2.0) && approx(find("w")->timelineStart, 3.0) && h.markInPoint() < 0.0,
          "Extract removes In to Out and closes the gap (marks cleared)");
    h.undo()->trigger();
    h.pump(50);
    h.setMarks(1.0, 2.0);
    trigger("Lift");
    CHECK(approx(find("v")->sourceDuration, 1.0) && clipStartingAt(0, 2.0) && approx(find("w")->timelineStart, 4.0),
          "Lift removes In to Out and leaves the gap");
    h.undo()->trigger();
    h.pump(50);

    // Add Edit to All Tracks.
    h.scrub(1.0);
    trigger("Add Edit to All Tracks");
    const auto& cutTracks = Project::instance().getTracks();
    CHECK(cutTracks[0].clips.size() == 3 && cutTracks[1].clips.size() == 2 && cutTracks[2].clips.size() == 2,
          "Add Edit cuts every clip under the playhead");
    h.undo()->trigger();
    h.pump(50);

    // Razor tool: click cuts the clip there; Shift-click cuts every track.
    trigger("Razor Tool");
    CHECK(tl->tool() == Timeline::Tool::Razor, "C / Tools > Razor Tool selects the razor");
    h.click(tl, h.clipPoint(0, 1, 1.0));
    h.pump(50);
    // The click lands within a pixel of 5.0 s; the cut is on a frame boundary.
    const ProjectClip* razored = clipStartingAt(0, 5.0, 0.06);
    CHECK(Project::instance().getTracks()[0].clips.size() == 3 && razored &&
          std::abs(razored->timelineStart * 30.0 - std::round(razored->timelineStart * 30.0)) < 1e-6,
          "a razor click cuts the clip there, on a frame boundary");
    h.undo()->trigger();
    h.pump(50);
    // Shift: every track. Near the playhead the razor snaps to it.
    h.scrub(1.4);
    h.clickWith(tl, h.clipPoint(0, 0, 1.5), Qt::ShiftModifier);
    h.pump(50);
    CHECK(clipStartingAt(0, 1.4) && clipStartingAt(1, 1.4) && clipStartingAt(2, 1.4),
          "Shift-razor cuts every track (snapped to the playhead)");
    h.undo()->trigger();
    h.pump(50);
    trigger("Selection Tool");
    CHECK(tl->tool() == Timeline::Tool::Selection, "V returns to the Selection tool");

    // Snap and Linked Selection toggles.
    trigger("Snap in Timeline");
    CHECK(!tl->snappingEnabled(), "S turns snapping off");
    trigger("Snap in Timeline");
    CHECK(tl->snappingEnabled(), "S turns snapping on");
    trigger("Linked Selection");
    h.click(tl, h.clipPoint(0, 0));
    h.pump(50);
    CHECK(tl->selectedClips() == std::set<std::string>({"v"}), "with Linked Selection off a click selects one clip");
    trigger("Linked Selection");
    h.click(tl, h.clipPoint(0, 0));
    h.pump(50);
    CHECK(tl->selectedClips() == std::set<std::string>({"v", "va"}), "Linked Selection on again");

    // Edit points, Mark Clip, Go to In / Out.
    h.scrub(0.2);
    trigger("Go to Next Edit Point");
    CHECK(approx(h.playhead(), 0.5), "next edit point");
    trigger("Go to Next Edit Point");
    trigger("Go to Next Edit Point");
    CHECK(approx(h.playhead(), 3.0), "next edit points in order");
    trigger("Go to Previous Edit Point");
    CHECK(approx(h.playhead(), 2.0), "previous edit point");
    h.scrub(4.5);
    h.click(tl, h.clipPoint(0, 1));
    trigger("Mark Clip");
    CHECK(approx(h.markInPoint(), 4.0) && approx(h.markOutPoint(), 6.0), "Mark Clip sets In/Out around the clip");
    trigger("Go to In");
    CHECK(approx(h.playhead(), 4.0), "Go to In");
    trigger("Go to Out");
    CHECK(approx(h.playhead(), 6.0), "Go to Out");
    h.setMarks(-1.0, -1.0);

    // Paste Attributes: copy v's effect to w.
    h.selectClip(0, 0);
    h.scrub(2.5); // only v is under the playhead there
    h.applyEffect("thermal_vision");
    h.pump(50);
    CHECK(!find("v")->effects.empty(), "effect added to the source clip");
    h.click(tl, h.clipPoint(0, 0));
    h.editCommand("copy");
    h.click(tl, h.clipPoint(0, 1));
    h.pump(50);
    bool sawDialog = false;
    h.setDialogHandler([&](QWidget* modal) {
        if (modal->objectName() != "attributesDialog") return false;
        sawDialog = true;
        auto* effects = modal->findChild<QCheckBox*>("attrEffects");
        if (effects) effects->setChecked(true);
        static_cast<QDialog*>(modal)->accept();
        return true;
    });
    trigger("Paste Attributes...");
    h.setDialogHandler({});
    CHECK(sawDialog && !find("w")->effects.empty() && find("w")->effects.back().pluginId == "thermal_vision" &&
          find("w")->effects.back().instanceId != find("v")->effects.back().instanceId, "Paste Attributes copies the effect");

    // Export Frame: the full-size frame at the playhead.
    h.scrub(2.5);
    h.pump(200);
    QString error;
    const QString framePath = dir + "/frame.png";
    QFile::remove(framePath);
    CHECK(h.exportFrameTo(framePath, &error), qPrintable("Export Frame wrote an image " + error));
    const QImage frame(framePath);
    double luma = 0.0;
    if (!frame.isNull()) {
        for (int y = 0; y < frame.height(); y += 8) {
            for (int x = 0; x < frame.width(); x += 8) luma += qGray(frame.pixel(x, y));
        }
        luma /= std::max(1, (frame.width() / 8) * (frame.height() / 8));
    }
    std::printf("[PREMIERE] exported frame %dx%d, mean luma %.1f\n", frame.width(), frame.height(), luma);
    CHECK(frame.width() == 640 && frame.height() == 360 && luma > 40.0, "the exported frame is full size and shows the picture");

    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        h.click(tl, h.clipPoint(1, 0));
        trigger("Enable / Disable Clip");
        trigger("Razor Tool");
        tl->setDuration(7.0);
        tl->zoomFit(900);
        h.pump(100);
        const QPoint hover = h.clipPoint(0, 1, 0.8);
        QMouseEvent move(QEvent::MouseMove, hover, tl->mapToGlobal(hover), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(tl, &move);
        h.pump(100);
        if (QWidget* tab = tl->parentWidget() ? tl->parentWidget()->parentWidget()->parentWidget() : nullptr) {
            tab->grab().save(shots + "/timeline_premiere_tools.png");
        }
        trigger("Selection Tool");
        std::printf("screenshots saved to %s\n", qPrintable(shots));
    }
    h.markSaved();
    pass("Premiere editing basics: ripple delete, sync lock, enable, Q/W, lift/extract, add edit, razor, toggles, marks, paste attributes, export frame");
}

// Premiere round two through the real window: the Ripple, Rolling, Slip and
// Slide tools (mouse drags), Add / Insert Frame Hold, Group, typing a time in
// the timecode field and the Audio Gain dialog.
static void testPremiereTrimTools(EditorHarness& h, const QString& dir, const Media& media) {
    const auto open = [&](const QString& name) {
        TimelineTrack v1 = track(1);
        TimelineTrack a1 = track(2, TimelineTrackType::Audio);
        ProjectClip video = clip(media.tone, "v", 0.0, 3.0, 0.0);
        ProjectClip audio = clip(media.tone, "va", 0.0, 3.0, 0.0);
        video.linkId = audio.linkId = "L1";
        v1.clips.push_back(video);
        v1.clips.push_back(clip(media.flash, "w", 1.0, 2.0, 3.0)); // [3,5) plays 1..3
        v1.clips.push_back(clip(media.flash, "x", 2.0, 2.0, 5.0)); // [5,7) plays 2..4
        a1.clips.push_back(audio);
        const bool ok = h.openProject(writeProjectFile(dir + "/" + name, {v1, a1}));
        h.pump(120);
        h.scrub(0.0);
        return ok;
    };
    const auto find = [](const std::string& id) -> ProjectClip* {
        for (auto& t : Project::instance().getTracks()) {
            for (auto& c : t.clips) {
                if (c.id == id) return &c;
            }
        }
        return nullptr;
    };
    const auto approx = [](double a, double b, double tolerance = 0.06) { return std::abs(a - b) < tolerance; };
    const auto trigger = [&](const char* text) {
        QAction* action = h.action(text);
        CHECK(action != nullptr, text);
        if (action) action->trigger();
        h.pump(60);
    };
    Timeline* tl = h.timeline();
    const int oneSecond = h.timeX(1.0) - h.timeX(0.0);

    // Ripple Edit: drag v's right edge 1 s left; w and x follow, va too.
    CHECK(open("trimtools.json"), "open");
    trigger("Snap in Timeline"); // exact mouse positions for the checks below
    CHECK(!tl->snappingEnabled(), "snapping off for the drags");
    trigger("Ripple Edit Tool");
    QPoint edge = h.clipEdgePoint(0, 0, true);
    h.drag(tl, edge, edge - QPoint(oneSecond, 0));
    h.pump(60);
    CHECK(approx(find("v")->sourceDuration, 2.0) && approx(find("va")->sourceDuration, 2.0) &&
          approx(find("w")->timelineStart, 2.0) && approx(find("x")->timelineStart, 4.0),
          "Ripple Edit: the clip gets shorter and everything after it moves up");
    h.undo()->trigger();
    h.pump(50);
    CHECK(approx(find("w")->timelineStart, 3.0, 1e-6), "undo the ripple edit");

    // Rolling Edit: drag the cut between v and w half a second right.
    trigger("Rolling Edit Tool");
    edge = h.clipEdgePoint(0, 0, true);
    h.drag(tl, edge, edge + QPoint(oneSecond / 2, 0));
    h.pump(60);
    CHECK(approx(find("v")->sourceDuration, 3.5) && approx(find("w")->timelineStart, 3.5) &&
          approx(find("w")->sourceStart, 1.5) && approx(find("w")->timelineStart + find("w")->sourceDuration, 5.0, 1e-6),
          "Rolling Edit: the cut moves, the end of w stays");
    h.undo()->trigger();
    h.pump(50);

    // Slip: drag w half a second right: earlier footage, same place.
    trigger("Slip Tool");
    QPoint body = h.clipPoint(0, 1);
    h.drag(tl, body, body + QPoint(oneSecond / 2, 0));
    h.pump(60);
    CHECK(approx(find("w")->sourceStart, 0.5) && approx(find("w")->timelineStart, 3.0, 1e-6) &&
          approx(find("w")->sourceDuration, 2.0, 1e-6), "Slip: other footage in the same place and length");
    h.undo()->trigger();
    h.pump(50);

    // Slide: drag w half a second right: v longer, x shorter, x's end fixed.
    trigger("Slide Tool");
    body = h.clipPoint(0, 1);
    h.drag(tl, body, body + QPoint(oneSecond / 2, 0));
    h.pump(60);
    CHECK(approx(find("w")->timelineStart, 3.5) && approx(find("w")->sourceStart, 1.0, 1e-6) &&
          approx(find("v")->sourceDuration, 3.5) && approx(find("x")->timelineStart, 5.5) &&
          approx(find("x")->timelineStart + find("x")->sourceDuration, 7.0, 1e-6),
          "Slide: the clip moves, its neighbours absorb it");
    h.undo()->trigger();
    h.pump(50);
    trigger("Selection Tool");
    trigger("Snap in Timeline");

    // Frame holds at the playhead.
    h.scrub(1.0);
    h.click(tl, h.clipPoint(0, 0));
    trigger("Add Frame Hold");
    const ProjectClip* held = nullptr;
    for (const auto& c : Project::instance().getTracks()[0].clips) {
        if (c.speed.hold) held = &c;
    }
    CHECK(held && approx(held->timelineStart, 1.0, 1e-6) && approx(held->sourceStart, 1.0, 1e-6) &&
          approx(held->sourceDuration, 2.0, 1e-6) && approx(find("va")->sourceDuration, 3.0, 1e-6),
          "Add Frame Hold: v holds the frame from the playhead; its audio is untouched");
    h.scrub(2.5);
    h.pump(150);
    CHECK(h.activeClipId() == QString::fromStdString(held ? held->id : std::string()), "the held frame is on screen");
    h.undo()->trigger();
    h.pump(50);
    h.scrub(1.0);
    h.click(tl, h.clipPoint(0, 0));
    trigger("Insert Frame Hold Segment");
    CHECK(approx(find("w")->timelineStart, 5.0, 1e-6) && approx(find("x")->timelineStart, 7.0, 1e-6) &&
          Project::instance().getTracks()[1].clips.size() == 2,
          "Insert Frame Hold Segment: a 2 s still; later clips (and the audio after the playhead) move later");
    h.undo()->trigger();
    h.pump(50);

    // Group: select w and x, group them; clicking x selects both.
    h.click(tl, h.clipPoint(0, 1));
    h.clickWith(tl, h.clipPoint(0, 2), Qt::ControlModifier);
    trigger("Group");
    h.click(tl, h.clipPoint(0, 0));
    h.click(tl, h.clipPoint(0, 2));
    h.pump(50);
    CHECK(tl->selectedClips() == std::set<std::string>({"w", "x"}), "clicking a grouped clip selects its group");
    h.clickWith(tl, h.clipPoint(0, 2), Qt::AltModifier);
    h.pump(50);
    CHECK(tl->selectedClips() == std::set<std::string>({"x"}), "Alt-click selects one clip of a group");
    h.click(tl, h.clipPoint(0, 2));
    trigger("Ungroup");
    h.click(tl, h.clipPoint(0, 2));
    h.pump(50);
    CHECK(tl->selectedClips() == std::set<std::string>({"x"}), "ungrouped");

    // Typing a time into the timecode field.
    auto* field = h.window().findChild<QLineEdit*>("timecodeField");
    CHECK(field != nullptr, "timecode field");
    if (field) {
        field->setFocus();
        h.pump(30);
        field->setText("00:00:04:15");
        h.keyPress(field, Qt::Key_Return);
        h.pump(60);
        CHECK(approx(h.playhead(), 4.5, 1e-3), "typing 00:00:04:15 jumps there");
        field->setFocus();
        field->setText("+15");
        h.keyPress(field, Qt::Key_Return);
        h.pump(60);
        CHECK(approx(h.playhead(), 5.0, 1e-3), "+15 moves 15 frames on");
        field->setFocus();
        field->setText("nonsense");
        h.keyPress(field, Qt::Key_Return);
        h.pump(60);
        CHECK(approx(h.playhead(), 5.0, 1e-3) && !field->hasFocus(), "an unreadable time leaves the playhead");
    }

    // Audio Gain: adjust by -6 dB, then normalize the peak.
    WaveformCache::instance().peaks(find("va")->filePath);
    WaveformCache::instance().waitIdle(10000);
    h.click(tl, h.clipPoint(1, 0));
    const auto gainDialog = [&](const char* radioName, double value) {
        bool seen = false;
        h.setDialogHandler([&](QWidget* modal) {
            if (modal->objectName() != "audioGainDialog") return false;
            seen = true;
            auto* radio = modal->findChild<QRadioButton*>(radioName);
            auto* spin = modal->findChild<QDoubleSpinBox*>(QString(radioName) + "Value");
            if (spin) spin->setValue(value);
            if (radio) radio->setChecked(true);
            static_cast<QDialog*>(modal)->accept();
            return true;
        });
        trigger("Audio Gain...");
        h.setDialogHandler({});
        return seen;
    };
    CHECK(gainDialog("gainAdjust", -6.0) && approx(TimelineEdit::clipLevelDb(*find("va")), -6.0, 0.01),
          "Audio Gain: adjust by -6 dB");
    float low = 0.0f;
    float high = 0.0f;
    const auto peaks = WaveformCache::instance().peaks(find("va")->filePath);
    const bool havePeaks = peaks && peaks->range(0.0, 3.0, -1, low, high);
    const double footageDb = ClipGain::linearToDb(std::max(std::abs(low), std::abs(high)));
    std::printf("[TRIMTOOLS] tone peak %.2f dBFS\n", footageDb);
    // The tone peaks at about -16 dBFS: -8 dBFS is within the +12 dB limit.
    CHECK(havePeaks && gainDialog("gainNormalizeMax", -8.0) &&
          approx(footageDb + TimelineEdit::clipLevelDb(*find("va")), -8.0, 0.05),
          "Audio Gain: Normalize Max Peak brings the peak to -8 dBFS");
    CHECK(gainDialog("gainNormalizeAll", 0.0) && approx(TimelineEdit::clipLevelDb(*find("va")), 12.0, 0.01),
          "Normalize All Peaks stops at the +12 dB limit");

    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        h.scrub(1.0);
        h.click(tl, h.clipPoint(0, 0));
        trigger("Add Frame Hold");
        trigger("Slip Tool");
        tl->setDuration(8.0);
        tl->zoomFit(900);
        h.pump(100);
        if (QWidget* tab = tl->parentWidget() ? tl->parentWidget()->parentWidget()->parentWidget() : nullptr) {
            tab->grab().save(shots + "/timeline_trim_tools.png");
        }
        trigger("Selection Tool");
    }
    h.markSaved();
    pass("Premiere trim tools, frame holds, groups, timecode entry and audio gain");
}

// Premiere round three: the History panel (named steps, click to go back and
// forward), J/K/L shuttle and the video thumbnails on the timeline.
static void testHistoryShuttleThumbnails(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    TimelineTrack a1 = track(2, TimelineTrackType::Audio);
    ProjectClip video = clip(media.tone, "v", 0.0, 3.0, 0.0);
    ProjectClip audio = clip(media.tone, "va", 0.0, 3.0, 0.0);
    video.linkId = audio.linkId = "L1";
    v1.clips.push_back(video);
    v1.clips.push_back(clip(media.flash, "w", 1.0, 2.0, 4.0));
    a1.clips.push_back(audio);
    CHECK(h.openProject(writeProjectFile(dir + "/history.json", {v1, a1})), "open");
    h.pump(150);
    Timeline* tl = h.timeline();
    const auto find = [](const std::string& id) -> ProjectClip* {
        for (auto& t : Project::instance().getTracks()) {
            for (auto& c : t.clips) {
                if (c.id == id) return &c;
            }
        }
        return nullptr;
    };
    const auto trigger = [&](const char* text) {
        QAction* action = h.action(text);
        CHECK(action != nullptr, text);
        if (action) action->trigger();
        h.pump(60);
    };
    auto* history = h.window().findChild<QListWidget*>("historyList");
    CHECK(history && history->count() == 1 && history->item(0)->text() == "Open", "a freshly opened project has no steps");

    // Three edits: their names come from what they did.
    h.click(tl, h.clipPoint(0, 1));
    trigger("Enable / Disable Clip");
    h.click(tl, h.clipPoint(0, 0));
    trigger("Ripple Delete");
    QPoint from = h.clipPoint(0, 0);
    h.drag(tl, from, from + QPoint(h.timeX(1.0) - h.timeX(0.0), 0));
    h.pump(80);
    const QStringList steps = AppState::instance().undoStepNames();
    std::printf("[HISTORY] steps: %s\n", qPrintable(steps.join(" | ")));
    CHECK(steps.size() == 3 && steps[0].startsWith("Disabled 1 clip") && steps[1].startsWith("Ripple deleted") &&
          steps[2] == "Move clip", "each step is named after its edit");
    CHECK(history && history->count() == 4 && history->currentRow() == 3, "the History panel lists them; the last is current");

    // Click "Open": back to the start; click the second step: forward again.
    if (history) {
        const QRect first = history->visualItemRect(history->item(0));
        h.click(history->viewport(), first.center());
        h.pump(80);
    }
    CHECK(find("v") && find("w") && find("w")->enabled && AppState::instance().redoStackSize() == 3,
          "clicking Open goes back before the first step");
    CHECK(history && history->count() == 4 && history->currentRow() == 0 && history->item(3)->font().italic(),
          "the undone steps stay listed, dimmed");
    if (history) {
        const QRect second = history->visualItemRect(history->item(2));
        h.click(history->viewport(), second.center());
        h.pump(80);
    }
    CHECK(!find("v") && find("w") && !find("w")->enabled && AppState::instance().redoStackSize() == 1,
          "clicking a dimmed step redoes up to it");
    const QString historyShots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!historyShots.isEmpty()) {
        if (auto* dock = h.window().findChild<QDockWidget*>("panelHistory")) {
            QDir().mkpath(historyShots);
            dock->show();
            dock->raise();
            h.pump(150);
            dock->grab().save(historyShots + "/history_panel.png");
        }
    }
    trigger("Redo");
    CHECK(AppState::instance().redoStackSize() == 0, "redo the last one");

    // J / K / L.
    h.scrub(2.0);
    trigger("Shuttle Right (play forward, faster each press)");
    CHECK(h.isPlaying(), "L plays");
    trigger("Shuttle Right (play forward, faster each press)");
    const double before = h.playhead();
    h.pump(400);
    const double forward = h.playhead() - before;
    std::printf("[SHUTTLE] 2x forward moved %.2f s in 0.4 s\n", forward);
    CHECK(forward > 0.5 && forward < 1.2, "L again doubles the speed");
    trigger("Shuttle Stop");
    CHECK(!h.isPlaying(), "K stops");
    h.scrub(3.0);
    trigger("Shuttle Left (play backward, faster each press)");
    h.pump(400);
    const double backward = 3.0 - h.playhead();
    std::printf("[SHUTTLE] 1x backward moved %.2f s in 0.4 s\n", backward);
    CHECK(h.isPlaying() && backward > 0.2 && backward < 0.6, "J plays backward");
    trigger("Shuttle Stop");
    CHECK(!h.isPlaying(), "K stops again");

    // Thumbnails: the painted clip requests its frames; they decode in the
    // background and show the picture (colour bars), not the plain tint.
    CHECK(h.openProject(writeProjectFile(dir + "/history_thumbs.json", {v1, a1})), "reopen for thumbnails");
    h.pump(150);
    tl->setThumbnailMode(Timeline::Thumbnails::Continuous);
    tl->repaint();
    ThumbnailCache::instance().waitIdle(10000);
    h.pump(100);
    tl->repaint();
    const auto& clips = Project::instance().getTracks()[0].clips;
    const ProjectClip* tone = nullptr;
    for (const auto& c : clips) {
        if (c.filePath == media.tone.toStdString()) tone = &c;
    }
    bool colourful = false;
    if (tone) {
        const QRect rect = tl->clipRect(0, *tone);
        const QImage shot = tl->grab(rect).toImage();
        int saturated = 0;
        for (int x = 2; x < shot.width() - 2; x += 3) {
            const QColor c = shot.pixelColor(x, shot.height() - 4);
            if (c.saturation() > 120 && c.value() > 120) ++saturated;
        }
        colourful = saturated > 5;
        std::printf("[THUMBS] %zu cached, %d saturated pixels on the clip\n", ThumbnailCache::instance().cachedCount(), saturated);
    }
    CHECK(ThumbnailCache::instance().cachedCount() > 0 && colourful, "video clips show thumbnails of their footage");

    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        tl->setDuration(7.0);
        tl->zoomFit(900);
        tl->repaint();
        ThumbnailCache::instance().waitIdle(10000);
        h.pump(150);
        if (QWidget* tab = tl->parentWidget() ? tl->parentWidget()->parentWidget()->parentWidget() : nullptr) {
            tab->grab().save(shots + "/timeline_thumbnails.png");
        }
    }
    h.markSaved();
    pass("History panel, J/K/L shuttle and video thumbnails");
}

static void testProgramMonitor(EditorHarness& h, const QString& dir, const Media& media) {
    // A 4:3 clip after the 16:9 one.
    const QString narrowFile = dir + "/four_three.mp4";
    CHECK(ffmpeg({"-y", "-f", "lavfi", "-i", "testsrc2=s=480x360:r=30:d=2", "-c:v", "libx264", "-preset", "veryfast",
                  "-pix_fmt", "yuv420p", narrowFile}), "make a 4:3 clip");
    TimelineTrack v = track(1);
    v.clips.push_back(clip(media.tone, "wide", 0.0, 2.0, 0.0));
    v.clips.push_back(clip(narrowFile, "narrow", 0.0, 2.0, 2.0));
    CHECK(h.openProject(writeProjectFile(dir + "/monitor.json", {v})), "open");
    h.pump(150);
    auto* monitor = h.window().findChild<ProgramMonitor*>("programMonitor");
    auto* zoom = h.window().findChild<QComboBox*>("monitorZoomCombo");
    GLWidget* view = h.gl();
    CHECK(monitor && zoom && view && view->parentWidget() == monitor->viewport(), "the preview sits in the Program monitor");
    if (!monitor || !zoom || !view) return;
    const auto setZoom = [&](int level) {
        zoom->setCurrentIndex(zoom->findData(level));
        h.pump(60);
    };
    const auto grabPreview = [&] {
        const qint64 since = h.nowNs();
        view->update();
        h.waitForPaint(since, [](const EditorHarness::Paint&) { return true; }, 10000);
        h.pump(60);
        return view->grabRenderedFrame();
    };
    const auto centred = [&] {
        const QRect area = monitor->viewport()->rect();
        const QRect picture = view->geometry();
        return std::abs(picture.left() - (area.width() - picture.right() - 1)) <= 1 &&
               std::abs(picture.top() - (area.height() - picture.bottom() - 1)) <= 1;
    };
    const auto aspectIs = [&](double aspect) {
        return std::abs(view->width() - view->height() * aspect) <= 1.5;
    };
    setZoom(ProgramMonitor::kFit);
    h.scrub(0.5);
    h.pump(100);

    // Fit: the picture keeps its own shape, centred, touching two edges.
    const QRect area = monitor->viewport()->rect();
    std::printf("[MONITOR] panel %dx%d, 16:9 picture %dx%d\n", area.width(), area.height(), view->width(), view->height());
    CHECK(monitor->sourceSize() == QSize(640, 360), "the monitor knows the footage's size");
    CHECK(aspectIs(16.0 / 9.0) && centred() &&
          (std::abs(view->width() - area.width()) <= 1 || std::abs(view->height() - area.height()) <= 1),
          "Fit letterboxes the 16:9 picture instead of stretching it");
    // A wide and a tall panel (the layout puts it back afterwards).
    monitor->resize(1000, 300);
    h.pump(30);
    CHECK(view->size() == QSize(533, 300) && centred(), "a wide panel: pillarboxed");
    monitor->resize(400, 900);
    h.pump(30);
    CHECK(view->size() == QSize(400, 225) && centred(), "a tall panel: letterboxed");
    monitor->parentWidget()->layout()->invalidate();
    monitor->parentWidget()->layout()->activate();
    h.pump(60);
    const QImage fitFrame = grabPreview();

    // The 4:3 clip: the monitor keeps the sequence frame (set by the first
    // clip) and the clip is fitted inside it.
    h.scrub(2.5);
    h.pump(150);
    CHECK(monitor->sourceSize() == QSize(640, 360) && aspectIs(16.0 / 9.0) && centred(),
          "a 4:3 clip shows inside the 16:9 sequence frame");
    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        grabPreview();
        monitor->grab().save(shots + "/program_monitor_fit.png");
    }

    // Zoom levels: 100% is the footage's own pixels; above it the effects
    // still render at the source size and the picture is scaled up.
    const double ratio = view->devicePixelRatioF();
    setZoom(100);
    CHECK(std::abs(view->width() - 640 / ratio) <= 1 && std::abs(view->height() - 360 / ratio) <= 1, "100% is the sequence frame size");
    h.scrub(0.5);
    h.pump(150);
    setZoom(200);
    std::printf("[MONITOR] 200%%: picture %dx%d, renders at %dx%d, scrollbars %d/%d\n", view->width(), view->height(),
                view->previewRenderSize().width(), view->previewRenderSize().height(),
                monitor->horizontalScrollBar()->maximum(), monitor->verticalScrollBar()->maximum());
    CHECK(std::abs(view->width() - 1280 / ratio) <= 1 && view->previewRenderSize().width() <= 640,
          "200% doubles the picture but renders at the source size");
    const bool wider = view->width() > monitor->viewport()->width();
    CHECK(wider == (monitor->horizontalScrollBar()->maximum() > 0), "the zoomed picture scrolls when it is larger than the panel");
    const QImage zoomedFrame = grabPreview();
    int compared = 0;
    int matching = 0;
    for (const QPointF point : {QPointF(0.2, 0.3), QPointF(0.5, 0.5), QPointF(0.8, 0.7), QPointF(0.35, 0.8)}) {
        if (fitFrame.isNull() || zoomedFrame.isNull()) break;
        const QColor a = fitFrame.pixelColor(int(point.x() * (fitFrame.width() - 1)), int(point.y() * (fitFrame.height() - 1)));
        const QColor b = zoomedFrame.pixelColor(int(point.x() * (zoomedFrame.width() - 1)), int(point.y() * (zoomedFrame.height() - 1)));
        ++compared;
        if (std::abs(a.red() - b.red()) < 40 && std::abs(a.green() - b.green()) < 40 && std::abs(a.blue() - b.blue()) < 40) ++matching;
    }
    CHECK(compared == 4 && matching >= 3, "the zoomed preview shows the same picture");
    setZoom(10);
    CHECK(view->width() <= 70 && centred(), "10% is small and centred");
    setZoom(ProgramMonitor::kFit);
    CHECK(aspectIs(16.0 / 9.0) && centred() && monitor->horizontalScrollBar()->maximum() == 0, "back to Fit");
    CHECK(QSettings().value("Monitor/Zoom", -1).toInt() == ProgramMonitor::kFit, "the zoom level is remembered (in this app's own settings)");
    h.markSaved();
    pass("Program monitor: aspect-correct Fit, zoom levels, scrolling");
}

static void testMarkersPanel(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v = track(1);
    v.clips.push_back(clip(media.tone, "v", 0.0, 6.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/markers_panel.json", {v})), "open");
    h.pump(150);
    Timeline* tl = h.timeline();
    auto* list = h.window().findChild<QTreeWidget*>("markersList");
    auto* search = h.window().findChild<QLineEdit*>("markersSearch");
    auto* colors = h.window().findChild<QComboBox*>("markersColorFilter");
    CHECK(list && search && colors, "the Markers panel exists");
    if (!list || !search || !colors) return;
    if (auto* dock = h.window().findChild<QDockWidget*>("panelMarkers")) {
        dock->show();
        dock->raise();
    }
    h.pump(50);
    const auto rows = [&] {
        QStringList names;
        for (int i = 0; i < list->topLevelItemCount(); ++i) {
            if (!list->topLevelItem(i)->data(0, Qt::UserRole).toString().isEmpty()) names << list->topLevelItem(i)->text(0);
        }
        return names;
    };
    const auto rowOf = [&](const QString& name) -> QTreeWidgetItem* {
        for (int i = 0; i < list->topLevelItemCount(); ++i) {
            if (list->topLevelItem(i)->text(0) == name) return list->topLevelItem(i);
        }
        return nullptr;
    };
    // The panel can be short: scroll a row into view before clicking it.
    const auto rowPoint = [&](QTreeWidgetItem* item) {
        list->scrollToItem(item);
        h.pump(10);
        return list->visualItemRect(item).center();
    };
    CHECK(rows().isEmpty() && list->topLevelItemCount() == 1 && list->topLevelItem(0)->text(0).startsWith("No markers yet"),
          "an empty project says how to add a marker");

    h.addMarker(1.0);
    h.addMarker(2.5);
    h.addMarker(4.0);
    h.pump(30);
    CHECK(rows() == QStringList({"Marker 1", "Marker 2", "Marker 3"}), "the panel lists the markers in time order");

    // Double-click a row: the dialog turns it into a coloured range marker.
    h.setDialogHandler([](QWidget* widget) {
        if (widget->objectName() != "markerDialog") return false;
        auto* dialog = qobject_cast<QDialog*>(widget);
        auto* name = widget->findChild<QLineEdit*>("markerName");
        auto* duration = widget->findChild<QDoubleSpinBox*>("markerDuration");
        auto* color = widget->findChild<QComboBox*>("markerColor");
        auto* comment = widget->findChild<QPlainTextEdit*>("markerComment");
        if (!dialog || !name || !duration || !color || !comment) return false;
        name->setText("Chorus");
        duration->setValue(1.25);
        color->setCurrentIndex(color->findText("Mango"));
        comment->setPlainText("Lift the music here\nthen hold");
        dialog->accept();
        return true;
    });
    if (QTreeWidgetItem* second = rowOf("Marker 2")) {
        const QPoint at = rowPoint(second);
        std::printf("[MARKERS] list visible %d, size %dx%d, row at (%d, %d)\n", int(list->isVisible()), list->width(), list->height(),
                    at.x(), at.y());
        h.doubleClick(list->viewport(), at);
    }
    h.pump(120);
    h.setDialogHandler(nullptr);
    auto& markers = Project::instance().getMarkers();
    CHECK(markers.size() == 3 && markers[1].name == "Chorus" && std::abs(markers[1].duration - 1.25) < 1e-9 &&
          markers[1].color == "#EDA63B" && AppState::instance().undoStepNames().size() == 4,
          "double-click edits the marker (one undo step); it now has a duration");
    QTreeWidgetItem* chorus = rowOf("Chorus");
    std::printf("[MARKERS] row: %s | %s | %s | %s | %s\n", chorus ? qPrintable(chorus->text(0)) : "-",
                chorus ? qPrintable(chorus->text(1)) : "-", chorus ? qPrintable(chorus->text(2)) : "-",
                chorus ? qPrintable(chorus->text(3)) : "-", chorus ? qPrintable(chorus->text(4)) : "-");
    CHECK(chorus && !chorus->text(2).isEmpty() && !chorus->text(3).isEmpty() && chorus->text(4) == "Lift the music here",
          "the row shows In, Out, duration and the comment's first line");

    // Click a row: the playhead goes there and the ruler selects the marker.
    h.scrub(0.0);
    if (QTreeWidgetItem* third = rowOf("Marker 3")) h.click(list->viewport(), rowPoint(third));
    h.pump(50);
    CHECK(std::abs(h.playhead() - 4.0) < 1e-6 && tl->selectedMarker() == markers[2].id, "a click jumps to the marker");

    // Search (names and comments) and the colour filter.
    search->setText("music");
    h.pump(20);
    CHECK(rows() == QStringList({"Chorus"}), "search finds text in comments");
    search->setText("nothing like this");
    h.pump(20);
    CHECK(rows().isEmpty() && list->topLevelItem(0)->text(0).startsWith("No markers match"), "no match says so");
    search->clear();
    colors->setCurrentIndex(colors->findText("Mango"));
    h.pump(20);
    CHECK(rows() == QStringList({"Chorus"}), "the color filter");
    colors->setCurrentIndex(0);
    h.pump(20);
    CHECK(rows().size() == 3, "all colors again");

    // Set In/Out to a range marker.
    h.setInOutToMarker(QString::fromStdString(markers[1].id));
    CHECK(std::abs(h.markInPoint() - 2.5) < 1e-9 && std::abs(h.markOutPoint() - 3.75) < 1e-9, "Set In/Out to Marker spans the range");

    // Delete in the list removes the selected markers (never clips); undo restores them.
    list->clearSelection();
    if (QTreeWidgetItem* first = rowOf("Marker 1")) first->setSelected(true);
    if (QTreeWidgetItem* third = rowOf("Marker 3")) third->setSelected(true);
    list->setFocus();
    h.keyPress(list, Qt::Key_Delete);
    h.pump(50);
    CHECK(markers.size() == 1 && markers[0].name == "Chorus" && Project::instance().getTracks()[0].clips.size() == 1 &&
          rows() == QStringList({"Chorus"}), "Delete removes the selected markers, not clips");
    CHECK(!AppState::instance().undoStepNames().isEmpty() && AppState::instance().undoStepNames().last() == "Delete 2 markers",
          "one named undo step");
    h.undo()->trigger();
    h.pump(50);
    CHECK(Project::instance().getMarkers().size() == 3 && rows().size() == 3, "undo brings them back and the panel follows");

    // The range survives save and reopen.
    const QString saved = dir + "/markers_saved.json";
    CHECK(h.saveProjectTo(saved), "save");
    CHECK(h.openProject(saved), "reopen");
    h.pump(100);
    const auto& reopened = Project::instance().getMarkers();
    CHECK(reopened.size() == 3 && std::abs(reopened[1].duration - 1.25) < 1e-9 && reopened[0].duration == 0.0 &&
          rows().size() == 3, "range markers are saved; point markers stay points");

    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        if (auto* dock = h.window().findChild<QDockWidget*>("panelMarkers")) {
            dock->show();
            dock->raise();
            h.pump(100);
            dock->grab().save(shots + "/markers_panel.png");
        }
        tl->setDuration(6.0);
        tl->zoomFit(900);
        tl->repaint();
        tl->grab(QRect(0, 0, std::min(tl->width(), 1100), 120)).save(shots + "/timeline_range_marker.png");
    }
    h.markSaved();
    pass("Markers panel: list, jump, edit, search, color filter, delete, range markers");
}

static void testCompositing(EditorHarness& h, const QString& dir, const Media& media) {
    const QString narrowFile = dir + "/composite_43.mp4";
    if (!QFileInfo::exists(narrowFile)) {
        ffmpeg({"-y", "-f", "lavfi", "-i", "testsrc2=s=480x360:r=30:d=2", "-c:v", "libx264", "-preset", "veryfast",
                "-pix_fmt", "yuv420p", narrowFile});
    }
    TimelineTrack v1 = track(1);
    TimelineTrack v2 = track(2);
    v1.clips.push_back(clip(media.tone, "bars", 0.0, 4.0, 0.0));
    v2.clips.push_back(clip(media.flash, "black", 0.0, 1.5, 0.0)); // black until the flash at 2 s
    v2.clips.push_back(clip(media.tone, "bars2", 0.0, 1.0, 1.5));
    v2.clips.push_back(clip(narrowFile, "narrow", 0.0, 1.0, 2.5));
    CHECK(h.openProject(writeProjectFile(dir + "/composite.json", {v1, v2})), "open");
    h.pump(150);
    GLWidget* view = h.gl();
    Timeline* tl = h.timeline();
    auto* opacity = h.window().findChild<QDoubleSpinBox*>("motion_opacity");
    auto* scale = h.window().findChild<QDoubleSpinBox*>("motion_scale");
    auto* positionX = h.window().findChild<QDoubleSpinBox*>("motion_positionX");
    auto* positionY = h.window().findChild<QDoubleSpinBox*>("motion_positionY");
    auto* rotation = h.window().findChild<QDoubleSpinBox*>("motion_rotation");
    auto* blend = h.window().findChild<QComboBox*>("motionBlendMode");
    auto* opacityWatch = h.window().findChild<QToolButton*>("motionStopwatch_opacity");
    CHECK(opacity && scale && positionX && positionY && rotation && blend && opacityWatch, "the Effect Controls panel exists");
    if (!opacity || !scale || !positionX || !positionY || !rotation || !blend || !opacityWatch) return;

    const auto grab = [&] {
        const qint64 since = h.nowNs();
        view->update();
        h.waitForPaint(since, [](const EditorHarness::Paint&) { return true; }, 10000);
        h.pump(40);
        return view->grabRenderedFrame();
    };
    const auto at = [](const QImage& image, double x, double y) {
        return image.pixelColor(int(x * (image.width() - 1)), int(y * (image.height() - 1)));
    };
    const auto brightness = [](const QColor& c) { return (c.red() + c.green() + c.blue()) / 3.0; };
    const auto& tracks = Project::instance().getTracks();
    const auto setHidden = [&](int index, bool hidden) {
        Project::instance().getTracks()[static_cast<size_t>(index)].hidden = hidden;
        h.scrub(h.playhead());
        h.pump(60);
    };

    // The black clip covers the bars: nothing is composited.
    h.scrub(0.5);
    h.pump(100);
    CHECK(view->underlayCount() == 0, "an opaque full-frame clip hides the tracks below without rendering them");
    setHidden(1, true);
    const QImage barsOnly = grab();
    setHidden(1, false);

    // Opacity 50%: the bars show through at half brightness.
    h.click(tl, h.clipPoint(1, 0));
    h.pump(60);
    opacity->setValue(50.0);
    h.pump(80);
    CHECK(Project::instance().getTracks()[1].clips[0].transform.values[ClipTransform::Opacity] == 50.0 &&
          view->underlayCount() == 1, "Opacity 50% composites the clip over the track below");
    const QImage half = grab();
    const double ratio = brightness(at(half, 0.25, 0.4)) / std::max(1.0, brightness(at(barsOnly, 0.25, 0.4)));
    std::printf("[COMPOSITE] opacity 50%%: brightness ratio %.2f (expect 0.5)\n", ratio);
    CHECK(std::abs(ratio - 0.5) < 0.12, "50% black over the bars halves their brightness");
    opacity->setValue(100.0);
    h.pump(80);
    CHECK(view->underlayCount() == 0, "back to 100%: the bars are hidden again");

    // Scale 50% at the centre: black in the middle, bars in the corners.
    scale->setValue(50.0);
    h.pump(80);
    const QImage small = grab();
    std::printf("[COMPOSITE] scale 50%%: centre %d, corner %d (bars corner %d)\n", int(brightness(at(small, 0.5, 0.5))),
                int(brightness(at(small, 0.1, 0.1))), int(brightness(at(barsOnly, 0.1, 0.1))));
    CHECK(brightness(at(small, 0.5, 0.5)) < 20 && std::abs(brightness(at(small, 0.1, 0.1)) - brightness(at(barsOnly, 0.1, 0.1))) < 25,
          "a half-size clip shows the track below around it");
    // Position: the half-size picture moves to the top-left quadrant.
    const QSize frame(640, 360);
    positionX->setValue(frame.width() * 0.25);
    positionY->setValue(frame.height() * 0.25);
    h.pump(80);
    const QImage moved = grab();
    CHECK(brightness(at(moved, 0.25, 0.25)) < 20 && std::abs(brightness(at(moved, 0.75, 0.75)) - brightness(at(barsOnly, 0.75, 0.75))) < 25,
          "Position moves the picture (bars where it was)");
    // Rotation 90 degrees about its centre (160, 90): the 320x180 picture
    // becomes 180 wide (x 70..250) and 320 tall (y -70..250).
    rotation->setValue(90.0);
    h.pump(80);
    const QImage turned = grab();
    std::printf("[COMPOSITE] rotated: (160,220) %d, (300,90) %d\n", int(brightness(at(turned, 0.25, 0.61))),
                int(brightness(at(turned, 0.47, 0.25))));
    CHECK(brightness(at(turned, 0.25, 0.61)) < 20 && brightness(at(turned, 0.47, 0.25)) > 20,
          "Rotation turns the picture about its anchor");
    // Undo the motion edits (one undo step per property).
    for (int i = 0; i < 4; ++i) {
        h.undo()->trigger();
        h.pump(40);
    }
    const auto& black = Project::instance().getTracks()[1].clips[0];
    CHECK(black.transform.values[ClipTransform::Scale] == 100.0 && black.transform.values[ClipTransform::Rotation] == 0.0 &&
          black.transform.values[ClipTransform::PositionX] == 0.5, "undo restores Motion step by step");

    // Difference of identical layers is black.
    h.scrub(2.0);
    h.pump(100);
    h.click(tl, h.clipPoint(1, 1));
    h.pump(60);
    blend->setCurrentIndex(blend->findData(static_cast<int>(BlendMode::Difference)));
    h.pump(80);
    const QImage difference = grab();
    double peak = 0.0;
    for (const QPointF p : {QPointF(0.1, 0.2), QPointF(0.4, 0.5), QPointF(0.7, 0.3), QPointF(0.9, 0.8)}) {
        peak = std::max(peak, brightness(at(difference, p.x(), p.y())));
    }
    std::printf("[COMPOSITE] difference of identical frames: max brightness %.1f\n", peak);
    CHECK(Project::instance().getTracks()[1].clips[1].transform.blend == BlendMode::Difference && peak < 12.0,
          "Difference blend of the same footage is black");

    // Keyframed opacity: 0% at the clip start, 100% one second later.
    h.click(tl, h.clipPoint(1, 0));
    h.scrub(0.0);
    h.pump(60);
    opacityWatch->setChecked(true);
    h.pump(30);
    opacity->setValue(0.0);
    h.scrub(1.0);
    h.pump(60);
    opacity->setValue(100.0);
    h.scrub(0.5);
    h.pump(80);
    const auto& faded = Project::instance().getTracks()[1].clips[0].transform;
    CHECK(faded.animated(ClipTransform::Opacity) && faded.curves[ClipTransform::Opacity].getKeyframes().size() == 2 &&
          std::abs(faded.at(ClipTransform::Opacity, 0.5) - 50.0) < 1.0 && std::abs(opacity->value() - 50.0) < 1.0,
          "opacity keyframes interpolate (50% half way)");

    // A 4:3 clip in the 16:9 sequence is fitted inside it (transparent bars).
    h.scrub(2.8);
    h.pump(120);
    const QImage fitted = grab();
    std::printf("[COMPOSITE] 4:3 clip: left edge alpha %d, centre alpha %d\n", at(fitted, 0.02, 0.5).alpha(), at(fitted, 0.5, 0.5).alpha());
    CHECK(view->topComposite().sourceWidth == 480, "the top layer knows the clip's own size");
    // The bars track below shows at the sides (alpha) of the fitted 4:3 picture.
    CHECK(at(fitted, 0.02, 0.5).alpha() == 255 && std::abs(brightness(at(fitted, 0.02, 0.5)) - brightness(at(barsOnly, 0.02, 0.5))) < 30,
          "a 4:3 clip is fitted, with the track below visible at the sides");

    // Export renders the same composite as the preview.
    h.scrub(0.5);
    h.pump(100);
    const QImage previewFrame = grab();
    std::vector<uint8_t> rgba;
    const bool exported = view->renderExportFrame(640, 360, rgba);
    bool exportMatches = false;
    if (exported && rgba.size() == size_t(640 * 360 * 4)) {
        const QImage exportImage(rgba.data(), 640, 360, QImage::Format_RGBA8888);
        exportMatches = std::abs(brightness(at(exportImage, 0.25, 0.4)) - brightness(at(previewFrame, 0.25, 0.4))) < 20 &&
                        std::abs(brightness(at(exportImage, 0.7, 0.6)) - brightness(at(previewFrame, 0.7, 0.6))) < 20;
        std::printf("[COMPOSITE] export vs preview at (0.25,0.4): %d vs %d\n", int(brightness(at(exportImage, 0.25, 0.4))),
                    int(brightness(at(previewFrame, 0.25, 0.4))));
    }
    CHECK(exported && exportMatches, "the export composite matches the preview");

    // Saved and reopened.
    const QString saved = dir + "/composite_saved.json";
    CHECK(h.saveProjectTo(saved) && h.openProject(saved), "save and reopen");
    h.pump(100);
    const auto& reopened = Project::instance().getTracks()[1].clips;
    CHECK(reopened.size() == 3 && reopened[0].transform.animated(ClipTransform::Opacity) &&
          reopened[1].transform.blend == BlendMode::Difference, "Motion, Opacity keys and blend modes are saved");
    (void)tracks;

    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        h.click(tl, h.clipPoint(1, 0));
        h.scrub(0.5);
        h.pump(60);
        scale->setValue(55.0);
        positionX->setValue(640 * 0.7);
        positionY->setValue(360 * 0.68);
        rotation->setValue(-8.0);
        h.pump(120);
        grab().save(shots + "/composite_pip.png");
        if (auto* dock = h.window().findChild<QDockWidget*>("panelEffectControls")) {
            dock->show();
            dock->raise();
            h.pump(100);
            dock->grab().save(shots + "/effect_controls.png");
        }
    }
    h.markSaved();
    pass("Compositing: tracks stack with Motion, Opacity, blend modes and keyframes; fit; export");
}

// File > New items: titles, color mattes, bars, the counting leader and
// adjustment layers, drawn at the sequence size and composited like footage.
static void testGenerators(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    v1.clips.push_back(clip(media.tone, "bars", 0.0, 4.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/generators.json", {v1})), "open");
    h.pump(150);
    GLWidget* view = h.gl();
    const auto grab = [&] {
        const qint64 since = h.nowNs();
        view->update();
        h.waitForPaint(since, [](const EditorHarness::Paint&) { return true; }, 10000);
        h.pump(40);
        return view->grabRenderedFrame();
    };
    const auto at = [](const QImage& image, double x, double y) {
        return image.pixelColor(int(x * (image.width() - 1)), int(y * (image.height() - 1)));
    };
    struct Change {
        double fraction = 0.0; // of the sampled pixels
        int width = 0;         // horizontal extent of the changed pixels
    };
    // Pixels of `a` that differ from `b` inside `region` (frame fractions).
    const auto changed = [](const QImage& a, const QImage& b, const QRectF& region, int threshold) {
        Change result;
        if (a.size() != b.size() || a.isNull()) return result;
        const int x0 = int(region.left() * a.width());
        const int x1 = int(region.right() * a.width());
        const int y0 = int(region.top() * a.height());
        const int y1 = int(region.bottom() * a.height());
        int count = 0;
        int total = 0;
        int minX = a.width();
        int maxX = -1;
        for (int y = y0; y < y1; y += 2) {
            for (int x = x0; x < x1; x += 2) {
                const QColor p = a.pixelColor(x, y);
                const QColor q = b.pixelColor(x, y);
                ++total;
                if (std::abs(p.red() - q.red()) + std::abs(p.green() - q.green()) + std::abs(p.blue() - q.blue()) > threshold) {
                    ++count;
                    minX = std::min(minX, x);
                    maxX = std::max(maxX, x);
                }
            }
        }
        result.fraction = total > 0 ? double(count) / total : 0.0;
        result.width = maxX >= 0 ? maxX - minX : 0;
        return result;
    };
    const auto spread = [](const QColor& c) {
        return std::max({std::abs(c.red() - c.green()), std::abs(c.green() - c.blue()), std::abs(c.red() - c.blue())});
    };
    auto& tracks = Project::instance().getTracks();

    h.scrub(0.5);
    h.pump(100);
    const QImage barsOnly = grab();

    // ---- Text: File > New > Text at the playhead, on a new track above.
    auto* newText = h.window().findChild<QAction*>("newTextAction");
    CHECK(newText != nullptr, "File > New > Text exists");
    if (!newText) return;
    h.scrub(0.0);
    newText->trigger();
    h.pump(120);
    CHECK(tracks.size() == 2 && tracks[1].clips.size() == 1 && tracks[1].clips[0].generator == Generators::kText,
          "New > Text adds a title on a new video track above the footage");
    if (tracks.size() != 2 || tracks[1].clips.empty()) return;
    CHECK(std::abs(tracks[1].clips[0].sourceDuration - 5.0) < 1e-9 && tracks[1].clips[0].name == "Text: Title" &&
              AppState::instance().undoStepNames().value(AppState::instance().undoStepNames().size() - 1) == "Add Text",
          "a 5 s title named after its text, added in one undo step");
    h.scrub(0.5);
    h.pump(100);
    const QImage titled = grab();
    const Change middle = changed(titled, barsOnly, QRectF(0.25, 0.38, 0.5, 0.24), 90);
    const Change corner = changed(titled, barsOnly, QRectF(0.0, 0.0, 0.2, 0.2), 90);
    std::printf("[GENERATORS] title: %.1f%% of the centre changed, %.1f%% of a corner\n", middle.fraction * 100.0,
                corner.fraction * 100.0);
    CHECK(view->underlayCount() == 1, "the title is composited over the track below");
    CHECK(middle.fraction > 0.03 && corner.fraction < 0.01, "the text is drawn in the middle and the footage shows around it");

    // Effect Controls edits the title (one undo step per gesture).
    auto* panel = h.window().findChild<QWidget*>("generatorPanel");
    auto* textEdit = h.window().findChild<QPlainTextEdit*>("generatorText");
    auto* sizeBox = h.window().findChild<QDoubleSpinBox*>("generatorSize");
    CHECK(panel && textEdit && sizeBox && !panel->isHidden() && !textEdit->parentWidget()->isHidden(),
          "Effect Controls shows the title's text settings");
    if (!panel || !textEdit || !sizeBox) return;
    textEdit->setPlainText("Hello Z\nSecond line");
    h.pump(100);
    const ProjectClip* title = &Project::instance().getTracks()[1].clips[0];
    CHECK(title->generatorSettings.value("text").toString() == "Hello Z\nSecond line" && title->name == "Text: Hello Z",
          "typing in Effect Controls changes the title and its name");
    const QImage edited = grab();
    CHECK(changed(edited, titled, QRectF(0.15, 0.25, 0.7, 0.5), 90).fraction > 0.02, "the new text is drawn");
    sizeBox->setValue(200.0);
    h.pump(100);
    const QImage bigger = grab();
    const Change smallWidth = changed(edited, barsOnly, QRectF(0.0, 0.2, 1.0, 0.6), 90);
    const Change bigWidth = changed(bigger, barsOnly, QRectF(0.0, 0.2, 1.0, 0.6), 90);
    std::printf("[GENERATORS] text width at 96 px: %d, at 200 px: %d\n", smallWidth.width, bigWidth.width);
    CHECK(bigWidth.width > smallWidth.width * 1.4, "a larger font size draws larger text");
    h.undo()->trigger();
    h.pump(80);
    title = &Project::instance().getTracks()[1].clips[0];
    CHECK(title->generatorSettings.value("size").toDouble() == 96.0 &&
              title->generatorSettings.value("text").toString() == "Hello Z\nSecond line" && std::abs(sizeBox->value() - 96.0) < 1e-6,
          "undo restores the font size (and the panel shows it)");
    h.undo()->trigger();
    h.pump(80);
    title = &Project::instance().getTracks()[1].clips[0];
    CHECK(title->generatorSettings.value("text").toString() == "Title" && title->name == "Text: Title" &&
              textEdit->toPlainText() == "Title", "undo restores the text and the name");
    h.redoAction()->trigger();
    h.redoAction()->trigger();
    h.pump(80);
    title = &Project::instance().getTracks()[1].clips[0];
    CHECK(title->generatorSettings.value("text").toString() == "Hello Z\nSecond line" &&
              title->generatorSettings.value("size").toDouble() == 200.0, "redo reapplies both edits");

    // The picture itself: transparent around the text.
    const QImage picture = Generators::renderImage(Generators::kText, title->generatorSettings, 0.0, 5.0, QSize(640, 360));
    int opaqueInMiddle = 0;
    for (int y = 120; y < 240; ++y) {
        for (int x = 160; x < 480; ++x) opaqueInMiddle += picture.pixelColor(x, y).alpha() > 128 ? 1 : 0;
    }
    CHECK(picture.pixelColor(5, 5).alpha() == 0 && opaqueInMiddle > 500,
          "a title's picture is transparent away from its text");

    // Saved and reopened: generated clips need no media and load no files.
    const QString saved = dir + "/generators_saved.json";
    h.clearDialogLog();
    CHECK(h.saveProjectTo(saved) && h.openProject(saved), "save and reopen");
    h.pump(120);
    CHECK(Project::instance().getTracks().size() == 2 &&
              Project::instance().getTracks()[1].clips[0].generator == Generators::kText &&
              Project::instance().getTracks()[1].clips[0].generatorSettings.value("size").toDouble() == 200.0,
          "titles are saved with their settings");
    CHECK(!h.dialogLog().join(" ").contains("Missing"), "reopening asks for no media for generated clips");
    h.scrub(0.5);
    h.pump(100);
    CHECK(changed(grab(), bigger, QRectF(0.0, 0.0, 1.0, 1.0), 60).fraction < 0.01, "the reopened title renders the same");

    // ---- Color matte: an opaque matte hides the tracks below.
    QJsonObject red;
    red["color"] = "#FF0000";
    h.scrub(0.5);
    h.addGenerator(Generators::kColor, red);
    h.pump(80);
    h.scrub(1.0);
    h.pump(100);
    const QImage matte = grab();
    const QColor matteColor = at(matte, 0.5, 0.5);
    std::printf("[GENERATORS] matte: (%d, %d, %d), underlays %d\n", matteColor.red(), matteColor.green(), matteColor.blue(),
                view->underlayCount());
    CHECK(Project::instance().getTracks().size() == 3 && Project::instance().getTracks()[2].clips[0].generator == Generators::kColor,
          "the matte goes on a new track (the others are busy at the playhead)");
    CHECK(matteColor.red() > 230 && matteColor.green() < 25 && matteColor.blue() < 25 && view->underlayCount() == 0,
          "an opaque full-frame matte covers the frame and nothing below is rendered");
    CHECK(Project::instance().getTracks()[2].clips[0].name == "Color Matte", "named Color Matte");

    // ---- Bars and counting leader (fresh project, generated clips only).
    CHECK(h.openProject(writeProjectFile(dir + "/generators_bars.json", {track(1)})), "open an empty sequence");
    h.pump(100);
    h.selectTrack(0);
    h.scrub(0.0);
    h.addGenerator(Generators::kBars);
    h.pump(80);
    h.scrub(0.5);
    h.pump(100);
    const QImage bars = grab();
    const QColor grey = at(bars, 0.07, 0.3);
    const QColor blue = at(bars, 0.93, 0.3);
    std::printf("[GENERATORS] bars: first (%d, %d, %d), last (%d, %d, %d)\n", grey.red(), grey.green(), grey.blue(), blue.red(),
                blue.green(), blue.blue());
    CHECK(std::abs(grey.red() - 191) < 20 && std::abs(grey.green() - 191) < 20 && std::abs(grey.blue() - 191) < 20 &&
              blue.red() < 25 && blue.green() < 25 && std::abs(blue.blue() - 191) < 20,
          "bars: 75% grey first, 75% blue last");
    CHECK(Project::instance().getTracks()[0].clips.size() == 1 && Project::instance().getTracks()[0].clips[0].generator == Generators::kBars,
          "bars go on the selected empty track");
    h.addGenerator(Generators::kCountdown);
    h.pump(80);
    const ProjectClip* leader = nullptr;
    for (const auto& t : Project::instance().getTracks()) {
        for (const auto& c : t.clips) {
            if (c.generator == Generators::kCountdown) leader = &c;
        }
    }
    CHECK(leader && std::abs(leader->sourceDuration - 7.0) < 1e-9, "the counting leader runs 8 to 2 (7 s)");
    if (leader) {
        const double start = leader->timelineStart;
        h.scrub(start + 0.25);
        h.pump(80);
        const QImage early = grab();
        h.scrub(start + 0.75);
        h.pump(80);
        const QImage late = grab();
        h.scrub(start + 1.25);
        h.pump(80);
        const QImage nextSecond = grab();
        const double sweep = changed(late, early, QRectF(0.0, 0.0, 1.0, 1.0), 40).fraction;
        const double digit = changed(nextSecond, early, QRectF(0.35, 0.25, 0.3, 0.5), 40).fraction;
        std::printf("[GENERATORS] leader: wipe changed %.1f%%, next digit changed %.1f%% of the centre\n", sweep * 100.0, digit * 100.0);
        CHECK(sweep > 0.1 && digit > 0.05, "the leader's wipe sweeps and its number counts down");
    }

    // ---- Adjustment layer: its effects change every track below.
    v1 = track(1);
    v1.clips.push_back(clip(media.tone, "bars", 0.0, 4.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/generators_adjust.json", {v1})), "open");
    h.pump(150);
    h.scrub(1.0);
    h.pump(100);
    const QImage colourful = grab();
    h.scrub(0.5);
    h.addGenerator(Generators::kAdjustment);
    h.pump(80);
    h.scrub(1.0);
    h.pump(80);
    h.applyEffect("black_white");
    h.pump(120);
    const ProjectClip& adjustment = Project::instance().getTracks()[1].clips[0];
    CHECK(adjustment.generator == Generators::kAdjustment && !adjustment.effects.empty() &&
              adjustment.effects.back().pluginId == "black_white", "Black & White is applied to the adjustment layer");
    const QImage grey1 = grab();
    int colourfulSamples = 0;
    int greySamples = 0;
    for (double y = 0.1; y < 0.95; y += 0.2) {
        for (double x = 0.05; x < 1.0; x += 0.1) {
            if (spread(at(colourful, x, y)) > 60) {
                ++colourfulSamples;
                if (spread(at(grey1, x, y)) <= 14) ++greySamples;
            }
        }
    }
    std::printf("[GENERATORS] adjustment layer: %d of %d colourful samples turned grey\n", greySamples, colourfulSamples);
    CHECK(colourfulSamples > 5 && greySamples == colourfulSamples, "an adjustment layer's effect changes the track below");
    // At 0% opacity the adjustment does nothing.
    auto* opacity = h.window().findChild<QDoubleSpinBox*>("motion_opacity");
    if (opacity) {
        opacity->setValue(0.0);
        h.pump(100);
        const QImage off = grab();
        int stillColourful = 0;
        for (double y = 0.1; y < 0.95; y += 0.2) {
            for (double x = 0.05; x < 1.0; x += 0.1) {
                if (spread(at(colourful, x, y)) > 60 && spread(at(off, x, y)) > 40) ++stillColourful;
            }
        }
        CHECK(stillColourful == colourfulSamples, "an adjustment layer at 0% opacity leaves the picture unchanged");
    }

    // ---- Apply Default Video Transition: a Cross Dissolve at the nearest edit.
    v1 = track(1);
    v1.clips.push_back(clip(media.tone, "left", 0.0, 2.0, 0.0));
    v1.clips.push_back(clip(media.flash, "right", 0.0, 2.0, 2.0));
    CHECK(h.openProject(writeProjectFile(dir + "/generators_transition.json", {v1})), "open");
    h.pump(120);
    h.selectTrack(0);
    h.scrub(1.6);
    auto* defaultTransition = h.window().findChild<QAction*>("defaultTransitionAction");
    CHECK(defaultTransition != nullptr, "Sequence > Apply Default Video Transition exists");
    if (defaultTransition) defaultTransition->trigger();
    h.pump(80);
    const auto& transitions = Project::instance().getTracks()[0].transitions;
    CHECK(transitions.size() == 1 && transitions[0].pluginId == "cross_dissolve" && std::abs(transitions[0].cutTime - 2.0) < 1e-6,
          "a Cross Dissolve is added at the edit point nearest the playhead");
    CHECK(AppState::instance().undoStepNames().value(AppState::instance().undoStepNames().size() - 1) == "Apply Cross Dissolve",
          "named Apply Cross Dissolve in History");
    h.undo()->trigger();
    h.pump(60);
    CHECK(Project::instance().getTracks()[0].transitions.empty(), "undo removes it");

    // ---- Export: a title over a matte, rendered by the real export dialog.
    {
        TimelineTrack base = track(1);
        TimelineTrack over = track(2);
        ProjectClip matteClip;
        matteClip.id = "gen_matte";
        matteClip.mediaId = matteClip.id;
        matteClip.name = "Color Matte";
        matteClip.generator = Generators::kColor;
        matteClip.generatorSettings = red;
        matteClip.sourceDuration = 1.0;
        ProjectClip titleClip = matteClip;
        titleClip.id = "gen_title";
        titleClip.mediaId = titleClip.id;
        titleClip.generator = Generators::kText;
        titleClip.generatorSettings = Generators::defaultSettings(Generators::kText);
        titleClip.generatorSettings["color"] = "#00FF00";
        titleClip.generatorSettings["shadow"] = false;
        titleClip.generatorSettings["size"] = 300;
        titleClip.generatorSettings["text"] = "ZZZZ";
        base.clips.push_back(matteClip);
        over.clips.push_back(titleClip);
        CHECK(h.openProject(writeProjectFile(dir + "/generators_export.json", {base, over})), "open generated-only project");
        h.pump(100);
        h.scrub(0.0);
        h.setMarks(-1.0, -1.0);
        const QString outDir = dir + "/exports";
        QDir().mkpath(outDir);
        ExportRequest request;
        request.encoder = ExportEncoder::X264;
        request.audio = false;
        request.output = outDir + "/generated.mp4";
        runExport(h, request);
        CHECK(QFileInfo::exists(request.output), "export of generated clips written");
        int frames = -1;
        int width = 0;
        for (const auto& value : ffprobe(request.output).value("streams").toArray()) {
            const QJsonObject stream = value.toObject();
            if (stream.value("codec_type").toString() == "video") {
                frames = stream.value("nb_read_frames").toString().toInt();
                width = stream.value("width").toInt();
            }
        }
        VideoDecoder decoder;
        DecodedVideoFrame frame;
        bool redCorner = false;
        bool greenText = false;
        if (decoder.openFile(request.output.toStdString(), false, false) && decoder.decodeFrameAt(0.5, frame) &&
            !frame.rgbData.empty()) {
            const auto pixel = [&](double x, double y) {
                const int px = int(x * (frame.width - 1));
                const int py = int(y * (frame.height - 1));
                const size_t i = (size_t(py) * frame.width + px) * 3;
                return QColor(frame.rgbData[i], frame.rgbData[i + 1], frame.rgbData[i + 2]);
            };
            const QColor cornerColor = pixel(0.03, 0.05);
            redCorner = cornerColor.red() > 200 && cornerColor.green() < 50 && cornerColor.blue() < 50;
            for (double x = 0.3; x < 0.7 && !greenText; x += 0.005) {
                const QColor c = pixel(x, 0.5);
                greenText = c.green() > 200 && c.red() < 60;
            }
            std::printf("[GENERATORS] export: %d frames, %d px wide, corner (%d, %d, %d), green text %s\n", frames, width,
                        cornerColor.red(), cornerColor.green(), cornerColor.blue(), greenText ? "found" : "missing");
        }
        CHECK(frames == 30 && width == 1920, "1 s at the default 1920x1080, 30 fps sequence");
        CHECK(redCorner && greenText, "the export shows the title over the matte");
    }

    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        v1 = track(1);
        v1.clips.push_back(clip(media.tone, "footage", 0.0, 4.0, 0.0));
        CHECK(h.openProject(writeProjectFile(dir + "/generators_shot.json", {v1})), "open");
        h.pump(150);
        h.scrub(0.0);
        QJsonObject lower;
        lower["text"] = "Project Z\nTitles, mattes and adjustment layers";
        lower["size"] = 64;
        lower["align"] = "left";
        lower["x"] = 0.32;
        lower["y"] = 0.8;
        lower["background"] = true;
        lower["backgroundOpacity"] = 0.55;
        h.addGenerator(Generators::kText, lower);
        h.pump(100);
        h.scrub(1.0);
        h.pump(150);
        grab().save(shots + "/title_lower_third.png");
        if (auto* dock = h.window().findChild<QDockWidget*>("panelEffectControls")) {
            dock->show();
            dock->raise();
            h.pump(150);
            dock->grab().save(shots + "/title_effect_controls.png");
        }
    }
    h.markSaved();
    pass("Generated clips: titles, mattes, bars, leader, adjustment layers, default transition; saved and exported");
}

// Project panel, Source Monitor, Insert / Overwrite and drags from the bin.
static void testSourceMonitor(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    TimelineTrack a1 = track(2, TimelineTrackType::Audio);
    ProjectClip toneVideo = clip(media.tone, "tone", 0.0, 3.0, 0.0);
    ProjectClip toneAudio = toneVideo;
    toneAudio.id = "tone_a";
    toneVideo.linkId = toneAudio.linkId = "LT";
    v1.clips.push_back(toneVideo);
    a1.clips.push_back(toneAudio);
    // A project whose media list also holds a file no clip uses.
    Project::instance().clear();
    Project::instance().getTracks() = {v1, a1};
    MediaItem flashItem;
    flashItem.id = "m_flash";
    flashItem.name = "flash";
    flashItem.filePath = QFileInfo(media.flash).absoluteFilePath().toStdString();
    Project::instance().media().push_back(flashItem);
    Project::instance().save((dir + "/source.json").toStdString());
    Project::instance().clear();
    CHECK(h.openProject(dir + "/source.json"), "open");
    h.pump(150);
    auto& tracks = Project::instance().getTracks();
    const MediaItem* tone = Project::instance().findMedia("m_tone");
    if (tone) {
        std::printf("[SOURCE] media %d, tone %.2f s %dx%d audio %d, panel rows %d\n", int(Project::instance().media().size()),
                    tone->duration, tone->width, tone->height, int(tone->hasAudio), h.mediaPool() ? h.mediaPool()->count() : -1);
    }
    CHECK(Project::instance().media().size() == 2 && tone && tone->duration > 5.9 && tone->width == 640 && tone->hasAudio &&
              h.mediaPool() && h.mediaPool()->count() == 2,
          "the Project panel lists every media item, the sequence's with its length, size and audio");
    CHECK(!h.projectModified(), "filling in what the decoders know about the media is not an edit");

    // ---- Source Monitor: open, scrub, mark.
    SourceMonitor* monitor = h.sourceMonitor();
    CHECK(monitor != nullptr, "the Source Monitor exists");
    if (!monitor) return;
    h.openInSourceMonitor("m_flash");
    h.pump(80);
    CHECK(monitor->hasMedia() && monitor->mediaId() == "m_flash" && std::abs(monitor->duration() - 6.0) < 0.1 &&
              std::abs(monitor->fps() - 30.0) < 0.01, "a media item no clip uses opens in the Source Monitor");
    const auto meanBrightness = [](const QImage& image) {
        if (image.isNull()) return -1.0;
        double sum = 0.0;
        int count = 0;
        for (int y = 0; y < image.height(); y += 7) {
            for (int x = 0; x < image.width(); x += 7) {
                const QColor c = image.pixelColor(x, y);
                sum += (c.red() + c.green() + c.blue()) / 3.0;
                ++count;
            }
        }
        return count > 0 ? sum / count : -1.0;
    };
    monitor->setPosition(2.05);
    h.pump(40);
    const double flashLevel = meanBrightness(monitor->currentImage());
    monitor->setPosition(1.0);
    h.pump(40);
    const double darkLevel = meanBrightness(monitor->currentImage());
    std::printf("[SOURCE] monitor brightness at 2.05 s: %.0f, at 1.0 s: %.0f\n", flashLevel, darkLevel);
    CHECK(flashLevel > 200.0 && darkLevel >= 0.0 && darkLevel < 30.0, "the monitor shows the frame at its playhead");
    h.keyPress(monitor, Qt::Key_I);
    CHECK(std::abs(monitor->markIn() - 1.0) < 1e-6, "I marks the source In point while the monitor has focus");
    monitor->setPosition(2.5 - 1.0 / 30.0);
    h.keyPress(monitor, Qt::Key_O);
    CHECK(std::abs(monitor->markOut() - 2.5) < 1e-6, "O marks the end of the frame under the playhead as Out");
    monitor->setMarkIn(1.5);
    const MediaItem* flash = Project::instance().findMedia("m_flash");
    CHECK(flash && std::abs(flash->markIn - 1.5) < 1e-6 && std::abs(flash->markOut - 2.5) < 1e-6 &&
              std::abs(monitor->rangeEnd() - monitor->rangeStart() - 1.0) < 1e-6,
          "the marks are kept with the media item");

    // ---- Overwrite at the playhead (1.0 s) on V1.
    auto* overwriteButton = monitor->findChild<QToolButton*>("sourceOverwrite");
    auto* insertButton = monitor->findChild<QToolButton*>("sourceInsert");
    CHECK(overwriteButton && insertButton, "Insert and Overwrite buttons");
    if (!overwriteButton || !insertButton) return;
    h.selectTrack(0);
    h.scrub(1.0);
    overwriteButton->click();
    h.pump(100);
    const auto clipAt = [&](int trackIndex, double time) -> const ProjectClip* {
        for (const auto& c : Project::instance().getTracks()[static_cast<size_t>(trackIndex)].clips) {
            if (time >= c.timelineStart - 1e-6 && time < c.timelineStart + c.sourceDuration - 1e-6) return &c;
        }
        return nullptr;
    };
    const ProjectClip* placedVideo = clipAt(0, 1.0);
    const ProjectClip* placedAudio = clipAt(1, 1.0);
    const ProjectClip* tailVideo = clipAt(0, 2.0);
    CHECK(tracks[0].clips.size() == 3 && placedVideo && placedVideo->mediaId == "m_flash" &&
              std::abs(placedVideo->sourceStart - 1.5) < 1e-6 && std::abs(placedVideo->sourceDuration - 1.0) < 1e-6,
          "Overwrite puts the source In to Out at the playhead");
    CHECK(placedAudio && placedAudio->mediaId == "m_flash" && !placedVideo->linkId.empty() &&
              placedAudio->linkId == placedVideo->linkId, "with its audio, linked, on the audio track");
    CHECK(tailVideo && tailVideo->mediaId == "m_tone" && std::abs(tailVideo->sourceStart - 2.0) < 1e-6 &&
              std::abs(Project::instance().getDuration() - 3.0) < 1e-6, "the rest of the sequence stays where it was");
    CHECK(std::abs(h.playhead() - 2.0) < 1e-6, "the playhead moves to the end of the new clip");
    CHECK(AppState::instance().undoStepNames().value(AppState::instance().undoStepNames().size() - 1) == "Overwrite flash",
          "one undo step, named after the media");
    GLWidget* view = h.gl();
    h.scrub(1.55);
    h.pump(120);
    view->update();
    h.pump(120);
    const double sequenceFlash = meanBrightness(view->grabRenderedFrame());
    std::printf("[SOURCE] sequence brightness at 1.55 s after Overwrite: %.0f\n", sequenceFlash);
    CHECK(sequenceFlash > 200.0, "the sequence plays the source range there");
    h.undo()->trigger();
    h.pump(80);
    CHECK(tracks[0].clips.size() == 1 && tracks[1].clips.size() == 1, "undo removes the overwrite");

    // ---- Insert at 1.0 s: later material moves right.
    h.scrub(1.0);
    insertButton->click();
    h.pump(100);
    const ProjectClip* inserted = clipAt(0, 1.0);
    const ProjectClip* movedTail = clipAt(0, 3.5);
    const ProjectClip* movedAudio = clipAt(1, 3.5);
    CHECK(inserted && inserted->mediaId == "m_flash" && movedTail && movedTail->mediaId == "m_tone" &&
              std::abs(movedTail->timelineStart - 2.0) < 1e-6 && std::abs(movedTail->sourceStart - 1.0) < 1e-6 &&
              std::abs(Project::instance().getDuration() - 4.0) < 1e-6, "Insert cuts the clip at the playhead and moves its rest right");
    CHECK(movedAudio && movedAudio->mediaId == "m_tone" && std::abs(movedAudio->timelineStart - 2.0) < 1e-6,
          "the linked audio moves with it");
    h.undo()->trigger();
    h.pump(80);

    // ---- Drag from the Project panel to the timeline (after the clip).
    {
        QMimeData mime;
        mime.setData(MediaPool::kMediaMime, QByteArray("m_flash"));
        const QPoint at(h.timeX(3.5), h.clipBodyY(0, tracks[0].clips[0]));
        Timeline* tl = h.timeline();
        QDragEnterEvent enter(at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(tl, &enter);
        QDropEvent drop(QPointF(at), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(tl, &drop);
        h.pump(100);
    }
    const ProjectClip* dropped = clipAt(0, 3.6);
    CHECK(dropped && dropped->mediaId == "m_flash" && std::abs(dropped->sourceStart - 1.5) < 1e-6 &&
              std::abs(dropped->timelineStart - 3.5) < 0.05 && clipAt(1, 3.6), "dragging media from the bin places its In to Out there");

    // ---- Saved and reopened: the media list and its marks.
    const QString saved = dir + "/source_saved.json";
    CHECK(h.saveProjectTo(saved) && h.openProject(saved), "save and reopen");
    h.pump(100);
    flash = Project::instance().findMedia("m_flash");
    CHECK(Project::instance().media().size() == 2 && flash && std::abs(flash->markIn - 1.5) < 1e-6 &&
              std::abs(flash->markOut - 2.5) < 1e-6 && std::abs(flash->duration - 6.0) < 0.1,
          "media, metadata and source marks are saved");

    // ---- Remove Unused: the bin keeps only what the sequence uses.
    for (const auto& t : Project::instance().getTracks()) {
        std::set<std::string> doomed;
        for (const auto& c : t.clips) {
            if (c.mediaId == "m_flash") doomed.insert(c.id);
        }
        if (!doomed.empty()) TimelineEdit::deleteClips(Project::instance().getTracks(), doomed);
    }
    h.openInSourceMonitor("m_flash");
    h.pump(40);
    h.mediaPool()->removeUnusedRequested();
    h.pump(60);
    CHECK(Project::instance().media().size() == 1 && Project::instance().media()[0].id == "m_tone" && !monitor->hasMedia() &&
              h.mediaPool()->count() == 1, "Remove Unused drops media no clip uses (and clears the monitor)");
    h.undo()->trigger();
    h.pump(60);
    CHECK(Project::instance().media().size() == 2, "undo brings it back");

    // ---- Match Frame (F): the clip under the playhead, at the same frame.
    h.scrub(1.25);
    h.pump(40);
    h.editCommand("match_frame");
    h.pump(60);
    CHECK(monitor->mediaId() == "m_tone" && std::abs(monitor->position() - 1.25) < 0.02 && std::abs(monitor->markIn()) < 1e-6 &&
              std::abs(monitor->markOut() - 3.0) < 1e-6, "Match Frame opens the clip's media at the same frame with its In and Out");

    // ---- Source playback with sound (the tone media plays 440 Hz).
    monitor->setPosition(1.0);
    AudioEngine::instance().setOutputCapture(96000);
    monitor->togglePlayback();
    h.pump(900);
    const bool withSound = monitor->playingWithSound() && AudioEngine::instance().isPlaying();
    const double audioClock = AudioEngine::instance().getPlayheadTime();
    const double pictureTime = monitor->position();
    monitor->togglePlayback();
    h.pump(100);
    float peak = 0.0f;
    for (float sample : AudioEngine::instance().takeOutputCapture()) peak = std::max(peak, std::abs(sample));
    AudioEngine::instance().setOutputCapture(0);
    std::printf("[SOURCE] source playback: sound %d, peak %.2f, picture %.3f s, audio %.3f s\n", int(withSound), peak, pictureTime,
                audioClock);
    CHECK(withSound && peak > 0.03, "the Source Monitor plays the media's sound");
    CHECK(pictureTime > 1.3 && std::abs(pictureTime - audioClock) < 0.1, "the picture follows the sound");
    CHECK(!AudioEngine::instance().isPlaying() && !monitor->isPlaying(), "pausing the source stops its sound");

    // ---- Video Options: Fill Frame / Set to Frame Size for a 4:3 clip.
    const QString narrow = dir + "/composite_43.mp4";
    if (!QFileInfo::exists(narrow)) {
        ffmpeg({"-y", "-f", "lavfi", "-i", "testsrc2=s=480x360:r=30:d=2", "-c:v", "libx264", "-preset", "veryfast",
                "-pix_fmt", "yuv420p", narrow});
    }
    {
        TimelineTrack base = track(1);
        TimelineTrack top = track(2);
        base.clips.push_back(clip(media.tone, "wide", 0.0, 3.0, 0.0));
        top.clips.push_back(clip(narrow, "narrow", 0.0, 2.0, 0.0));
        CHECK(h.openProject(writeProjectFile(dir + "/fill.json", {base, top})), "open");
        h.pump(120);
        h.selectClip(1, 0);
        h.scrub(0.5);
        h.editCommand("fill_frame");
        h.pump(60);
        const double filled = Project::instance().getTracks()[1].clips[0].transform.values[ClipTransform::Scale];
        std::printf("[SOURCE] fill frame scale %.2f%% (expect 133.33)\n", filled);
        CHECK(std::abs(filled - 100.0 * (16.0 / 9.0) / (4.0 / 3.0)) < 0.5, "Fill Frame scales a 4:3 clip to cover the 16:9 frame");
        h.editCommand("fit_frame");
        h.pump(40);
        CHECK(std::abs(Project::instance().getTracks()[1].clips[0].transform.values[ClipTransform::Scale] - 100.0) < 1e-6,
              "Set to Frame Size fits it again (100%)");
    }

    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        h.openInSourceMonitor("m_tone");
        monitor->setMarkIn(1.0);
        monitor->setMarkOut(4.0);
        monitor->setPosition(2.0);
        h.pump(150);
        if (auto* dock = h.window().findChild<QDockWidget*>("panelSourceMonitor")) {
            dock->show();
            dock->raise();
            dock->resize(460, 360);
            h.pump(200);
            dock->grab().save(shots + "/source_monitor.png");
        }
        h.mediaPool()->grab().save(shots + "/project_panel.png");
    }
    h.markSaved();
    pass("Project panel, Source Monitor, Insert, Overwrite and drags from the bin");
}

// Direct manipulation: the clip's box in the Program Monitor.
static void testDirectManipulation(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    v1.clips.push_back(clip(media.tone, "tone", 0.0, 3.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/direct.json", {v1})), "open");
    h.pump(150);
    if (auto* dock = h.window().findChild<QDockWidget*>("panelEffectControls")) {
        dock->show();
        dock->raise();
    }
    h.selectClip(0, 0);
    h.scrub(1.0);
    h.pump(150);
    TransformOverlay* overlay = h.transformOverlay();
    CHECK(overlay && overlay->isActive() && overlay->isVisible(),
          "the selected clip's box shows in the Program Monitor while Effect Controls is open");
    if (!overlay || !overlay->isActive()) return;
    const int w = overlay->width();
    const int hgt = overlay->height();
    const auto dist = [](const QPointF& a, const QPointF& b) { return std::hypot(a.x() - b.x(), a.y() - b.y()); };
    CHECK(dist(overlay->pictureToScreen(0, 0), QPointF(0, 0)) < 1.5 && dist(overlay->pictureToScreen(1, 1), QPointF(w, hgt)) < 1.5,
          "an untransformed clip's box is the whole frame");
    const auto value = [](ClipTransform::Property p) { return Project::instance().getTracks()[0].clips[0].transform.values[p]; };
    const auto& names = [] { return AppState::instance().undoStepNames(); };
    const int stepsBefore = static_cast<int>(names().size());

    // Move: a quarter of the width right, an eighth of the height down
    // (grabbed away from the anchor point in the middle).
    const QPoint grabAt(int(w * 0.35), int(hgt * 0.6));
    h.drag(overlay, grabAt, grabAt + QPoint(w / 4, hgt / 8));
    h.pump(80);
    std::printf("[DIRECT] moved to (%.3f, %.3f)\n", value(ClipTransform::PositionX), value(ClipTransform::PositionY));
    CHECK(std::abs(value(ClipTransform::PositionX) - 0.75) < 0.01 && std::abs(value(ClipTransform::PositionY) - 0.625) < 0.01,
          "dragging inside the box moves the clip");
    CHECK(static_cast<int>(names().size()) == stepsBefore + 1 && names().value(names().size() - 1) == "Move clip",
          "one undo step per drag");
    h.gl()->update();
    h.pump(120);
    const QImage moved = h.gl()->grabRenderedFrame();
    const QColor left = moved.pixelColor(int(moved.width() * 0.1), moved.height() / 2);
    CHECK((left.red() + left.green() + left.blue()) / 3 < 20, "the preview shows the clip moved (nothing at the left)");

    // Scale: the bottom-right handle half way to the anchor point.
    QPointF anchor = overlay->anchorScreenPoint();
    const QPointF corner = overlay->pictureToScreen(1, 1);
    h.drag(overlay, corner.toPoint(), (anchor + (corner - anchor) * 0.5).toPoint());
    h.pump(80);
    std::printf("[DIRECT] scale %.1f%%\n", value(ClipTransform::Scale));
    CHECK(std::abs(value(ClipTransform::Scale) - 50.0) < 2.0, "dragging a corner handle scales about the anchor point");

    // Rotate: the round handle a quarter turn clockwise about the anchor.
    anchor = overlay->anchorScreenPoint();
    const QPointF handle = overlay->rotationHandlePoint();
    const QPointF arm = handle - anchor;
    h.drag(overlay, handle.toPoint(), (anchor + QPointF(-arm.y(), arm.x())).toPoint());
    h.pump(80);
    std::printf("[DIRECT] rotation %.1f deg\n", value(ClipTransform::Rotation));
    CHECK(std::abs(value(ClipTransform::Rotation) - 90.0) < 2.0, "the rotation handle turns the clip");

    // Anchor point to the picture's top-left corner: the picture stays put.
    const QPointF farCorner = overlay->pictureToScreen(1, 1);
    h.drag(overlay, overlay->anchorScreenPoint().toPoint(), overlay->pictureToScreen(0, 0).toPoint());
    h.pump(80);
    std::printf("[DIRECT] anchor (%.3f, %.3f), corner moved %.2f px\n", value(ClipTransform::AnchorX), value(ClipTransform::AnchorY),
                dist(overlay->pictureToScreen(1, 1), farCorner));
    CHECK(std::abs(value(ClipTransform::AnchorX)) < 0.03 && std::abs(value(ClipTransform::AnchorY)) < 0.03 &&
              dist(overlay->pictureToScreen(1, 1), farCorner) < 2.0, "moving the anchor point keeps the picture where it is");

    // A press away from the box reaches the preview: nothing changes.
    const auto snapshot = Project::instance().getTracks()[0].clips[0].transform.values;
    h.click(overlay, QPoint(3, 3));
    h.pump(40);
    CHECK(Project::instance().getTracks()[0].clips[0].transform.values == snapshot, "a press away from the box goes to the preview");

    // With the stopwatch on, a drag keys the playhead (and only what moved).
    if (auto* stopwatch = h.window().findChild<QToolButton*>("motionStopwatch_positionX")) stopwatch->click();
    h.pump(40);
    h.scrub(2.0);
    h.pump(80);
    const QPointF inside = overlay->pictureToScreen(0.5, 0.5);
    h.drag(overlay, inside.toPoint(), (inside + QPointF(-w / 10.0, 0)).toPoint());
    h.pump(80);
    const ClipTransform& keyed = Project::instance().getTracks()[0].clips[0].transform;
    CHECK(keyed.curves[ClipTransform::PositionX].getKeyframes().size() == 2 && !keyed.animated(ClipTransform::Rotation),
          "with the stopwatch on, a drag adds a keyframe at the playhead");

    while (static_cast<int>(names().size()) > stepsBefore) {
        h.undo()->trigger();
        h.pump(20);
    }
    h.pump(60);
    CHECK(Project::instance().getTracks()[0].clips[0].transform.isDefault(), "undo restores Motion drag by drag");

    // The toggle in Effect Controls hides the box.
    auto* toggle = h.window().findChild<QToolButton*>("motionDirectManipulation");
    CHECK(toggle && toggle->isChecked(), "the box toggle is in the Motion header");
    if (toggle) {
        toggle->click();
        h.pump(40);
        CHECK(!overlay->isActive(), "the toggle hides the box");
        toggle->click();
        h.pump(40);
        CHECK(overlay->isActive(), "and shows it again");
    }

    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        auto* scale = h.window().findChild<QDoubleSpinBox*>("motion_scale");
        auto* rotation = h.window().findChild<QDoubleSpinBox*>("motion_rotation");
        auto* positionX = h.window().findChild<QDoubleSpinBox*>("motion_positionX");
        if (scale && rotation && positionX) {
            scale->setValue(62.0);
            rotation->setValue(-12.0);
            positionX->setValue(640 * 0.58);
            h.pump(200);
            h.gl()->parentWidget()->grab().save(shots + "/direct_manipulation.png");
        }
    }
    h.markSaved();
    pass("Direct manipulation: move, scale, rotate and anchor point in the Program Monitor");
}

// Lumetri Scopes: waveform, parade, vectorscope and histogram of the output.
static void testScopes(EditorHarness& h, const QString& dir) {
    CHECK(h.openProject(writeProjectFile(dir + "/scopes.json", {track(1)})), "open an empty sequence");
    h.pump(100);
    if (auto* dock = h.window().findChild<QDockWidget*>("panelScopes")) {
        dock->show();
        dock->raise();
    }
    ScopesPanel* scopes = h.scopesPanel();
    CHECK(scopes != nullptr, "the Lumetri Scopes panel exists");
    if (!scopes) return;
    h.selectTrack(0);
    h.scrub(0.0);
    QJsonObject red;
    red["color"] = "#FF0000";
    h.addGenerator(Generators::kColor, red);
    h.scrub(1.0);
    h.pump(120);
    h.gl()->update();
    h.pump(120);
    h.refreshScopes();
    const ScopesPanel::Stats redStats = scopes->stats();
    const QPointF redChroma = ScopesPanel::chromaOf(1.0, 0.0, 0.0);
    const double redHue = std::atan2(redChroma.y(), redChroma.x()) * 180.0 / 3.14159265358979323846;
    std::printf("[SCOPES] red matte: %d px, luma %.3f, hue %.1f (expect %.1f), R bin 255: %d\n", redStats.pixels, redStats.lumaMean,
                redStats.hueDegrees, redHue, redStats.red[255]);
    CHECK(redStats.pixels > 1000 && std::abs(redStats.lumaMean - 0.2126) < 0.02, "the waveform measures pure red at 21% luma");
    CHECK(std::abs(redStats.hueDegrees - redHue) < 3.0 && redStats.chromaMean > 0.45, "the vectorscope puts it on the red axis");
    CHECK(redStats.red[255] > redStats.pixels * 0.95 && redStats.green[0] > redStats.pixels * 0.95, "the histogram: red full, green empty");

    // A mid-grey matte: no chroma, 50% luma.
    auto* color = h.window().findChild<QToolButton*>("generatorMatteColor");
    (void)color;
    Project::instance().getTracks()[0].clips[0].generatorSettings["color"] = "#808080";
    h.scrub(1.0);
    h.pump(120);
    h.gl()->update();
    h.pump(120);
    h.refreshScopes();
    const ScopesPanel::Stats grey = scopes->stats();
    std::printf("[SCOPES] grey matte: luma %.3f, chroma %.4f\n", grey.lumaMean, grey.chromaMean);
    CHECK(std::abs(grey.lumaMean - 128.0 / 255.0) < 0.02 && grey.chromaMean < 0.01, "grey has no chroma and 50% luma");

    // Bars: every mode draws a trace.
    Project::instance().getTracks()[0].clips[0].generator = Generators::kBars;
    h.scrub(1.0);
    h.pump(120);
    h.gl()->update();
    h.pump(120);
    h.refreshScopes();
    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    QImage sheet(820, 620, QImage::Format_RGB32);
    sheet.fill(QColor(30, 30, 34));
    QPainter sheetPainter(&sheet);
    for (int mode = 0; mode < ScopesPanel::ModeCount; ++mode) {
        scopes->setMode(static_cast<ScopesPanel::Mode>(mode));
        h.pump(30);
        const QImage drawn = scopes->render(QSize(400, 300));
        // The trace: what differs from the same scope with no picture.
        ScopesPanel empty;
        empty.setMode(static_cast<ScopesPanel::Mode>(mode));
        const QImage graticule = empty.render(QSize(400, 300));
        int lit = 0;
        for (int y = 0; y < drawn.height(); ++y) {
            for (int x = 0; x < drawn.width(); ++x) {
                const QColor a = drawn.pixelColor(x, y);
                const QColor b = graticule.pixelColor(x, y);
                lit += std::abs(a.red() - b.red()) + std::abs(a.green() - b.green()) + std::abs(a.blue() - b.blue()) > 60 ? 1 : 0;
            }
        }
        std::printf("[SCOPES] mode %d: %d trace samples\n", mode, lit);
        CHECK(lit > 50, "each scope draws the bars");
        sheetPainter.drawImage(QPoint(10 + (mode % 2) * 405, 10 + (mode / 2) * 305), drawn);
    }
    sheetPainter.end();
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        sheet.save(shots + "/lumetri_scopes.png");
    }
    scopes->setMode(ScopesPanel::Waveform);
    h.markSaved();
    pass("Lumetri Scopes: waveform, RGB parade, vectorscope and histogram measure the output");
}

// Opt-in (Z_EDITOR_TESTS=layersbench): playback of stacked 1080p layers.
// Reports paints per second and UI-thread stalls for footage alone, a title
// over footage (the background decoder serves the footage) and footage over
// footage (the lower layer decodes on the UI thread).
static void benchmarkLayerPlayback(EditorHarness& h, const QString& dir) {
    const QString hd = dir + "/layers_1080p.mp4";
    if (!QFileInfo::exists(hd)) {
        ffmpeg({"-y", "-f", "lavfi", "-i", "testsrc2=s=1920x1080:r=30:d=8", "-c:v", "libx264", "-preset", "veryfast", "-g", "30",
                "-pix_fmt", "yuv420p", hd}, nullptr, 300000);
    }
    struct Scenario {
        const char* name;
        int layers; // 1 footage, 2 title over footage, 3 footage over footage
    };
    for (const Scenario& s : {Scenario{"footage only", 1}, Scenario{"title over footage", 2}, Scenario{"footage over footage", 3}}) {
        TimelineTrack v1 = track(1);
        TimelineTrack v2 = track(2);
        v1.clips.push_back(clip(hd, "base", 0.0, 7.0, 0.0));
        if (s.layers == 3) {
            ProjectClip top = clip(hd, "top", 1.0, 6.0, 0.0);
            top.mediaId = "m_layers_top"; // its own decoder, as a second file would have
            top.transform.values[ClipTransform::Scale] = 50.0;
            v2.clips.push_back(top);
        }
        if (s.layers == 2) {
            ProjectClip title;
            title.id = "gen_title";
            title.mediaId = title.id;
            title.name = "Title";
            title.generator = Generators::kText;
            title.generatorSettings = Generators::defaultSettings(Generators::kText);
            title.sourceDuration = 7.0;
            v2.clips.push_back(title);
        }
        CHECK(h.openProject(writeProjectFile(dir + "/layers.json", s.layers == 1 ? std::vector<TimelineTrack>{v1}
                                                                                   : std::vector<TimelineTrack>{v1, v2})),
              "open layer benchmark");
        h.pump(300);
        h.scrub(0.0);
        h.pump(300);
        h.clearPaints();
        h.startHeartbeat();
        QElapsedTimer timer;
        timer.start();
        h.togglePlayback();
        h.pump(4000);
        h.togglePlayback();
        const double seconds = timer.elapsed() / 1000.0;
        h.stopHeartbeat();
        auto gaps = h.heartbeatGapsMs();
        std::sort(gaps.begin(), gaps.end());
        const double p95 = gaps.empty() ? 0.0 : gaps[size_t((gaps.size() - 1) * 0.95)];
        const double worst = gaps.empty() ? 0.0 : gaps.back();
        std::printf("[LAYERS] %-22s %.1f paints/s, UI stalls p95 %.1f ms, worst %.1f ms\n", s.name, h.paints().size() / seconds, p95, worst);
    }
    h.markSaved();
}

// Scene Edit Detection: hard cuts found in flattened footage.
static void testSceneDetection(EditorHarness& h, const QString& dir, const Media& media) {
    const QString shots = dir + "/shots.mp4";
    if (!QFileInfo::exists(shots)) {
        ffmpeg({"-y", "-f", "lavfi", "-i", "testsrc2=s=640x360:r=30:d=1", "-f", "lavfi", "-i", "color=c=0x7a1f3d:s=640x360:r=30:d=1",
                "-f", "lavfi", "-i", "smptebars=s=640x360:r=30:d=1", "-filter_complex", "[0:v][1:v][2:v]concat=n=3:v=1:a=0",
                "-c:v", "libx264", "-preset", "veryfast", "-g", "15", "-pix_fmt", "yuv420p", shots});
    }
    const std::string path = QFileInfo(shots).absoluteFilePath().toStdString();
    const SceneDetect::Result found = SceneDetect::detect(path, 0.0, 3.0, SceneDetect::Options{});
    std::printf("[SCENES] %d frames, cuts:", found.framesAnalysed);
    for (double t : found.cuts) std::printf(" %.3f", t);
    std::printf("\n");
    CHECK(found.ok && found.cuts.size() == 2 && std::abs(found.cuts[0] - 1.0) < 0.04 && std::abs(found.cuts[1] - 2.0) < 0.04,
          "the two hard cuts are found at their first frames");
    const SceneDetect::Result moving = SceneDetect::detect(QFileInfo(media.tone).absoluteFilePath().toStdString(), 0.0, 6.0,
                                                           SceneDetect::Options{});
    CHECK(moving.ok && moving.cuts.empty() && moving.framesAnalysed >= 170, "moving footage without cuts gives none");

    // In the editor: source 0.2..2.8 placed at 0.5 s, so the cuts land at 1.3 and 2.3 s.
    TimelineTrack v1 = track(1);
    TimelineTrack a1 = track(2, TimelineTrackType::Audio);
    ProjectClip video = clip(shots, "shots", 0.2, 2.6, 0.5);
    ProjectClip audio = video;
    audio.id = "shots_a";
    video.linkId = audio.linkId = "LS";
    v1.clips.push_back(video);
    a1.clips.push_back(audio);
    CHECK(h.openProject(writeProjectFile(dir + "/scenes.json", {v1, a1})), "open");
    h.pump(120);
    const int stepsBefore = static_cast<int>(AppState::instance().undoStepNames().size());
    QString message;
    CHECK(h.runSceneDetection("shots", true, true, 0.30, &message), "Scene Edit Detection runs");
    h.pump(80);
    std::printf("[SCENES] %s\n", qPrintable(message));
    const auto& tracks = Project::instance().getTracks();
    const auto& cutClips = tracks[0].clips;
    CHECK(cutClips.size() == 3 && std::abs(cutClips[1].timelineStart - 1.3) < 0.04 && std::abs(cutClips[2].timelineStart - 2.3) < 0.04 &&
              std::abs(cutClips[2].timelineStart + cutClips[2].sourceDuration - 3.1) < 1e-6,
          "the clip is cut into its three shots");
    CHECK(tracks[1].clips.size() == 3, "its linked audio is cut with it");
    const auto& markers = Project::instance().getMarkers();
    CHECK(markers.size() == 2 && markers[0].name == "Scene 1" && std::abs(markers[0].time - cutClips[1].timelineStart) < 1e-6,
          "a marker at each scene edit");
    CHECK(static_cast<int>(AppState::instance().undoStepNames().size()) == stepsBefore + 1, "one undo step");
    h.undo()->trigger();
    h.pump(60);
    CHECK(Project::instance().getTracks()[0].clips.size() == 1 && Project::instance().getMarkers().empty(), "undo restores the clip");
    h.markSaved();
    pass("Scene Edit Detection: finds hard cuts, ignores motion, cuts clips and adds markers");
}

// Warp Stabilizer: known shake in, smoothed path and steady pictures out.
static void testStabilizer(EditorHarness& h, const QString& dir) {
    // A still picture filmed by a shaking camera: the crop window moves by a
    // known amount, nothing in the picture moves by itself.
    const QString still = dir + "/shaky_still.png";
    const QString shaky = dir + "/shaky.mp4";
    if (!QFileInfo::exists(shaky)) {
        ffmpeg({"-y", "-f", "lavfi", "-i", "testsrc2=s=960x540:r=30:d=1", "-frames:v", "1", still});
        ffmpeg({"-y", "-loop", "1", "-framerate", "30", "-t", "4", "-i", still, "-vf",
                "crop=640:360:x='160+24*sin(2*PI*3*t)':y='90+16*sin(2*PI*2*t+1)'", "-c:v", "libx264", "-preset", "veryfast",
                "-g", "15", "-pix_fmt", "yuv420p", shaky});
    }
    if (!Stabilizer::available()) {
        std::printf("[SKIP] testStabilizer: no OpenCV\n");
        return;
    }
    const std::string path = QFileInfo(shaky).absoluteFilePath().toStdString();
    const Stabilizer::Result result = Stabilizer::analyze(path, 0.0, 4.0, Stabilizer::Options{});
    CHECK(result.ok && result.frames.size() >= 118, "the shaky clip is analysed frame by frame");
    if (!result.ok) return;
    // The crop window moves by x(t); the picture content moves the other way.
    // The still is cropped in RGB, at the nearest whole pixel.
    const auto cropX = [](double t) { return std::round(160.0 + 24.0 * std::sin(2.0 * 3.14159265358979323846 * 3.0 * t)); };
    const auto cropY = [](double t) { return std::round(90.0 + 16.0 * std::sin(2.0 * 3.14159265358979323846 * 2.0 * t + 1.0)); };
    double stepError = 0.0;
    double rawSpread = 0.0;
    double smoothSpread = 0.0;
    const size_t n = result.frames.size();
    for (size_t i = 1; i < n; ++i) {
        const double t0 = result.frames[i - 1].time;
        const double t1 = result.frames[i].time;
        const double expectedX = -(cropX(t1) - cropX(t0));
        const double expectedY = -(cropY(t1) - cropY(t0));
        stepError += std::hypot((result.pathX[i] - result.pathX[i - 1]) - expectedX, (result.pathY[i] - result.pathY[i - 1]) - expectedY);
        rawSpread += std::pow(result.pathX[i] - result.pathX[i - 1], 2) + std::pow(result.pathY[i] - result.pathY[i - 1], 2);
        smoothSpread += std::pow(result.smoothX[i] - result.smoothX[i - 1], 2) + std::pow(result.smoothY[i] - result.smoothY[i - 1], 2);
    }
    stepError /= double(n - 1);
    const double ratio = std::sqrt(smoothSpread / std::max(1e-9, rawSpread));
    std::printf("[STABILIZE] %zu frames, mean step error %.2f px, smoothed/raw motion %.3f, auto-scale %.3f\n", n, stepError, ratio,
                result.autoScale);
    CHECK(stepError < 0.6, "the measured shake matches the known camera motion");
    CHECK(ratio < 0.25, "the smoothed path removes most of the shake");
    CHECK(result.autoScale > 1.02 && result.autoScale < 1.25, "auto-scale zooms just enough to hide the borders");

    // In the editor: Motion keyframes, and steadier pictures.
    TimelineTrack v1 = track(1);
    v1.clips.push_back(clip(shaky, "shaky", 0.0, 4.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/shaky.json", {v1})), "open");
    h.pump(150);
    GLWidget* view = h.gl();
    const std::vector<double> samples{0.35, 0.8, 1.25, 1.7, 2.15, 2.6, 3.05, 3.5};
#ifdef Z_HAS_OPENCV_DNN
    const auto shiftSpread = [&] {
        std::vector<cv::Point2d> shifts;
        cv::Mat first;
        for (double t : samples) {
            h.scrub(t);
            h.pump(60);
            view->update();
            h.pump(80);
            const QImage frame = view->grabRenderedFrame().convertToFormat(QImage::Format_Grayscale8);
            cv::Mat grey(frame.height(), frame.width(), CV_8UC1, const_cast<uchar*>(frame.constBits()), frame.bytesPerLine());
            cv::Mat floating;
            grey.convertTo(floating, CV_32F);
            // The middle of the picture (borders and zoom edges aside).
            const cv::Rect middle(floating.cols / 4, floating.rows / 4, floating.cols / 2, floating.rows / 2);
            cv::Mat crop = floating(middle).clone();
            if (first.empty()) first = crop;
            shifts.push_back(cv::phaseCorrelate(first, crop));
        }
        double mx = 0, my = 0;
        for (const auto& s : shifts) {
            mx += s.x;
            my += s.y;
        }
        mx /= shifts.size();
        my /= shifts.size();
        double spread = 0;
        for (const auto& s : shifts) spread += (s.x - mx) * (s.x - mx) + (s.y - my) * (s.y - my);
        return std::sqrt(spread / shifts.size());
    };
    const double before = shiftSpread();
#endif
    const int stepsBefore = static_cast<int>(AppState::instance().undoStepNames().size());
    QString message;
    CHECK(h.runStabilizer("shaky", Stabilizer::Options{}, &message), "Warp Stabilizer runs on the clip");
    h.pump(80);
    std::printf("[STABILIZE] %s\n", qPrintable(message));
    const ClipTransform& transform = Project::instance().getTracks()[0].clips[0].transform;
    CHECK(transform.curves[ClipTransform::PositionX].getKeyframes().size() >= 118 && transform.animated(ClipTransform::Scale) &&
              transform.at(ClipTransform::Scale, 1.0) > 102.0, "the correction is Motion keyframes on every frame, zoomed in");
    CHECK(static_cast<int>(AppState::instance().undoStepNames().size()) == stepsBefore + 1, "one undo step");
#ifdef Z_HAS_OPENCV_DNN
    const double after = shiftSpread();
    std::printf("[STABILIZE] picture movement across 8 frames: %.2f px before, %.2f px after\n", before, after);
    CHECK(after < before * 0.35, "the stabilized pictures hold still");
#endif
    h.undo()->trigger();
    h.pump(60);
    CHECK(Project::instance().getTracks()[0].clips[0].transform.isDefault(), "undo removes the stabilization");
    h.markSaved();
    pass("Warp Stabilizer: measures shake, smooths the path, writes Motion keyframes");
}

// Captions: SubRip in as caption text clips, and back out.
static void testCaptions(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    v1.clips.push_back(clip(media.tone, "footage", 0.0, 6.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/captions.json", {v1})), "open");
    h.pump(100);
    const QString srt = dir + "/in.srt";
    {
        QFile file(srt);
        CHECK(file.open(QIODevice::WriteOnly), "write the caption file");
        file.write("1\r\n00:00:00,500 --> 00:00:02,000\r\nHello <b>world</b>\r\n\r\n2\r\n00:00:02,500 --> 00:00:04,000\r\n"
                   "Second caption\r\non two lines\r\n\r\n3\r\n00:00:04,000 --> 00:00:05,250\r\nThird\r\n");
    }
    QString message;
    CHECK(h.importCaptions(srt, &message), "captions import");
    h.pump(80);
    std::printf("[CAPTIONS] %s\n", qPrintable(message));
    const auto& tracks = Project::instance().getTracks();
    CHECK(tracks.size() == 2 && tracks[1].name == "Captions" && tracks[1].clips.size() == 3, "a Captions track with one clip per cue");
    if (tracks.size() == 2 && tracks[1].clips.size() == 3) {
        const auto& first = tracks[1].clips[0];
        const auto& second = tracks[1].clips[1];
        CHECK(first.generator == Generators::kText && std::abs(first.timelineStart - 0.5) < 1e-9 &&
                  std::abs(first.sourceDuration - 1.5) < 1e-9 && first.generatorSettings.value("text").toString() == "Hello world" &&
                  first.generatorSettings.value("background").toBool(), "each cue is a caption-styled text clip at its time");
        CHECK(second.generatorSettings.value("text").toString() == "Second caption\non two lines", "multi-line captions keep their lines");
    }
    h.scrub(1.0);
    h.pump(80);
    CHECK(h.gl()->underlayCount() == 1, "the caption plays over the footage");
    const QString out = dir + "/out.srt";
    CHECK(h.exportCaptions(out, 1, &message), "captions export");
    QFile written(out);
    const QString text = written.open(QIODevice::ReadOnly) ? QString::fromUtf8(written.readAll()) : QString();
    CHECK(text == "1\n00:00:00,500 --> 00:00:02,000\nHello world\n\n2\n00:00:02,500 --> 00:00:04,000\nSecond caption\non two lines\n\n"
                  "3\n00:00:04,000 --> 00:00:05,250\nThird\n\n", "the exported SubRip file matches the captions");
    h.undo()->trigger();
    h.pump(60);
    CHECK(Project::instance().getTracks().size() == 1, "undo removes the imported captions");
    h.markSaved();
    pass("Captions: SubRip import as caption clips, export back to SubRip");
}

// The Rate Stretch tool (R) on the timeline.
static void testRateStretchTool(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    v1.clips.push_back(clip(media.tone, "a", 0.0, 2.0, 0.0));
    v1.clips.push_back(clip(media.flash, "b", 0.0, 2.0, 4.0));
    CHECK(h.openProject(writeProjectFile(dir + "/ratestretch.json", {v1})), "open");
    h.pump(100);
    auto* tool = h.window().findChild<QAction*>("rateStretchToolAction");
    CHECK(tool != nullptr, "the Rate Stretch tool exists");
    if (!tool) return;
    tool->trigger();
    h.scrub(5.5);
    h.pump(40);
    Timeline* tl = h.timeline();
    const QPoint edge = h.clipEdgePoint(0, 0, true);
    h.drag(tl, edge, edge + QPoint(h.timeX(3.0) - h.timeX(2.0), 0));
    h.pump(80);
    const ProjectClip& stretched = Project::instance().getTracks()[0].clips[0];
    std::printf("[RATESTRETCH] duration %.3f s, speed %.3f\n", stretched.sourceDuration, stretched.speed.speed);
    CHECK(std::abs(stretched.sourceDuration - 3.0) < 0.05 && std::abs(stretched.speed.speed - 2.0 / 3.0) < 0.02 &&
              std::abs(stretched.timeMap().sourceSpan() - 2.0) < 1e-6, "dragging the end with Rate Stretch slows the clip to fill it");
    CHECK(AppState::instance().undoStepNames().value(AppState::instance().undoStepNames().size() - 1) == "Rate Stretch",
          "one Rate Stretch undo step");
    if (auto* selection = h.window().findChild<QAction*>("selectionToolAction")) selection->trigger();
    h.markSaved();
    pass("Rate Stretch tool: a dragged edge changes the speed, the footage fills the new length");
}

// Apply LUT: .cube files graded on the GPU, in preview and export.
static void testApplyLut(EditorHarness& h, const QString& dir) {
    const auto writeCube = [&](const QString& name, int size, const std::function<void(double, double, double, double*)>& map) {
        QFile file(dir + "/" + name);
        if (!file.open(QIODevice::WriteOnly)) return QString();
        QTextStream out(&file);
        out << "TITLE \"" << name << "\"\nLUT_3D_SIZE " << size << "\n";
        for (int b = 0; b < size; ++b) {
            for (int g = 0; g < size; ++g) {
                for (int r = 0; r < size; ++r) {
                    double rgb[3];
                    map(r / double(size - 1), g / double(size - 1), b / double(size - 1), rgb);
                    out << rgb[0] << " " << rgb[1] << " " << rgb[2] << "\n";
                }
            }
        }
        return file.fileName();
    };
    const QString invert = writeCube("invert.cube", 2, [](double r, double g, double b, double* out) {
        out[0] = 1.0 - r;
        out[1] = 1.0 - g;
        out[2] = 1.0 - b;
    });
    const QString identity = writeCube("identity.cube", 17, [](double r, double g, double b, double* out) {
        out[0] = r;
        out[1] = g;
        out[2] = b;
    });
    const QString broken = dir + "/broken.cube";
    {
        QFile file(broken);
        if (file.open(QIODevice::WriteOnly)) file.write("LUT_3D_SIZE 4\n0 0 0\n1 1 1\n");
    }
    Lut::Cube cube;
    QString error;
    CHECK(Lut::loadCube(invert, cube, &error) && cube.size == 2, "a .cube LUT is read");
    float in[3] = {0.25f, 0.5f, 1.0f};
    float out[3];
    Lut::apply(cube, in, out);
    CHECK(std::abs(out[0] - 0.75f) < 1e-4f && std::abs(out[1] - 0.5f) < 1e-4f && std::abs(out[2]) < 1e-4f, "trilinear lookup");
    CHECK(!Lut::loadCube(broken, cube, &error) && error.contains("entries"), "a truncated LUT is refused with a reason");

    CHECK(h.openProject(writeProjectFile(dir + "/lut.json", {track(1)})), "open");
    h.pump(80);
    h.selectTrack(0);
    h.scrub(0.0);
    QJsonObject red;
    red["color"] = "#FF0000";
    h.addGenerator(Generators::kColor, red);
    h.scrub(1.0);
    h.pump(60);
    h.applyEffect("apply_lut");
    h.pump(300); // the chooser opens (and is dismissed by the harness)
    const auto& effects = Project::instance().getTracks()[0].clips[0].effects;
    CHECK(!effects.empty() && effects.back().pluginId == "apply_lut" && effects.back().resource.empty(),
          "Apply LUT is added (no file chosen yet)");
    if (effects.empty()) return;
    const std::string id = effects.back().instanceId;
    const auto centre = [&] {
        h.gl()->update();
        h.pump(120);
        const QImage frame = h.gl()->grabRenderedFrame();
        return frame.pixelColor(frame.width() / 2, frame.height() / 2);
    };
    const QColor before = centre();
    QString message;
    CHECK(h.setEffectLut(id, invert, &message), "a LUT file is chosen for the effect");
    const QColor inverted = centre();
    h.parameterChanged("apply_lut", "intensity", 50.0);
    const QColor half = centre();
    std::printf("[LUT] before (%d,%d,%d), inverted (%d,%d,%d), 50%% (%d,%d,%d)\n", before.red(), before.green(), before.blue(),
                inverted.red(), inverted.green(), inverted.blue(), half.red(), half.green(), half.blue());
    CHECK(before.red() > 240 && before.green() < 15 && inverted.red() < 15 && inverted.green() > 240 && inverted.blue() > 240,
          "the inverting LUT turns red into cyan");
    CHECK(std::abs(half.red() - 128) < 10 && std::abs(half.green() - 128) < 10, "Intensity mixes the graded and original picture");
    h.parameterChanged("apply_lut", "intensity", 100.0);
    CHECK(h.setEffectLut(id, identity, &message), "another LUT");
    const QColor same = centre();
    CHECK(same.red() > 240 && same.green() < 15 && same.blue() < 15, "an identity LUT leaves the picture as it was");
    CHECK(!h.setEffectLut(id, broken, &message) && message.contains("entries"), "a broken LUT is refused and explained");
    const QString saved = dir + "/lut_saved.json";
    CHECK(h.saveProjectTo(saved) && h.openProject(saved), "save and reopen");
    h.pump(60);
    CHECK(!Project::instance().getTracks()[0].clips[0].effects.empty() &&
              QFileInfo(QString::fromStdString(Project::instance().getTracks()[0].clips[0].effects.back().resource)).fileName() == "identity.cube",
          "the LUT file is saved with the effect");
    h.markSaved();
    pass("Apply LUT: .cube files, trilinear lookup, intensity, saved with the effect");
}

// Audio Track Mixer: pan, faders, mute/solo per audio track and the master,
// heard through the shared mixer; one undo step per gesture.
static void testAudioTrackMixer(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    v1.clips.push_back(clip(media.tone, "v", 0.0, 3.0, 0.0));
    TimelineTrack a1 = track(2, TimelineTrackType::Audio);
    a1.clips.push_back(clip(media.tone, "a1", 0.0, 3.0, 0.0));
    TimelineTrack a2 = track(3, TimelineTrackType::Audio);
    a2.clips.push_back(clip(media.tone, "a2", 0.0, 3.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/mixer.json", {v1, a1, a2})), "open");
    h.pump(100);
    AudioMixerPanel* mixer = h.audioMixer();
    CHECK(mixer != nullptr && h.audioMixerDock() != nullptr, "the Audio Track Mixer panel exists");
    if (!mixer) return;
    h.audioMixerDock()->show();
    h.audioMixerDock()->raise();
    h.pump(60);
    CHECK(mixer->stripCount() == 2 && mixer->volumeFader(1) && mixer->volumeFader(2) && !mixer->volumeFader(0),
          "one strip per audio track (the video track has none)");
    auto& tracks = Project::instance().getTracks();
    const auto stepCount = [] { return AppState::instance().undoStepNames().size(); };
    const auto lastStep = [] {
        const QStringList names = AppState::instance().undoStepNames();
        return names.isEmpty() ? QString() : names.last();
    };
    const int steps0 = static_cast<int>(stepCount());

    // Pan A1 hard left (a drag on the knob), A2 to -6 dB.
    QDial* pan = mixer->panKnob(1);
    pan->setSliderDown(true);
    pan->setValue(-40);
    pan->setValue(-100);
    pan->setSliderDown(false);
    mixer->finishGesture();
    CHECK(std::abs(tracks[1].pan + 1.0) < 1e-12 && static_cast<int>(stepCount()) == steps0 + 1 && lastStep() == "Track pan",
          "dragging the pan knob sets the track pan as one undo step");
    mixer->volumeFader(2)->setValue(-60);
    mixer->finishGesture();
    CHECK(std::abs(tracks[2].volume - std::pow(10.0, -0.3)) < 1e-9 && lastStep() == "Track volume",
          "the fader sets the track volume in dB");

    // What playback hears (the engine's timeline) and export renders.
    const auto segments = h.audibleSegments();
    const auto a1Segment = std::find_if(segments.begin(), segments.end(), [](const AudioTimelineSegment& s) { return s.clipId == "a1"; });
    CHECK(a1Segment != segments.end() && std::abs(a1Segment->trackPan + 1.0f) < 1e-6f,
          "the playback engine received the new pan");
    std::vector<float> mix;
    const int rate = 48000;
    AudioEngine::renderOffline(AudioTimeline::build(tracks), rate, 1.0, rate / 2, mix);
    double left = 0.0;
    double right = 0.0;
    for (size_t i = 0; i + 1 < mix.size(); i += 2) {
        left += static_cast<double>(mix[i]) * mix[i];
        right += static_cast<double>(mix[i + 1]) * mix[i + 1];
    }
    const double ratio = left > 0.0 ? std::sqrt(right / left) : 0.0;
    const double expected = std::pow(10.0, -0.3) / (1.0 + std::pow(10.0, -0.3));
    std::printf("[MIXER] right/left RMS %.4f (expected %.4f)\n", ratio, expected);
    CHECK(left > 0.0 && std::abs(ratio - expected) < 0.01, "rendered mix: A1 only on the left, A2 at -6 dB on both sides");

    // Wheel-like steps without a drag group into one undo step.
    const int before = static_cast<int>(stepCount());
    mixer->volumeFader(1)->setValue(-10);
    mixer->volumeFader(1)->setValue(-20);
    mixer->volumeFader(1)->setValue(-30);
    CHECK(mixer->gestureInProgress(), "a step gesture stays open briefly");
    h.waitUntil([&] { return !mixer->gestureInProgress(); }, 3000);
    CHECK(static_cast<int>(stepCount()) == before + 1 && std::abs(tracks[1].volume - std::pow(10.0, -0.15)) < 1e-9,
          "three quick steps are one undo step");

    // Master fader, mute button, double-click reset.
    mixer->masterFader()->setValue(-120);
    mixer->finishGesture();
    CHECK(std::abs(Project::instance().getMasterVolume() - std::pow(10.0, -0.6)) < 1e-9 && lastStep() == "Master volume" &&
              std::abs(AudioEngine::instance().masterGain() - std::pow(10.0, -0.6)) < 1e-5,
          "the master fader sets the master volume (applied by the engine)");
    mixer->muteButton(2)->click();
    h.pump(30);
    const auto audible = h.audibleClipIds();
    CHECK(tracks[2].muted && mixer->muteButton(2)->isChecked() &&
              std::find(audible.begin(), audible.end(), "a2") == audible.end(),
          "M mutes the track (it drops out of playback)");
    h.doubleClick(pan, pan->rect().center());
    h.pump(30);
    CHECK(std::abs(tracks[1].pan) < 1e-12 && pan->value() == 0 && lastStep() == "Track pan", "double-click centres the pan");

    // The timeline's header fader and the mixer show the same value.
    if (Timeline* tl = h.timeline()) {
        const int stepsBeforeDrag = static_cast<int>(stepCount());
        const double volumeBeforeDrag = tracks[2].volume;
        const QPoint knob = h.headerFaderKnob(2);
        h.drag(tl, knob, knob + QPoint(-12, 0));
        h.pump(40);
        CHECK(std::abs(tracks[2].volume - volumeBeforeDrag) > 1e-6 &&
                  mixer->volumeFader(2)->value() == AudioMixerPanel::tenthsFromGain(tracks[2].volume),
              "a timeline track-fader drag moves the mixer fader too");
        if (static_cast<int>(stepCount()) > stepsBeforeDrag) {
            h.undo()->trigger();
            h.pump(30);
        }
    }

    // Undo walks back through the mixer edits; the strips follow.
    h.undo()->trigger(); // double-click reset
    h.pump(20);
    CHECK(std::abs(tracks[1].pan + 1.0) < 1e-12 && pan->value() == -100, "undo: pan back to L100");
    h.undo()->trigger(); // mute
    h.pump(20);
    CHECK(!tracks[2].muted && !mixer->muteButton(2)->isChecked(), "undo: unmuted");
    h.undo()->trigger(); // master
    h.pump(20);
    CHECK(std::abs(Project::instance().getMasterVolume() - 1.0) < 1e-12 && mixer->masterFader()->value() == 0, "undo: master 0 dB");
    h.undo()->trigger(); // the three steps
    h.undo()->trigger(); // A2 volume
    h.pump(20);
    CHECK(std::abs(tracks[1].volume - 1.0) < 1e-12 && std::abs(tracks[2].volume - 1.0) < 1e-12 &&
              mixer->volumeFader(2)->value() == 0, "undo: faders back to 0 dB");
    h.redoAction()->trigger();
    h.pump(20);
    CHECK(std::abs(tracks[2].volume - std::pow(10.0, -0.3)) < 1e-9 && mixer->volumeFader(2)->value() == -60, "redo");

    // Saved with the project.
    const QString saved = dir + "/mixer_saved.json";
    CHECK(h.saveProjectTo(saved) && h.openProject(saved), "save and reopen");
    h.pump(60);
    mixer = h.audioMixer();
    CHECK(std::abs(Project::instance().getTracks()[1].pan + 1.0) < 1e-12 && mixer->panKnob(1) &&
              mixer->panKnob(1)->value() == -100 && mixer->volumeFader(2)->value() == -60,
          "pan and volume survive save and reopen, and the mixer shows them");

    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        // Levels fed directly (the test runs muted): A1 -12 dBFS, A2 -3 dBFS.
        std::array<float, 32> peaks{};
        peaks[1] = 0.25f;
        peaks[2] = 0.71f;
        mixer->setMeterLevels(peaks, 0.8f, 0.5f, false);
        h.pump(30);
        QDir().mkpath(shots);
        h.audioMixerDock()->grab().save(shots + "/audio_track_mixer.png");
    }
    if (auto* inspector = h.window().findChild<QDockWidget*>("panelInspector")) inspector->raise();
    h.markSaved();
    pass("Audio Track Mixer: pan, faders, mute and master per gesture, heard by playback and export");
}

// Loudness: Audio Gain > Normalize Loudness, and the sequence measurement in
// the Audio Track Mixer (ITU-R BS.1770 / EBU R128).
static void testLoudnessTools(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    TimelineTrack a1 = track(2, TimelineTrackType::Audio);
    a1.clips.push_back(clip(media.tone, "l", 0.0, 3.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/loudness.json", {v1, a1})), "open");
    h.pump(100);
    Timeline* tl = h.timeline();
    auto& tracks = Project::instance().getTracks();
    const auto clipLoudness = [&] {
        TimelineTrack alone;
        alone.type = TimelineTrackType::Audio;
        alone.clips.push_back(tracks[1].clips[0]);
        return Loudness::measure(AudioTimeline::build({alone}), 0.0, 3.0, 1.0f).integrated;
    };
    const double before = clipLoudness();
    h.click(tl, h.clipPoint(1, 0));
    h.pump(30);
    bool seen = false;
    QString shownLoudness;
    h.setDialogHandler([&](QWidget* modal) {
        if (modal->objectName() != "audioGainDialog") return false;
        seen = true;
        auto* radio = modal->findChild<QRadioButton*>("gainNormalizeLoudness");
        auto* spin = modal->findChild<QDoubleSpinBox*>("gainNormalizeLoudnessValue");
        if (!radio || !spin) {
            static_cast<QDialog*>(modal)->reject();
            return true;
        }
        if (!radio->isEnabled()) return true; // still measuring: look again on the next tick
        if (auto* label = modal->findChild<QLabel*>("gainLoudnessLabel")) shownLoudness = label->text();
        spin->setValue(-23.0);
        radio->setChecked(true);
        static_cast<QDialog*>(modal)->accept();
        return true;
    });
    if (QAction* gain = h.action("Audio Gain...")) gain->trigger();
    h.setDialogHandler({});
    h.pump(30);
    const double after = clipLoudness();
    std::printf("[LOUDNESS] clip %.2f LUFS -> %.2f LUFS (dialog: %s)\n", before, after, qPrintable(shownLoudness));
    CHECK(seen && shownLoudness.contains("LUFS"), "Audio Gain shows the clip's measured loudness");
    CHECK(std::isfinite(before) && std::abs(after - (-23.0)) < 0.2, "Normalize Loudness brings the clip to -23 LUFS");

    // Sequence loudness from the mixer (the same mix as playback and export).
    AudioMixerPanel* mixer = h.audioMixer();
    auto* measure = h.window().findChild<QToolButton*>("mixerMeasureLoudness");
    CHECK(mixer && measure, "the mixer has a loudness button");
    if (mixer && measure) {
        h.audioMixerDock()->show();
        h.audioMixerDock()->raise();
        measure->click();
        h.pump(60);
        const QString readout = mixer->loudnessReadout();
        const QRegularExpression number("I (-?[0-9.]+)");
        const auto match = number.match(readout);
        const double sequence = match.hasMatch() ? match.captured(1).toDouble() : 0.0;
        std::printf("[LOUDNESS] mixer readout: %s\n", qPrintable(QString(readout).replace('\n', " | ")));
        CHECK(match.hasMatch() && std::abs(sequence + 23.0) < 0.15, "the mixer measures the sequence at -23 LUFS");
        Project::instance().setMasterVolume(0.5);
        measure->click();
        h.pump(60);
        const auto halved = number.match(mixer->loudnessReadout());
        CHECK(halved.hasMatch() && std::abs(halved.captured(1).toDouble() + 29.0) < 0.2,
              "the measurement includes the master volume (-6 dB)");
        Project::instance().setMasterVolume(1.0);
        const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
        if (!shots.isEmpty()) {
            measure->click();
            h.pump(60);
            QDir().mkpath(shots);
            h.audioMixerDock()->grab().save(shots + "/audio_mixer_loudness.png");
        }
    }
    h.undo()->trigger();
    h.pump(30);
    CHECK(std::abs(clipLoudness() - before) < 0.05, "undo restores the clip's gain");
    if (auto* inspector = h.window().findChild<QDockWidget*>("panelInspector")) inspector->raise();
    h.markSaved();
    pass("Loudness: Normalize Loudness in Audio Gain and the mixer's EBU R128 measurement");
}

// Audio transitions: Apply Default Audio Transition, change type, reject a
// video transition on audio, drag the duration (one undo step), saved.
static void testAudioCrossfades(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    TimelineTrack a1 = track(2, TimelineTrackType::Audio);
    a1.clips.push_back(clip(media.tone, "c1", 0.0, 2.0, 0.0));
    a1.clips.push_back(clip(media.tone, "c2", 3.0, 2.0, 2.0));
    CHECK(h.openProject(writeProjectFile(dir + "/crossfade.json", {v1, a1})), "open");
    h.pump(100);
    auto& tracks = Project::instance().getTracks();
    h.selectTrack(1);
    h.scrub(1.9);
    QAction* apply = h.window().findChild<QAction*>("defaultAudioTransitionAction");
    CHECK(apply != nullptr, "Sequence > Apply Default Audio Transition exists");
    if (!apply) return;
    apply->trigger();
    h.pump(40);
    CHECK(tracks[1].transitions.size() == 1 && tracks[1].transitions[0].pluginId == "audio_constant_power" &&
              std::abs(tracks[1].transitions[0].cutTime - 2.0) < 1e-6 && std::abs(tracks[1].transitions[0].duration - 1.0) < 1e-6,
          "a 1 s Constant Power crossfade at the audio edit nearest the playhead");
    CHECK(AppState::instance().undoStepNames().value(AppState::instance().undoStepNames().size() - 1) == "Apply Constant Power",
          "one named undo step");
    const auto segmentOf = [&](const std::string& id) {
        for (const auto& segment : h.audibleSegments()) {
            if (segment.clipId == id) return segment;
        }
        return AudioTimelineSegment{};
    };
    AudioTimelineSegment out = segmentOf("c1");
    AudioTimelineSegment in = segmentOf("c2");
    CHECK(out.crossOut.active() && std::abs(out.duration - 2.5) < 1e-6 && in.crossIn.active() &&
              std::abs(in.timelineStart - 1.5) < 1e-6, "playback hears the crossfade (both clips play their handles)");

    Timeline* tl = h.timeline();
    emit tl->transitionApplyRequested(1, 2.0, "audio_constant_gain");
    h.pump(30);
    CHECK(tracks[1].transitions.size() == 1 && tracks[1].transitions[0].pluginId == "audio_constant_gain",
          "Change Transition Type: Constant Gain replaces it");
    emit tl->transitionApplyRequested(1, 2.0, "cross_dissolve");
    h.pump(30);
    CHECK(tracks[1].transitions.size() == 1 && tracks[1].transitions[0].pluginId == "audio_constant_gain",
          "a video transition is refused on an audio track");

    // Drag the right handle 0.25 s to the left: duration 0.75 s, one undo step.
    const int steps = static_cast<int>(AppState::instance().undoStepNames().size());
    const int laneY = tl->trackTop(1) + tl->trackHeight(1) - 9 + 3;
    const QPoint handle(h.timeX(2.5) - 2, laneY);
    h.drag(tl, handle, handle - QPoint(h.timeX(0.25) - h.timeX(0.0), 0));
    h.pump(40);
    const double dragged = tracks[1].transitions[0].duration;
    std::printf("[CROSSFADE] dragged duration %.3f s\n", dragged);
    CHECK(std::abs(dragged - 0.75) < 0.03 && static_cast<int>(AppState::instance().undoStepNames().size()) == steps + 1,
          "dragging the crossfade's edge changes its duration as one undo step");
    out = segmentOf("c1");
    CHECK(std::abs(out.crossOut.length - dragged) < 1e-6, "playback follows the new duration");
    h.undo()->trigger();
    h.pump(30);
    CHECK(std::abs(tracks[1].transitions[0].duration - 1.0) < 1e-6, "undo restores the duration");

    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        tl->setDuration(5.0);
        tl->zoomFit(700);
        h.pump(80);
        const QRect area(0, 0, std::min(tl->width(), 900), tl->trackTop(1) + tl->trackHeight(1) + 4);
        tl->grab(area).save(shots + "/audio_crossfade.png");
    }

    const QString saved = dir + "/crossfade_saved.json";
    CHECK(h.saveProjectTo(saved) && h.openProject(saved), "save and reopen");
    h.pump(60);
    CHECK(Project::instance().getTracks()[1].transitions.size() == 1 &&
              Project::instance().getTracks()[1].transitions[0].pluginId == "audio_constant_gain",
          "the crossfade is saved with the project");
    h.markSaved();
    pass("Audio transitions: Constant Power / Constant Gain / Exponential crossfades through the handles");
}

// Export > Normalize loudness: the soundtrack reaches the target (measured on
// the decoded output file), or stops at the -1 dBFS sample-peak ceiling.
static void testExportLoudness(EditorHarness& h, const QString& dir, const Media& media) {
    const QString outDir = dir + "/exports";
    QDir().mkpath(outDir);
    // Loudness and sample peak of an exported file, decoded by FFmpeg.
    const auto measureFile = [](const QString& file, double& lufs, double& peakDb) {
        QByteArray pcm;
        if (!ffmpeg({"-i", file, "-vn", "-ac", "2", "-ar", "48000", "-f", "f32le", "-"}, &pcm)) return false;
        Loudness::Meter meter(48000);
        meter.add(reinterpret_cast<const float*>(pcm.constData()), static_cast<int>(pcm.size() / 8));
        lufs = meter.integrated();
        peakDb = meter.samplePeakDb();
        return true;
    };
    // A steady tone (crest factor 3 dB) and a short beep in silence (the
    // loudness of its gated blocks sits far below its peak).
    struct Case {
        const char* name;
        QString file;
        double target;
    };
    double reached[2] = {0.0, 0.0};
    double peaks[2] = {0.0, 0.0};
    QString notes[2];
    int index = 0;
    for (const Case& c : {Case{"loud16", media.tone, -16.0}, Case{"loud5", media.flash, -5.0}}) {
        TimelineTrack v = track(1);
        v.clips.push_back(clip(c.file, "t", 0.0, 4.0, 0.0));
        CHECK(h.openProject(writeProjectFile(dir + QString("/export_%1.json").arg(c.name), {v})), "open");
        h.setMarks(-1.0, -1.0);
        ExportRequest request;
        request.encoder = ExportEncoder::X264;
        request.output = outDir + QString("/%1.mp4").arg(c.name);
        request.loudnessTarget = c.target;
        request.completeText = &notes[index];
        runExport(h, request);
        CHECK(QFileInfo::exists(request.output), "export written");
        CHECK(measureFile(request.output, reached[index], peaks[index]), "export decoded");
        std::printf("[EXPORT LOUDNESS] target %.1f: %.2f LUFS, peak %.2f dBFS | %s\n", c.target, reached[index], peaks[index],
                    qPrintable(QString(notes[index]).replace('\n', ' ').right(170)));
        ++index;
    }
    CHECK(std::abs(reached[0] + 16.0) < 0.5 && notes[0].contains("LUFS exported"),
          "normalized to -16 LUFS (measured on the AAC file, within 0.5 LU)");
    CHECK(peaks[1] < -0.3 && reached[1] < -5.5 && notes[1].contains("held back"),
          "a target the peaks can't allow stops at the -1 dBFS sample-peak ceiling, and says so");
    pass("Export loudness normalization: target reached, or held back by the peak ceiling");
}

// Essential Graphics shapes: rectangle, rounded rectangle and ellipse with
// fill and stroke, composited over the track below; edited in Effect Controls.
static void testShapes(EditorHarness& h, const QString& dir) {
    CHECK(h.openProject(writeProjectFile(dir + "/shapes.json", {track(1)})), "open");
    h.pump(80);
    h.selectTrack(0);
    h.scrub(0.0);
    QJsonObject red;
    red["color"] = "#FF0000";
    h.addGenerator(Generators::kColor, red);
    h.scrub(0.0);
    QJsonObject ellipse;
    ellipse["shape"] = "ellipse";
    ellipse["width"] = 0.5;
    ellipse["height"] = 0.5;
    ellipse["fillColor"] = "#00FF00";
    h.addGenerator(Generators::kShape, ellipse);
    h.scrub(1.0);
    h.pump(60);
    const auto& tracks = Project::instance().getTracks();
    const ProjectClip* shape = nullptr;
    for (const auto& t : tracks) {
        for (const auto& c : t.clips) {
            if (c.generator == Generators::kShape) shape = &c;
        }
    }
    CHECK(shape && shape->name == "Ellipse", "File > New > Shape adds a shape clip on a free video track");
    if (!shape) return;
    const auto frame = [&] {
        h.gl()->update();
        h.pump(120);
        return h.gl()->grabRenderedFrame();
    };
    const auto colorAt = [](const QImage& image, double fx, double fy) {
        return image.pixelColor(static_cast<int>(fx * (image.width() - 1)), static_cast<int>(fy * (image.height() - 1)));
    };
    const auto isGreen = [](const QColor& c) { return c.green() > 200 && c.red() < 60 && c.blue() < 60; };
    const auto isRed = [](const QColor& c) { return c.red() > 200 && c.green() < 60 && c.blue() < 60; };
    const auto isWhite = [](const QColor& c) { return c.red() > 200 && c.green() > 200 && c.blue() > 200; };
    QImage image = frame();
    const auto describe = [&](double fx, double fy) {
        const QColor c = colorAt(image, fx, fy);
        return QString("(%1,%2)=%3,%4,%5").arg(fx).arg(fy).arg(c.red()).arg(c.green()).arg(c.blue());
    };
    std::printf("[SHAPES] ellipse %dx%d %s %s %s\n", image.width(), image.height(), qPrintable(describe(0.5, 0.5)),
                qPrintable(describe(0.05, 0.05)), qPrintable(describe(0.27, 0.27)));
    CHECK(isGreen(colorAt(image, 0.5, 0.5)) && isRed(colorAt(image, 0.05, 0.05)) && isRed(colorAt(image, 0.27, 0.27)),
          "the ellipse fills its centre; the corners of its box show the track below");
    auto* kind = h.window().findChild<QComboBox*>("generatorShapeKind");
    CHECK(kind != nullptr, "Effect Controls shows the shape settings");
    if (!kind) return;
    kind->setCurrentIndex(kind->findData("rectangle"));
    image = frame();
    const auto findShape = [&]() -> const ProjectClip* {
        for (const auto& t : Project::instance().getTracks()) {
            for (const auto& c : t.clips) {
                if (c.generator == Generators::kShape) return &c;
            }
        }
        return nullptr;
    };
    CHECK(isGreen(colorAt(image, 0.27, 0.27)) && findShape() && findShape()->name == "Rectangle",
          "switching to Rectangle fills the box corners; the clip name follows");
    if (auto* radius = h.window().findChild<QDoubleSpinBox*>("generatorShapeRadius")) {
        kind->setCurrentIndex(kind->findData("rounded"));
        radius->setValue(200.0);
        image = frame();
        std::printf("[SHAPES] rounded %s %s\n", qPrintable(describe(0.252, 0.255)), qPrintable(describe(0.5, 0.27)));
        CHECK(isRed(colorAt(image, 0.252, 0.255)) && isGreen(colorAt(image, 0.5, 0.27)),
              "a rounded rectangle cuts its corners");
    }
    auto* stroke = h.window().findChild<QCheckBox*>("generatorShapeStroke");
    auto* strokeWidth = h.window().findChild<QDoubleSpinBox*>("generatorShapeStrokeWidth");
    if (stroke && strokeWidth) {
        strokeWidth->setValue(40.0);
        stroke->setChecked(true);
        image = frame();
        CHECK(isWhite(colorAt(image, 0.25, 0.5)) && isGreen(colorAt(image, 0.5, 0.5)), "the stroke is drawn on the outline");
    }
    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        image.save(shots + "/shape_generator.png");
    }
    h.undo()->trigger();
    h.pump(30);
    CHECK(findShape() && !findShape()->generatorSettings.value("stroke").toBool(false), "undo removes the stroke");
    h.markSaved();
    pass("Shapes: rectangle, rounded rectangle and ellipse with fill and stroke");
}

// File > Export EDL (CMX 3600) from the open sequence.
static void testExportEdl(EditorHarness& h, const QString& dir, const Media& media) {
    CHECK(h.openProject(standardProject(dir, media)), "open");
    h.pump(60);
    CHECK(h.window().findChild<QAction*>("exportEdlAction") != nullptr, "File > Export EDL exists");
    const QString path = dir + "/standard.edl";
    QString message;
    CHECK(h.exportEdl(path, &message), "the EDL is written");
    QFile file(path);
    QStringList lines;
    if (file.open(QIODevice::ReadOnly)) lines = QString::fromUtf8(file.readAll()).split("\r\n");
    std::printf("[EDL] %s | %s\n", qPrintable(message), qPrintable(lines.mid(0, 6).join(" / ")));
    CHECK(lines.value(0).startsWith("TITLE: ") && lines.contains("FCM: NON-DROP FRAME") &&
              lines.value(3).startsWith("001  AX       V     C        00:00:00:00 00:00:03:00 00:00:00:00 00:00:03:00") &&
              lines.contains("* FROM CLIP NAME: tone.mp4") && lines.contains("* FROM CLIP NAME: flash.mp4"),
          "both clips are listed with their media and timecode");
    pass("EDL export (CMX 3600) of the open sequence");
}

// Audio effects from the Audio Track Mixer: a compressor on a track and a
// limiter on the master, heard by playback, one undo step each, saved.
static void testAudioEffectsDialog(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    TimelineTrack a1 = track(2, TimelineTrackType::Audio);
    a1.clips.push_back(clip(media.tone, "fx", 0.0, 3.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/fx.json", {v1, a1})), "open");
    h.pump(80);
    AudioMixerPanel* mixer = h.audioMixer();
    if (!mixer) return;
    h.audioMixerDock()->show();
    h.audioMixerDock()->raise();
    h.pump(40);
    const auto runDialog = [&](int trackIndex, const QString& type, const std::map<QString, double>& params) {
        bool seen = false;
        h.setDialogHandler([&](QWidget* modal) {
            if (modal->objectName() != "audioEffectsDialog") return false;
            if (seen) return true; // set up once; it closes itself after the layout settles
            seen = true;
            auto* types = modal->findChild<QComboBox*>("fxType");
            auto* add = modal->findChild<QPushButton*>("fxAdd");
            if (types && add) {
                types->setCurrentIndex(types->findData(type));
                add->click();
                for (const auto& [key, value] : params) {
                    if (auto* spin = modal->findChild<QDoubleSpinBox*>("fxParam_" + key)) spin->setValue(value);
                }
            }
            QTimer::singleShot(150, modal, [modal, trackIndex] {
                const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
                if (!shots.isEmpty() && trackIndex >= 0) {
                    QDir().mkpath(shots);
                    modal->grab().save(shots + "/audio_effects_dialog.png");
                }
                static_cast<QDialog*>(modal)->accept();
            });
            return true;
        });
        if (QToolButton* button = mixer->effectsButton(trackIndex)) button->click();
        h.setDialogHandler({});
        h.pump(30);
        return seen;
    };
    auto& tracks = Project::instance().getTracks();
    CHECK(runDialog(1, "compressor", {{"threshold", -40.0}, {"ratio", 20.0}}), "the track's FX button opens the effects dialog");
    CHECK(tracks[1].audioEffects.size() == 1 && tracks[1].audioEffects[0].type == "compressor" &&
              std::abs(AudioEffects::value(tracks[1].audioEffects[0], "threshold") + 40.0) < 1e-9,
          "a compressor is added to the track with its settings");
    const AudioBusConfig buses = h.audibleBuses();
    CHECK(buses.trackEffects.size() > 1 && buses.trackEffects[1] == tracks[1].audioEffects, "playback runs the track's effects");
    std::vector<float> dry;
    std::vector<float> wet;
    AudioEngine::renderOffline(AudioTimeline::build(tracks), 48000, 0.5, 48000, dry);
    AudioEngine::renderOffline(AudioTimeline::build(tracks), 48000, 0.5, 48000, wet, 1.0f, &buses);
    double dryPeak = 0.0;
    double wetPeak = 0.0;
    for (size_t i = 24000; i < dry.size(); ++i) dryPeak = std::max(dryPeak, static_cast<double>(std::abs(dry[i])));
    for (size_t i = 24000; i < wet.size(); ++i) wetPeak = std::max(wetPeak, static_cast<double>(std::abs(wet[i])));
    std::printf("[FX] tone peak %.4f dry, %.4f through the compressor\n", dryPeak, wetPeak);
    CHECK(wetPeak < dryPeak * 0.5, "the compressor lowers the tone (threshold -40 dB, 20:1)");
    CHECK(mixer->effectsButton(1)->text() == "FX 1", "the strip shows its effect count");
    CHECK(AppState::instance().undoStepNames().value(AppState::instance().undoStepNames().size() - 1) == "Track effects",
          "one undo step");
    CHECK(runDialog(-1, "limiter", {{"ceiling", -6.0}}) && Project::instance().masterAudioEffects().size() == 1 &&
              Project::instance().masterAudioEffects()[0].type == "limiter",
          "the master's FX button adds a limiter to the master");
    h.undo()->trigger();
    h.pump(20);
    CHECK(Project::instance().masterAudioEffects().empty() && tracks[1].audioEffects.size() == 1, "undo removes the master limiter");
    h.undo()->trigger();
    h.pump(20);
    CHECK(tracks[1].audioEffects.empty() && h.audibleBuses().trackEffects.size() > 1 && h.audibleBuses().trackEffects[1].empty(),
          "undo removes the compressor from the project and from playback");
    h.redoAction()->trigger();
    h.pump(20);
    const QString saved = dir + "/fx_saved.json";
    CHECK(h.saveProjectTo(saved) && h.openProject(saved), "save and reopen");
    h.pump(40);
    CHECK(Project::instance().getTracks()[1].audioEffects.size() == 1, "track effects are saved with the project");
    if (auto* inspector = h.window().findChild<QDockWidget*>("panelInspector")) inspector->raise();
    h.markSaved();
    pass("Audio effects: EQ, filters, compressor, limiter and delay on tracks and the master");
}

// 32-bit float stereo WAV for the audio tests.
static QString writeFloatWav(const QString& path, int rate, double seconds, const std::function<float(double)>& sample) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return QString();
    const int frames = static_cast<int>(seconds * rate);
    QByteArray data;
    QDataStream stream(&data, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
    const quint32 bytes = static_cast<quint32>(frames) * 8;
    stream.writeRawData("RIFF", 4);
    stream << quint32(36 + bytes);
    stream.writeRawData("WAVEfmt ", 8);
    stream << quint32(16) << quint16(3) << quint16(2) << quint32(rate) << quint32(rate * 8) << quint16(8) << quint16(32);
    stream.writeRawData("data", 4);
    stream << bytes;
    for (int i = 0; i < frames; ++i) {
        const float value = sample(static_cast<double>(i) / rate);
        stream << value << value;
    }
    file.write(data);
    return QFileInfo(path).absoluteFilePath();
}

// Clip menu > Audio Channels & Pan.
static void testAudioChannelsDialog(EditorHarness& h, const QString& dir) {
    const QString lav = writeFloatWav(dir + "/lav.wav", 48000, 3.0, [](double t) {
        return static_cast<float>(0.25 * std::sin(2.0 * 3.14159265358979 * 400.0 * t));
    });
    TimelineTrack v1 = track(1);
    TimelineTrack a1 = track(2, TimelineTrackType::Audio);
    a1.clips.push_back(clip(lav, "lav", 0.0, 3.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/channels.json", {v1, a1})), "open");
    h.pump(60);
    h.selectClip(1, 0);
    h.pump(20);
    bool seen = false;
    h.setDialogHandler([&](QWidget* modal) {
        if (modal->objectName() != "audioChannelsDialog") return false;
        seen = true;
        if (auto* mode = modal->findChild<QComboBox*>("audioChannelsMode")) mode->setCurrentIndex(mode->findData(static_cast<int>(AudioChannelMode::LeftToBoth)));
        if (auto* pan = modal->findChild<QDoubleSpinBox*>("audioChannelsPan")) pan->setValue(-50.0);
        static_cast<QDialog*>(modal)->accept();
        return true;
    });
    h.editCommand("audio_channels");
    h.setDialogHandler({});
    h.pump(30);
    const ProjectClip& lavClip = Project::instance().getTracks()[1].clips[0];
    const auto segments = h.audibleSegments();
    CHECK(seen && lavClip.audioChannels == AudioChannelMode::LeftToBoth && std::abs(lavClip.pan + 0.5) < 1e-9 &&
              !segments.empty() && segments[0].channels == AudioChannelMode::LeftToBoth && std::abs(segments[0].clipPan + 0.5f) < 1e-6f,
          "the dialog sets Fill Right with Left and L50, heard by playback");
    CHECK(AppState::instance().undoStepNames().value(AppState::instance().undoStepNames().size() - 1) == "Audio channels",
          "one undo step");
    h.undo()->trigger();
    h.pump(20);
    CHECK(Project::instance().getTracks()[1].clips[0].audioChannels == AudioChannelMode::Stereo &&
              std::abs(Project::instance().getTracks()[1].clips[0].pan) < 1e-12, "undo restores stereo and centre");
    h.markSaved();
    pass("Audio Channels & Pan: fill left/right, swap, mono and clip pan");
}

// Remove Silence: jump cuts on a linked video + audio pair, in sync.
static void testRemoveSilence(EditorHarness& h, const QString& dir, const Media& media) {
    const QString talk = writeFloatWav(dir + "/talk.wav", 48000, 5.0, [](double t) {
        const bool speaking = t < 1.0 || (t >= 2.0 && t < 3.0) || (t >= 3.2 && t < 4.0);
        return speaking ? static_cast<float>(0.3 * std::sin(2.0 * 3.14159265358979 * 250.0 * t)) : 0.0f;
    });
    TimelineTrack v1 = track(1);
    TimelineTrack a1 = track(2, TimelineTrackType::Audio);
    ProjectClip picture = clip(media.tone, "pic", 0.0, 5.0, 0.0);
    ProjectClip voice = clip(talk, "voice", 0.0, 5.0, 0.0);
    picture.linkId = voice.linkId = "talk";
    v1.clips.push_back(picture);
    a1.clips.push_back(voice);
    CHECK(h.openProject(writeProjectFile(dir + "/silence.json", {v1, a1})), "open");
    h.pump(80);
    Silence::Options options;
    options.thresholdDb = -45.0;
    options.minSilence = 0.5;
    options.padding = 0.1;
    QString message;
    CHECK(h.removeSilence({"voice"}, options, &message), "Remove Silence runs");
    const auto& tracks = Project::instance().getTracks();
    double videoEnd = 0.0;
    double audioEnd = 0.0;
    for (const auto& c : tracks[0].clips) videoEnd = std::max(videoEnd, c.timelineStart + c.sourceDuration);
    for (const auto& c : tracks[1].clips) audioEnd = std::max(audioEnd, c.timelineStart + c.sourceDuration);
    std::printf("[SILENCE] %s | video %zu clips to %.3f s, audio %zu clips to %.3f s\n", qPrintable(message), tracks[0].clips.size(),
                videoEnd, tracks[1].clips.size(), audioEnd);
    CHECK(std::abs(videoEnd - 3.4) < 0.03 && std::abs(audioEnd - 3.4) < 0.03 && tracks[0].clips.size() == tracks[1].clips.size(),
          "1.6 s of silence removed from picture and sound alike (5.0 s -> 3.4 s)");
    bool aligned = true;
    for (size_t i = 0; i < std::min(tracks[0].clips.size(), tracks[1].clips.size()); ++i) {
        aligned = aligned && std::abs(tracks[0].clips[i].timelineStart - tracks[1].clips[i].timelineStart) < 1e-6 &&
                  std::abs(tracks[0].clips[i].sourceStart - tracks[1].clips[i].sourceStart) < 1e-6;
    }
    CHECK(aligned, "every jump cut keeps picture and sound in sync");
    CHECK(AppState::instance().undoStepNames().value(AppState::instance().undoStepNames().size() - 1) == "Remove Silence", "one undo step");
    h.undo()->trigger();
    h.pump(20);
    CHECK(Project::instance().getTracks()[1].clips.size() == 1 && std::abs(Project::instance().getTracks()[1].clips[0].sourceDuration - 5.0) < 1e-9,
          "undo restores the clips");
    h.markSaved();
    pass("Remove Silence: quiet stretches cut out, picture and sound in sync");
}

// Auto Duck Under Dialogue: music volume keyframes wherever the dialogue speaks.
static void testAutoDuckEditor(EditorHarness& h, const QString& dir) {
    const QString voice = writeFloatWav(dir + "/duck_voice.wav", 48000, 5.0, [](double t) {
        const bool speaking = (t >= 1.0 && t < 2.0) || (t >= 3.0 && t < 3.5);
        return speaking ? static_cast<float>(0.3 * std::sin(2.0 * 3.14159265358979 * 300.0 * t)) : 0.0f;
    });
    const QString music = writeFloatWav(dir + "/duck_music.wav", 48000, 5.0, [](double t) {
        return static_cast<float>(0.2 * std::sin(2.0 * 3.14159265358979 * 220.0 * t));
    });
    TimelineTrack v1 = track(1);
    TimelineTrack a1 = track(2, TimelineTrackType::Audio);
    TimelineTrack a2 = track(3, TimelineTrackType::Audio);
    a1.clips.push_back(clip(voice, "voice", 0.0, 5.0, 0.0));
    a2.clips.push_back(clip(music, "music", 0.0, 5.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/duck.json", {v1, a1, a2})), "open");
    h.pump(80);
    AutoDuck::Options options;
    options.reduceDb = 15.0;
    options.fade = 0.25;
    QString message;
    CHECK(h.runAutoDuck({"music"}, {1}, options, &message), "Auto Duck runs");
    const ProjectClip& ducked = Project::instance().getTracks()[2].clips[0];
    std::printf("[DUCK] %s | %zu keys\n", qPrintable(message), ducked.gainKeys.size());
    const ClipEnvelope envelope = ducked.envelope();
    CHECK(ducked.gainKeys.size() == 10 && std::abs(envelope.levelDb(1.5) + 15.0) < 1e-6 && std::abs(envelope.levelDb(2.6)) < 1e-6 &&
              std::abs(envelope.levelDb(3.25) + 15.0) < 1e-6 && std::abs(envelope.levelDb(0.875) + 7.5) < 1e-6,
          "the music goes 15 dB down under both passages, with 0.25 s fades, and back up between them");
    CHECK(message.contains("2 speech passages"), "the message counts the passages");
    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty() && h.timeline()) {
        Timeline* tl = h.timeline();
        tl->setDuration(5.2);
        tl->zoomFit(760);
        h.pump(150);
        QDir().mkpath(shots);
        tl->grab(QRect(0, 0, std::min(tl->width(), 960), tl->trackTop(2) + tl->trackHeight(2) + 4)).save(shots + "/auto_duck.png");
    }
    CHECK(AppState::instance().undoStepNames().value(AppState::instance().undoStepNames().size() - 1) == "Auto Duck", "one undo step");
    h.undo()->trigger();
    h.pump(20);
    CHECK(Project::instance().getTracks()[2].clips[0].gainKeys.empty(), "undo removes the ducking keyframes");
    QString none;
    CHECK(!h.runAutoDuck({"music"}, {}, options, &none) && none.contains("dialogue"), "without dialogue tracks it explains why");
    h.markSaved();
    pass("Auto Duck: music ducked under the dialogue with volume keyframes");
}

// Track Select Forward (A) and Backward (Shift+A) tools.
static void testTrackSelectTools(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    v1.clips.push_back(clip(media.tone, "ta", 0.0, 2.0, 0.0));
    v1.clips.push_back(clip(media.tone, "tb", 2.0, 2.0, 3.0));
    v1.clips.push_back(clip(media.flash, "tc", 0.0, 2.0, 6.0));
    TimelineTrack v2 = track(2);
    v2.clips.push_back(clip(media.flash, "td", 0.0, 2.0, 4.0));
    CHECK(h.openProject(writeProjectFile(dir + "/trackselect.json", {v1, v2})), "open");
    h.pump(80);
    Timeline* tl = h.timeline();
    auto* forward = h.window().findChild<QAction*>("trackSelectForwardToolAction");
    auto* backward = h.window().findChild<QAction*>("trackSelectBackwardToolAction");
    CHECK(forward && backward && ShortcutManager::instance().displayText("tool.track_select_forward") == "A",
          "Track Select Forward (A) and Backward (Shift+A) tools exist");
    if (!forward || !backward || !tl) return;
    tl->setDuration(10.0);
    tl->zoomFit(900);
    h.pump(40);
    const auto selection = [&] { return tl->selectedClips(); };
    forward->trigger();
    const QPoint onB = h.clipPoint(0, 1, 0.5);
    h.click(tl, onB);
    h.pump(20);
    CHECK(selection() == std::set<std::string>({"tb", "tc", "td"}), "forward: the clicked clip and everything after it, on all tracks");
    h.clickWith(tl, onB, Qt::ShiftModifier);
    h.pump(20);
    CHECK(selection() == std::set<std::string>({"tb", "tc"}), "Shift: only the clicked track");
    h.click(tl, onB);
    h.pump(20);
    h.drag(tl, onB, onB + QPoint(h.timeX(1.0) - h.timeX(0.0), 0));
    h.pump(40);
    const auto startOf = [](const std::string& id) {
        const ProjectClip* c = TimelineEdit::clipById(Project::instance().getTracks(), id);
        return c ? c->timelineStart : -1.0;
    };
    std::printf("[TRACKSELECT] after drag: tb %.3f tc %.3f td %.3f ta %.3f\n", startOf("tb"), startOf("tc"), startOf("td"), startOf("ta"));
    CHECK(std::abs(startOf("tb") - 4.0) < 0.05 && std::abs(startOf("tc") - 7.0) < 0.05 && std::abs(startOf("td") - 5.0) < 0.05 &&
              std::abs(startOf("ta")) < 1e-9,
          "dragging moves everything after the click together; earlier clips stay");
    h.undo()->trigger();
    h.pump(20);
    backward->trigger();
    h.click(tl, h.clipPoint(0, 1, 0.5));
    h.pump(20);
    CHECK(selection() == std::set<std::string>({"ta", "tb"}), "backward: clips that start before the click");
    if (auto* selectionTool = h.window().findChild<QAction*>("selectionToolAction")) selectionTool->trigger();
    h.markSaved();
    pass("Track Select Forward / Backward tools: select from a point on, Shift for one track, move together");
}

// Hand and Zoom tools, Paste Insert, Extend Edit, Alt+Up / Alt+Down.
static void testEditingBasicsMore(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    v1.clips.push_back(clip(media.tone, "ea", 0.0, 2.0, 0.0));
    v1.clips.push_back(clip(media.tone, "eb", 2.0, 2.0, 2.0));
    v1.clips.push_back(clip(media.flash, "ec", 1.0, 2.0, 5.0));
    TimelineTrack v2 = track(2);
    CHECK(h.openProject(writeProjectFile(dir + "/basics2.json", {v1, v2})), "open");
    h.pump(80);
    Timeline* tl = h.timeline();
    if (!tl) return;
    auto& tracks = Project::instance().getTracks();
    const auto startOf = [&](const std::string& id) {
        const ProjectClip* c = TimelineEdit::clipById(Project::instance().getTracks(), id);
        return c ? c->timelineStart : -1.0;
    };
    const auto endOf = [&](const std::string& id) {
        const ProjectClip* c = TimelineEdit::clipById(Project::instance().getTracks(), id);
        return c ? c->timelineStart + c->sourceDuration : -1.0;
    };

    // Zoom tool: click doubles the scale, Alt-click halves it.
    auto* zoom = h.window().findChild<QAction*>("zoomToolAction");
    auto* hand = h.window().findChild<QAction*>("handToolAction");
    CHECK(zoom && hand && ShortcutManager::instance().displayText("tool.hand") == "H" &&
              ShortcutManager::instance().displayText("tool.zoom") == "Z", "Hand (H) and Zoom (Z) tools exist");
    if (!zoom || !hand) return;
    tl->setDuration(10.0);
    tl->zoomFit(900);
    h.pump(40);
    const double before = tl->scale();
    zoom->trigger();
    h.click(tl, QPoint(h.timeX(3.0), tl->trackTop(0) + 10));
    h.pump(40);
    const double zoomedIn = tl->scale();
    h.clickWith(tl, QPoint(h.timeX(3.0), tl->trackTop(0) + 10), Qt::AltModifier);
    h.pump(40);
    CHECK(std::abs(zoomedIn - before * 2.0) < 1e-6 && std::abs(tl->scale() - before) < 1e-6,
          "Zoom tool: click zooms in 2x, Alt-click zooms back out");
    // Hand tool: dragging moves the view.
    tl->zoomAt(8.0, h.timeX(0.0));
    h.pump(80);
    QScrollArea* area = nullptr;
    for (QWidget* w = tl->parentWidget(); w && !area; w = w->parentWidget()) area = qobject_cast<QScrollArea*>(w);
    if (area) {
        area->horizontalScrollBar()->setValue(0);
        h.pump(20);
        hand->trigger();
        const QPoint from(h.timeX(2.0), tl->trackTop(0) + 10);
        h.drag(tl, from, from - QPoint(150, 0));
        h.pump(40);
        CHECK(area->horizontalScrollBar()->value() >= 140 && std::abs(startOf("ea")) < 1e-9 && tracks[0].clips.size() == 3,
              "Hand tool: dragging scrolls the view and leaves the edit alone");
    }
    if (auto* selection = h.window().findChild<QAction*>("selectionToolAction")) selection->trigger();
    tl->zoomFit(900);
    h.pump(40);

    // Paste Insert: copy ec, insert at 1.0 s inside ea.
    h.selectClip(0, 2);
    h.editCommand("copy");
    h.scrub(1.0);
    h.editCommand("paste_insert");
    h.pump(30);
    std::printf("[BASICS] after paste insert: %zu clips; eb %.3f ec %.3f\n", tracks[0].clips.size(), startOf("eb"), startOf("ec"));
    CHECK(tracks[0].clips.size() == 5 && std::abs(startOf("eb") - 4.0) < 1e-6 && std::abs(startOf("ec") - 7.0) < 1e-6 &&
              std::abs(endOf("ea") - 1.0) < 1e-6,
          "Paste Insert: the clip under the playhead is cut, the paste goes in, later clips move right by its length");
    CHECK(AppState::instance().undoStepNames().value(AppState::instance().undoStepNames().size() - 1) == "Paste Insert", "one undo step");
    h.undo()->trigger();
    h.pump(20);
    CHECK(tracks[0].clips.size() == 3 && std::abs(startOf("eb") - 2.0) < 1e-6, "undo restores the sequence");

    // Extend Edit: ec's end to 8.0 s; its start to 4.5 s (media from 1.0 s allows it).
    h.selectClip(0, 2);
    h.scrub(8.0);
    h.extendEdit();
    h.pump(20);
    CHECK(std::abs(endOf("ec") - 8.0) < 1e-6 && std::abs(startOf("ec") - 5.0) < 1e-6, "Extend Edit moves the end to the playhead");
    h.scrub(4.5);
    h.extendEdit();
    h.pump(20);
    CHECK(std::abs(startOf("ec") - 4.5) < 1e-6 && std::abs(endOf("ec") - 8.0) < 1e-6, "and the start, when the playhead is before it");
    h.scrub(3.0);
    h.extendEdit();
    h.pump(20);
    CHECK(std::abs(startOf("ec") - 4.0) < 1e-6, "but never into the neighbouring clip (eb ends at 4.0 s)");

    // Alt+Down / Alt+Up: to the next video track and back.
    h.selectClip(0, 0);
    h.moveSelectionToTrack(1);
    h.pump(20);
    CHECK(tracks[1].clips.size() == 1 && tracks[1].clips[0].id == "ea" && std::abs(startOf("ea")) < 1e-9,
          "Alt+Down moves the selection to the track below, same time");
    h.moveSelectionToTrack(-1);
    h.pump(20);
    CHECK(tracks[1].clips.empty() && TimelineEdit::findClip(tracks, "ea").track == 0, "Alt+Up moves it back");
    h.markSaved();
    pass("Hand and Zoom tools, Paste Insert, Extend Edit, move a track up / down");
}

// Export presets and chapters from markers; markers as CSV.
static void testExportPresetsAndChapters(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v = track(1);
    v.clips.push_back(clip(media.tone, "p", 0.0, 4.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/presets.json", {v})), "open");
    h.setMarks(-1.0, -1.0);
    h.pump(60);
    h.addMarker(1.0);
    h.addMarker(2.5);
    auto& markers = Project::instance().getMarkers();
    if (markers.size() == 2) {
        markers[0].name = "Intro, part 1";
        markers[1].name = "Main";
        markers[1].comment = "the \"good\" take";
    }
    const QString outDir = dir + "/exports";
    QDir().mkpath(outDir);
    ExportRequest request;
    request.encoder = ExportEncoder::X264;
    request.output = outDir + "/youtube.mp4";
    request.preset = "youtube1080";
    request.chapters = true;
    QString complete;
    request.completeText = &complete;
    runExport(h, request);
    const QJsonObject probe = ffprobe(request.output);
    int width = 0;
    int height = 0;
    for (const auto& value : probe.value("streams").toArray()) {
        const QJsonObject stream = value.toObject();
        if (stream.value("codec_type").toString() == "video") {
            width = stream.value("width").toInt();
            height = stream.value("height").toInt();
        }
    }
    QProcess chaptersProbe;
    chaptersProbe.start("ffprobe", {"-v", "error", "-show_chapters", "-of", "json", request.output});
    chaptersProbe.waitForFinished(60000);
    const QJsonArray chapters = QJsonDocument::fromJson(chaptersProbe.readAllStandardOutput()).object().value("chapters").toArray();
    const auto chapterStart = [&](int i) { return chapters.at(i).toObject().value("start_time").toString().toDouble(); };
    const auto chapterEnd = [&](int i) { return chapters.at(i).toObject().value("end_time").toString().toDouble(); };
    const auto chapterTitle = [&](int i) { return chapters.at(i).toObject().value("tags").toObject().value("title").toString(); };
    std::printf("[PRESET] %dx%d, %d chapters: %s %.3f-%.3f | %s %.3f-%.3f | %s %.3f-%.3f\n", width, height,
                static_cast<int>(chapters.size()), qPrintable(chapterTitle(0)), chapterStart(0), chapterEnd(0),
                qPrintable(chapterTitle(1)), chapterStart(1), chapterEnd(1), qPrintable(chapterTitle(2)), chapterStart(2), chapterEnd(2));
    CHECK(width == 1920 && height == 1080 && complete.contains("-14.0 LUFS"),
          "the YouTube 1080p preset sets 1920x1080 and loudness -14 LUFS");
    CHECK(chapters.size() == 3 && chapterTitle(0) == "Start" && std::abs(chapterStart(0)) < 0.01 && std::abs(chapterEnd(0) - 1.0) < 0.01 &&
              std::abs(chapterStart(1) - 1.0) < 0.01 && std::abs(chapterEnd(1) - 2.5) < 0.01 && chapterTitle(1) == "Intro, part 1" &&
              std::abs(chapterStart(2) - 2.5) < 0.01 && std::abs(chapterEnd(2) - 4.0) < 0.05 && chapterTitle(2) == "Main",
          "markers become named chapters at their exact times (a Start chapter covers the time before the first)");
    const QString csvPath = dir + "/markers.csv";
    QString message;
    CHECK(h.exportMarkers(csvPath, &message), "markers export to CSV");
    QFile csv(csvPath);
    QStringList lines;
    if (csv.open(QIODevice::ReadOnly)) lines = QString::fromUtf8(csv.readAll()).split("\r\n", Qt::SkipEmptyParts);
    std::printf("[MARKERS CSV] %s\n", qPrintable(lines.join(" / ")));
    CHECK(lines.size() == 3 && lines[0] == "Marker Name,Description,In,Out,Duration,Color" &&
              lines[1].startsWith("\"Intro, part 1\",,00:00:01:00,00:00:01:00,00:00:00:00,") &&
              lines[2].startsWith("Main,\"the \"\"good\"\" take\",00:00:02:15"),
          "CSV rows with quoting and timecode");
    h.markSaved();
    pass("Export presets, chapters from markers and markers as CSV");
}

// Duplicate frame markers, Delete Empty Tracks, Shift-snapping playhead.
static void testDuplicatesAndTracks(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    v1.clips.push_back(clip(media.tone, "u1", 0.0, 3.0, 0.0));
    v1.clips.push_back(clip(media.tone, "u2", 1.0, 2.0, 4.0)); // source 1..3 repeats u1's
    TimelineTrack v2 = track(2);
    TimelineTrack a1 = track(3, TimelineTrackType::Audio);
    TimelineTrack a2 = track(4, TimelineTrackType::Audio);
    CHECK(h.openProject(writeProjectFile(dir + "/duplicates.json", {v1, v2, a1, a2})), "open");
    h.pump(80);
    Timeline* tl = h.timeline();
    auto* toggle = h.window().findChild<QAction*>("duplicateFramesAction");
    CHECK(toggle != nullptr, "View > Show Duplicate Frame Markers exists");
    if (!toggle || !tl) return;
    tl->setDuration(8.0);
    tl->zoomFit(900);
    if (toggle->isChecked()) toggle->setChecked(false);
    h.pump(30);
    const QRect u1 = tl->clipRect(0, Project::instance().getTracks()[0].clips[0]);
    const QImage plain = tl->grab().toImage();
    toggle->setChecked(true);
    h.pump(40);
    const QImage striped = tl->grab().toImage();
    const auto at = [&](const QImage& image, double t) { return image.pixelColor(h.timeX(t), u1.bottom() - 1); };
    const QColor before = at(plain, 2.0);
    const QColor marked = at(striped, 2.0);
    std::printf("[DUPES] at 2.0 s before (%d,%d,%d), marked (%d,%d,%d); at 0.5 s unchanged: %d\n", before.red(), before.green(),
                before.blue(), marked.red(), marked.green(), marked.blue(), at(plain, 0.5) == at(striped, 0.5) ? 1 : 0);
    const QColor stripe("#FF4F91");
    CHECK(tl->duplicateFramesShown() && marked == stripe && before != stripe && at(striped, 0.5) != stripe,
          "the stripe marks only the repeated footage (1..3 s of the first clip)");
    toggle->setChecked(false);

    auto* deleteEmpty = h.window().findChild<QAction*>("deleteEmptyTracksAction");
    CHECK(deleteEmpty != nullptr, "Sequence > Delete Empty Tracks exists");
    if (deleteEmpty) {
        deleteEmpty->trigger();
        h.pump(30);
        const auto& tracks = Project::instance().getTracks();
        CHECK(tracks.size() == 2 && tracks[0].type == TimelineTrackType::Video && tracks[1].type == TimelineTrackType::Audio,
              "empty tracks are removed (one audio track is kept)");
        h.undo()->trigger();
        h.pump(30);
        CHECK(Project::instance().getTracks().size() == 4, "undo restores them");
    }

    // Shift-drag on the ruler snaps the playhead to the cut at 4.0 s.
    const QPoint from(h.timeX(1.0), 10);
    const QPoint nearCut(h.timeX(4.0) + 3, 10);
    h.drag(tl, from, nearCut, Qt::ShiftModifier);
    h.pump(30);
    CHECK(std::abs(h.playhead() - 4.0) < 1e-6, "Shift-scrubbing snaps the playhead to an edit");
    h.markSaved();
    pass("Duplicate frame markers, Delete Empty Tracks and the snapping playhead");
}

// DeNoise from the Audio Track Mixer: the noise in the pauses of a voice clip
// goes down, heard by playback and written by export, in sync with the picture.
static void testDeNoiseEditor(EditorHarness& h, const QString& dir, const Media& media) {
    constexpr int kRate = 48000;
    const auto voiceAt = [](double t) {
        const bool speaking = (t >= 0.5 && t < 1.2) || (t >= 2.6 && t < 3.3) || (t >= 4.6 && t < 5.3);
        if (!speaking) return 0.0;
        double voice = 0.0;
        for (int k = 1; k <= 20; ++k) voice += 0.25 / k * std::sin(2.0 * 3.14159265358979 * 150.0 * k * t + k);
        return 0.6 * voice;
    };
    std::vector<double> voice(static_cast<size_t>(6 * kRate));
    for (size_t f = 0; f < voice.size(); ++f) voice[f] = voiceAt(static_cast<double>(f) / kRate);
    uint32_t seed = 99;
    const auto noise = [&seed]() { // uniform white noise, RMS 0.01 (-40 dBFS)
        seed = seed * 1664525u + 1013904223u;
        return (static_cast<double>(seed) / 4294967296.0 * 2.0 - 1.0) * 0.01 * std::sqrt(3.0);
    };
    const QString noisy = writeFloatWav(dir + "/noisy_voice.wav", kRate, 6.0, [&](double t) {
        const size_t frame = std::min(voice.size() - 1, static_cast<size_t>(std::llround(t * kRate)));
        return static_cast<float>(voice[frame] + noise());
    });
    TimelineTrack v1 = track(1);
    v1.clips.push_back(clip(media.flash, "pic", 0.0, 6.0, 0.0));
    TimelineTrack a1 = track(2, TimelineTrackType::Audio);
    a1.clips.push_back(clip(noisy, "voice", 0.0, 6.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/denoise.json", {v1, a1})), "open");
    h.pump(80);
    AudioMixerPanel* mixer = h.audioMixer();
    if (!mixer) return;
    h.audioMixerDock()->show();
    h.audioMixerDock()->raise();
    h.pump(40);
    bool seen = false;
    h.setDialogHandler([&](QWidget* modal) {
        if (modal->objectName() != "audioEffectsDialog") return false;
        if (seen) return true;
        seen = true;
        auto* types = modal->findChild<QComboBox*>("fxType");
        auto* add = modal->findChild<QPushButton*>("fxAdd");
        if (types && add) {
            types->setCurrentIndex(types->findData("denoise"));
            add->click();
            if (auto* reduction = modal->findChild<QDoubleSpinBox*>("fxParam_reduction")) reduction->setValue(20.0);
        }
        QTimer::singleShot(150, modal, [modal] {
            const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
            if (!shots.isEmpty()) {
                QDir().mkpath(shots);
                modal->grab().save(shots + "/audio_denoise_dialog.png");
            }
            static_cast<QDialog*>(modal)->accept();
        });
        return true;
    });
    if (QToolButton* button = mixer->effectsButton(1)) button->click();
    h.setDialogHandler({});
    h.pump(30);
    auto& tracks = Project::instance().getTracks();
    CHECK(seen && tracks[1].audioEffects.size() == 1 && tracks[1].audioEffects[0].type == "denoise" &&
              std::abs(AudioEffects::value(tracks[1].audioEffects[0], "reduction") - 20.0) < 1e-9,
          "DeNoise is added from the track's FX button with a 20 dB reduction");
    const AudioBusConfig buses = h.audibleBuses();
    CHECK(buses.trackEffects.size() > 1 && buses.trackEffects[1] == tracks[1].audioEffects, "playback runs DeNoise on the track");

    // Pause noise and voice level (left channel), and the voice's offset
    // from where it belongs (cross-correlation with the clean voice).
    const auto windowRms = [](const float* stereo, size_t frames, double from, double to) {
        double sum = 0.0;
        size_t count = 0;
        for (size_t f = static_cast<size_t>(from * kRate); f < std::min(frames, static_cast<size_t>(to * kRate)); ++f) {
            sum += static_cast<double>(stereo[f * 2]) * stereo[f * 2];
            ++count;
        }
        return std::sqrt(sum / std::max<size_t>(1, count));
    };
    const auto pauses = [&](const float* stereo, size_t frames) {
        return std::sqrt(0.5 * (std::pow(windowRms(stereo, frames, 1.45, 2.45), 2.0) + std::pow(windowRms(stereo, frames, 3.55, 4.45), 2.0)));
    };
    const auto lagOf = [&](const float* stereo, size_t frames) {
        int bestLag = 0;
        double best = -1e300;
        for (int lag = -240; lag <= 240; ++lag) {
            double sum = 0.0;
            for (int f = static_cast<int>(2.65 * kRate); f < static_cast<int>(3.25 * kRate); ++f) {
                if (f + lag < 0 || static_cast<size_t>(f + lag) >= frames) continue;
                sum += stereo[static_cast<size_t>(f + lag) * 2] * voice[static_cast<size_t>(f)];
            }
            if (sum > best) {
                best = sum;
                bestLag = lag;
            }
        }
        return bestLag;
    };
    std::vector<float> dry;
    std::vector<float> wet;
    AudioEngine::renderOffline(AudioTimeline::build(tracks), kRate, 0.0, kRate * 6, dry);
    AudioEngine::renderOffline(AudioTimeline::build(tracks), kRate, 0.0, kRate * 6, wet, 1.0f, &buses);
    const double pauseDrop = 20.0 * std::log10(pauses(wet.data(), wet.size() / 2) / pauses(dry.data(), dry.size() / 2));
    const double voiceChange = 20.0 * std::log10(windowRms(wet.data(), wet.size() / 2, 2.7, 3.2) / windowRms(dry.data(), dry.size() / 2, 2.7, 3.2));
    const int playbackLag = lagOf(wet.data(), wet.size() / 2);
    std::printf("[DENOISE] playback: pauses %+.1f dB, voice %+.2f dB, voice offset %d frames\n", pauseDrop, voiceChange, playbackLag);
    CHECK(pauseDrop < -17.5 && std::abs(voiceChange) < 1.0 && playbackLag == 0,
          "playback: the noise in the pauses drops by about the set 20 dB, the voice keeps its level and timing");

    const QString outDir = dir + "/exports";
    QDir().mkpath(outDir);
    ExportRequest request;
    request.encoder = ExportEncoder::X264;
    request.output = outDir + "/denoise.mp4";
    h.setMarks(-1.0, -1.0);
    runExport(h, request);
    QByteArray pcm;
    CHECK(QFileInfo::exists(request.output) && ffmpeg({"-i", request.output, "-vn", "-ac", "2", "-ar", "48000", "-f", "f32le", "-"}, &pcm),
          "export written and decoded");
    const auto* exported = reinterpret_cast<const float*>(pcm.constData());
    const size_t exportedFrames = static_cast<size_t>(pcm.size()) / 8;
    const double exportDrop = 20.0 * std::log10(pauses(exported, exportedFrames) / pauses(dry.data(), dry.size() / 2));
    const int exportLag = lagOf(exported, exportedFrames);
    std::printf("[DENOISE] export (AAC): pauses %+.1f dB, voice offset %d frames\n", exportDrop, exportLag);
    CHECK(exportDrop < -17.0 && std::abs(exportLag) <= 48, "the export has the noise reduced too, with the voice in sync (within 1 ms)");

    h.undo()->trigger();
    h.pump(20);
    CHECK(tracks[1].audioEffects.empty() && h.audibleBuses().trackEffects.size() > 1 && h.audibleBuses().trackEffects[1].empty(),
          "undo removes DeNoise from the track and from playback");
    if (auto* inspector = h.window().findChild<QDockWidget*>("panelInspector")) inspector->raise();
    h.markSaved();
    pass("DeNoise: adaptive noise reduction on a track, in playback and export");
}

// Effect Controls keyframes: a lane of diamonds per property; click selects,
// drag moves (snapping to the playhead), right-click sets Premiere's
// Temporal Interpolation (Ease In, Ease Out, Hold...), Delete removes. The
// eased values drive the clip, every command is one undo step, all saved.
static void testKeyframeInterpolationEditor(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v1 = track(1);
    v1.clips.push_back(clip(media.tone, "anim", 0.0, 4.0, 0.0));
    CHECK(h.openProject(writeProjectFile(dir + "/keys.json", {v1})), "open");
    h.pump(80);
    MotionPanel* panel = h.motionPanel();
    QDockWidget* dock = h.effectControlsDock();
    if (!panel || !dock) return;
    dock->show();
    dock->raise();
    h.selectClip(0, 0);
    h.scrub(0.0);
    h.pump(80);
    auto* positionX = h.window().findChild<QDoubleSpinBox*>("motion_positionX");
    auto* stopwatch = h.window().findChild<QToolButton*>("motionStopwatch_positionX");
    QWidget* lane = panel->laneWidget(ClipTransform::PositionX);
    CHECK(positionX && stopwatch && lane && lane->isVisible() && lane->width() > 40, "Effect Controls shows a keyframe lane beside Position X");
    if (!positionX || !stopwatch || !lane) return;
    const auto curve = [] { return Project::instance().getTracks()[0].clips[0].transform.curves[ClipTransform::PositionX]; };
    const auto lastStep = [] { return AppState::instance().undoStepNames().value(AppState::instance().undoStepNames().size() - 1); };
    const auto interpolationOf = [&](double time) {
        const AnimationCurve now = curve();
        const int index = now.indexAt(time, 0.0005);
        KeyframeInterpolation command = KeyframeInterpolation::Count;
        if (index < 0 || !now.describe(static_cast<size_t>(index), command)) return QString("?");
        return QString::fromLatin1(AnimationCurve::commandName(command));
    };
    // 0.5 (centre) at 0 s, 0.75 at 2 s.
    stopwatch->click();
    h.pump(20);
    h.scrub(2.0);
    h.pump(40);
    positionX->setValue(640 * 0.75);
    h.pump(40);
    CHECK(curve().getKeyframes().size() == 2 && std::abs(curve().evaluate(1.0) - 0.625) < 1e-9,
          "two Position X keyframes, linear between them (0.625 half-way)");

    QStringList menuItems;
    const auto chooseFromMenu = [&](const QString& item) {
        menuItems.clear();
        h.setPopupHandler([&menuItems, item](QWidget* popup) {
            auto* menu = qobject_cast<QMenu*>(popup);
            if (!menu || menu->objectName() != "motionKeyMenu") return false;
            QAction* chosen = nullptr;
            for (QAction* action : menu->actions()) {
                if (action->text().isEmpty()) continue;
                menuItems << action->text() + (action->isChecked() ? "*" : "");
                if (action->text() == item) chosen = action;
            }
            if (chosen) chosen->trigger();
            menu->close();
            return true;
        });
    };
    h.click(lane, panel->lanePoint(ClipTransform::PositionX, 2.0));
    h.pump(20);
    CHECK(panel->selectedKeys().size() == 1 && std::abs(panel->selectedKeys()[0].second - 2.0) < 1e-6, "a click selects the keyframe's diamond");
    chooseFromMenu("Ease In");
    h.rightClick(lane, panel->lanePoint(ClipTransform::PositionX, 2.0));
    h.setPopupHandler({});
    h.pump(30);
    std::printf("[KEYS] menu: %s\n", qPrintable(menuItems.join(" | ")));
    CHECK(menuItems.contains("Linear*") && menuItems.contains("Bezier") && menuItems.contains("Auto Bezier") &&
              menuItems.contains("Hold") && menuItems.contains("Ease In") && menuItems.contains("Ease Out") &&
              menuItems.contains("Delete Keyframe"),
          "right-click offers Linear (checked), Bezier, Auto Bezier, Hold, Ease In, Ease Out and Delete");
    CHECK(interpolationOf(2.0) == "Ease In" && std::abs(curve().evaluate(1.0) - 0.65625) < 1e-9 && lastStep() == "Keyframes: Ease In",
          "Ease In: the clip slows into the keyframe (0.65625 half-way), one undo step");
    h.scrub(1.0);
    h.pump(30);
    CHECK(std::abs(positionX->value() - 0.65625 * 640) < 0.06, "Effect Controls shows the eased value at the playhead (420 px)");

    h.click(lane, panel->lanePoint(ClipTransform::PositionX, 0.0));
    chooseFromMenu("Ease Out");
    h.rightClick(lane, panel->lanePoint(ClipTransform::PositionX, 0.0));
    h.setPopupHandler({});
    h.pump(30);
    const double quarter = curve().evaluate(0.5);
    CHECK(interpolationOf(0.0) == "Ease Out" && interpolationOf(2.0) == "Ease In" && std::abs(curve().evaluate(1.0) - 0.625) < 1e-9 &&
              std::abs(quarter - 0.5390625) < 1e-9,
          "Ease Out on the first keyframe: an S-curve (0.625 half-way, 0.5391 at a quarter), the Ease In kept");

    // Drag the 2 s keyframe to the playhead at 3 s: it snaps there exactly.
    h.scrub(3.0);
    h.pump(30);
    h.drag(lane, panel->lanePoint(ClipTransform::PositionX, 2.0), panel->lanePoint(ClipTransform::PositionX, 3.0) + QPoint(3, 0));
    h.pump(30);
    const auto keysNow = curve().getKeyframes();
    std::printf("[KEYS] after the drag: %zu keys, second at %.6f s\n", keysNow.size(), keysNow.size() > 1 ? keysNow[1].time : -1.0);
    CHECK(keysNow.size() == 2 && std::abs(keysNow[1].time - 3.0) < 1e-9 && interpolationOf(3.0) == "Ease In" && lastStep() == "Move keyframe",
          "dragging a diamond moves the keyframe, snapping to the playhead (3.000 s), keeping its Ease In");

    const QString saved = dir + "/keys_saved.json";
    CHECK(h.saveProjectTo(saved) && h.openProject(saved), "save and reopen");
    h.pump(60);
    h.selectClip(0, 0);
    h.scrub(1.5);
    h.pump(60);
    lane = panel->laneWidget(ClipTransform::PositionX);
    CHECK(interpolationOf(0.0) == "Ease Out" && interpolationOf(3.0) == "Ease In" && std::abs(curve().evaluate(1.5) - 0.625) < 1e-9,
          "Ease Out and Ease In survive saving and reopening");

    // Ctrl-click both keyframes, Hold on both from the menu.
    h.click(lane, panel->lanePoint(ClipTransform::PositionX, 0.0));
    h.clickWith(lane, panel->lanePoint(ClipTransform::PositionX, 3.0), Qt::ControlModifier);
    h.pump(20);
    CHECK(panel->selectedKeys().size() == 2, "Ctrl-click adds a second keyframe to the selection");
    chooseFromMenu("Hold");
    h.rightClick(lane, panel->lanePoint(ClipTransform::PositionX, 3.0));
    h.setPopupHandler({});
    h.pump(30);
    CHECK(interpolationOf(0.0) == "Hold" && interpolationOf(3.0) == "Hold" && std::abs(curve().evaluate(2.9) - 0.5) < 1e-9,
          "Hold on both: the value stays at 0.5 until the next keyframe");

    // Delete removes the selected keyframe; undo brings it back.
    h.click(lane, panel->lanePoint(ClipTransform::PositionX, 3.0));
    h.keyPress(lane, Qt::Key_Delete);
    h.pump(30);
    CHECK(curve().getKeyframes().size() == 1 && lastStep() == "Delete keyframe", "Delete removes the selected keyframe (one undo step)");
    h.undo()->trigger();
    h.pump(30);
    CHECK(curve().getKeyframes().size() == 2 && interpolationOf(3.0) == "Hold", "undo restores it with its interpolation");
    h.undo()->trigger();
    h.pump(30);
    CHECK(interpolationOf(0.0) == "Ease Out" && interpolationOf(3.0) == "Ease In", "undo restores Ease Out and Ease In");

    // A richer set for the screenshot: Auto Bezier on Scale, Hold on Opacity.
    {
        ProjectClip& anim = Project::instance().getTracks()[0].clips[0];
        AnimationCurve& scale = anim.transform.curves[ClipTransform::Scale];
        scale.clear();
        scale.insertKeyframe(0.5, 80.0);
        scale.insertKeyframe(1.7, 120.0);
        scale.insertKeyframe(3.2, 90.0);
        for (size_t i = 0; i < 3; ++i) scale.applyInterpolation(i, KeyframeInterpolation::AutoBezier);
        AnimationCurve& opacity = anim.transform.curves[ClipTransform::Opacity];
        opacity.clear();
        opacity.insertKeyframe(1.0, 100.0);
        opacity.insertKeyframe(2.5, 40.0);
        opacity.applyInterpolation(0, KeyframeInterpolation::Hold);
        h.scrub(1.25);
        h.refreshMotionPanel();
        panel->setSelectedKeys({{ClipTransform::PositionX, 3.0}});
        h.pump(80);
        const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
        if (!shots.isEmpty()) {
            // At a typical Effect Controls width (floated for the picture).
            QDir().mkpath(shots);
            dock->setFloating(true);
            dock->resize(760, 470);
            h.pump(150);
            panel->grab().save(shots + "/effect_controls_keyframes.png");
            dock->setFloating(false);
            h.pump(60);
        }
    }
    h.markSaved();
    pass("Keyframe interpolation: Ease In / Ease Out / Hold / Auto Bezier from the Effect Controls lanes");
}

static void testNamesColorsMarkers(EditorHarness& h, const QString& dir, const Media& media) {
    TimelineTrack v = track(1);
    TimelineTrack a = track(2, TimelineTrackType::Audio);
    ProjectClip video = clip(media.tone, "v", 0.0, 3.0, 0.0);
    ProjectClip audio = clip(media.tone, "va", 0.0, 3.0, 0.0);
    video.linkId = audio.linkId = "L1";
    v.clips.push_back(video);
    v.clips.push_back(clip(media.flash, "w", 0.0, 2.0, 4.0));
    a.clips.push_back(audio);
    CHECK(h.openProject(writeProjectFile(dir + "/names.json", {v, a})), "open");
    Timeline* tl = h.timeline();
    auto& tracks = Project::instance().getTracks();
    const auto findClip = [&](const std::string& id) -> ProjectClip* {
        for (auto& t : Project::instance().getTracks()) {
            for (auto& c : t.clips) {
                if (c.id == id) return &c;
            }
        }
        return nullptr;
    };
    h.pump(150);

    // Track name: double-click the header name, type, Enter. Esc cancels.
    const std::string oldName = tracks[0].name;
    h.doubleClick(tl, h.trackNamePoint(0));
    auto* editor = tl->findChild<QLineEdit*>("trackRenameEditor");
    CHECK(editor && editor->isVisible() && tl->renamingTrack(), "double-click opens the inline name editor");
    if (editor) {
        editor->setText("Interview");
        h.keyPress(editor, Qt::Key_Return);
        h.pump(50);
    }
    CHECK(tracks[0].name == "Interview" && !tl->renamingTrack(), "Enter renames the track");
    h.undo()->trigger();
    h.pump(50);
    CHECK(Project::instance().getTracks()[0].name == oldName, "undo restores the name");
    h.redoAction()->trigger();
    h.pump(50);
    CHECK(Project::instance().getTracks()[0].name == "Interview", "redo renames again");
    h.doubleClick(tl, h.trackNamePoint(0));
    if (editor) {
        editor->setText("Discard me");
        h.keyPress(editor, Qt::Key_Escape);
        h.pump(50);
    }
    CHECK(Project::instance().getTracks()[0].name == "Interview" && !tl->renamingTrack(), "Esc cancels the rename");

    // Track colour: the header strip and the clips without a label of their own.
    h.setTrackColor(0, "#29D698");
    CHECK(Project::instance().getTracks()[0].color == "#29D698", "track colour set");
    h.pump(100);
    tl->setSelection({}, std::string());
    const Timeline::Thumbnails thumbnailMode = tl->thumbnailMode();
    const QRect wRect = tl->clipRect(0, Project::instance().getTracks()[0].clips[1]);
    // Without thumbnails the body is a tint of the colour; with them, the
    // name band at the top carries it.
    tl->setThumbnailMode(Timeline::Thumbnails::Off);
    tl->repaint();
    const QColor body = tl->grab().toImage().pixelColor(wRect.center().x(), wRect.bottom() - 3);
    tl->setThumbnailMode(Timeline::Thumbnails::Continuous);
    tl->repaint();
    const QColor band = tl->grab().toImage().pixelColor(wRect.right() - 10, wRect.top() + 4);
    tl->setThumbnailMode(thumbnailMode);
    std::printf("[NAMES] unlabelled clip on a Caribbean track: body %d,%d,%d, name band over thumbnails %d,%d,%d\n",
                body.red(), body.green(), body.blue(), band.red(), band.green(), band.blue());
    CHECK(body.green() > body.red() + 15 && body.green() > body.blue(), "clips take the track colour");
    CHECK(band.green() > band.red() + 30 && band.green() > band.blue(), "with thumbnails, the name band shows the colour");

    // Clip labels apply to the selection (with its linked partner).
    h.click(tl, h.clipPoint(0, 0));
    h.pump(50);
    h.setClipLabel("#F76FA4");
    CHECK(findClip("v")->label == "#F76FA4" && findClip("va")->label == "#F76FA4" && findClip("w")->label.empty(),
        "label applies to the clip and its linked partner");
    h.selectLabelGroup(0, 0);
    CHECK(tl->selectedClips() == std::set<std::string>({"v", "va"}), "Select Label Group finds the same label");
    h.undo()->trigger();
    h.pump(50);
    CHECK(findClip("v")->label.empty(), "undo removes the label");
    h.redoAction()->trigger();
    h.pump(50);

    // Markers: M adds a numbered one; M on it opens the dialog.
    h.addMarker(1.0);
    h.addMarker(2.5);
    auto& markers = Project::instance().getMarkers();
    CHECK(markers.size() == 2 && markers[0].name == "Marker 1" && markers[1].name == "Marker 2", "markers added and numbered");
    h.setDialogHandler([](QWidget* widget) {
        if (widget->objectName() != "markerDialog") return false;
        auto* dialog = qobject_cast<QDialog*>(widget);
        auto* name = widget->findChild<QLineEdit*>("markerName");
        auto* color = widget->findChild<QComboBox*>("markerColor");
        auto* comment = widget->findChild<QPlainTextEdit*>("markerComment");
        if (!dialog || !name || !color || !comment) return false;
        name->setText("Intro");
        color->setCurrentIndex(color->findText("Mango"));
        comment->setPlainText("Cold open starts here");
        dialog->accept();
        return true;
    });
    h.addMarker(1.0); // an existing marker: opens its dialog
    h.pump(100);
    h.setDialogHandler(nullptr);
    CHECK(markers.size() == 2 && markers[0].name == "Intro" && markers[0].color == "#EDA63B" &&
          markers[0].comment == "Cold open starts here", "the marker dialog names, colours and comments it");
    h.scrub(0.0);
    h.jumpToMarker(1);
    CHECK(std::abs(h.playhead() - 1.0) < 1e-6, "next marker");
    h.jumpToMarker(1);
    CHECK(std::abs(h.playhead() - 2.5) < 1e-6, "next marker again");
    h.jumpToMarker(-1);
    CHECK(std::abs(h.playhead() - 1.0) < 1e-6, "previous marker");

    // Drag a marker on the ruler (Ctrl: no snapping); click jumps to it.
    const QPoint from = h.markerPoint(markers[1]);
    const QPoint to(h.timeX(3.5), from.y());
    h.drag(tl, from, to, Qt::ControlModifier);
    h.pump(50);
    CHECK(std::abs(markers[1].time - 3.5) < 0.1, qPrintable(QString("marker dragged to %1 s").arg(markers[1].time)));
    h.undo()->trigger();
    h.pump(50);
    CHECK(std::abs(Project::instance().getMarkers()[1].time - 2.5) < 1e-9, "undo moves the marker back");
    h.scrub(0.0);
    h.click(tl, h.markerPoint(Project::instance().getMarkers()[1]));
    h.pump(50);
    CHECK(std::abs(h.playhead() - 2.5) < 1e-6 && tl->selectedMarker() == Project::instance().getMarkers()[1].id,
        "a click selects the marker and moves the playhead to it");
    h.keyPress(tl, Qt::Key_Delete);
    h.pump(50);
    CHECK(Project::instance().getMarkers().size() == 1 && findClip("v") != nullptr, "Delete removes the selected marker, not clips");
    h.undo()->trigger();
    h.pump(50);
    CHECK(Project::instance().getMarkers().size() == 2, "undo restores the marker");

    // Mask colours cycle; a copy gets its own; the colour can be changed.
    h.selectClip(0, 0);
    h.addMask(MaskShapeType::Rectangle, 0.3, 0.5, 0.5, 1.0);
    h.addMask(MaskShapeType::Ellipse, 0.7, 0.5, 0.4, 0.6);
    const auto& masks = findClip("v")->masks;
    CHECK(masks.size() == 2 && !masks[0].color.empty() && !masks[1].color.empty() && masks[0].color != masks[1].color,
        "each new mask gets its own colour");
    h.duplicateSelectedMask();
    CHECK(masks.size() == 3 && masks[2].color != masks[1].color, "a duplicated mask gets a new colour");
    h.setMaskColor("#3C3CFF");
    CHECK(findClip("v")->masks.back().color == "#3C3CFF", "mask colour changed");
    h.undo()->trigger();
    h.pump(50);
    CHECK(findClip("v")->masks.back().color != "#3C3CFF", "undo restores the mask colour");

    // Effects can be renamed; Active Effects shows the name.
    h.selectClip(0, 0);
    h.applyEffect("solarize");
    h.pump(100);
    const auto effectId = [&] {
        for (const auto& e : findClip("v")->effects) {
            if (e.pluginId == "solarize") return QString::fromStdString(e.instanceId);
        }
        return QString();
    }();
    h.setDialogHandler([](QWidget* widget) {
        auto* input = qobject_cast<QInputDialog*>(widget);
        if (!input) return false;
        input->setTextValue("Glow Pass");
        input->accept();
        return true;
    });
    h.renameEffect(effectId);
    h.pump(100);
    h.setDialogHandler(nullptr);
    CHECK(findClip("v")->effects.back().name == "Glow Pass" && h.activeEffectsText().contains("Glow Pass →"),
        qPrintable("renamed effect listed by its name: " + h.activeEffectsText()));

    // Everything survives save and reopen.
    const QString path = dir + "/names_saved.json";
    CHECK(Project::instance().save(path.toStdString()), "save");
    CHECK(h.openProject(path), "reopen");
    const auto& reopened = Project::instance().getTracks();
    CHECK(reopened[0].name == "Interview" && reopened[0].color == "#29D698", "track name and colour reopened");
    CHECK(findClip("v")->label == "#F76FA4" && findClip("v")->effects.back().name == "Glow Pass", "clip label and effect name reopened");
    CHECK(findClip("v")->masks.size() == 3 && !findClip("v")->masks[0].color.empty(), "mask colours reopened");
    CHECK(Project::instance().getMarkers().size() == 2 && Project::instance().getMarkers()[0].name == "Intro" &&
          Project::instance().getMarkers()[0].color == "#EDA63B", "markers reopened");

    // Opt-in screenshots of the timeline and the Masks panel.
    const QString shots = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        h.selectClip(0, 0);
        h.scrub(1.6);
        h.pump(300);
        tl->setDuration(7.0);
        tl->zoomFit(900);
        tl->repaint();
        tl->grab(QRect(0, 0, 1000, Timeline::kRulerHeight + 140)).save(shots + "/timeline_names_colors.png");
        if (auto* dock = h.window().findChild<QDockWidget*>("panelMasks")) {
            dock->show();
            dock->raise();
            h.pump(200);
            dock->grab().save(shots + "/masks_colors.png");
        }
        std::printf("screenshots saved to %s\n", qPrintable(shots));
    }
    h.markSaved();
    pass("Track names and colours, clip labels, mask colours, effect names and markers");
}

static void testModelClasses(EditorHarness& h, const QStringList& paths) {
    auto* dock = h.window().findChild<QDockWidget*>("panelDetect");
    auto* combo = h.window().findChild<QComboBox*>("yoloModelCombo");
    auto* classes = h.window().findChild<QListWidget*>("detectionClassList");
    auto* search = h.window().findChild<QLineEdit*>("detectionClassFilterEdit");
    CHECK(dock && combo && classes && search, "Detect controls exist");
    if (!dock || !combo || !classes || !search) return;
    dock->show();
    dock->raise();
    auto* pages = h.window().findChild<QTabWidget*>("analysisPages");
    CHECK(pages && pages->tabText(1) == "Subjects", "subject review page exists");
    if (pages) pages->setCurrentIndex(1);
    for (const auto& path : paths) {
        const auto tensorInfo = YoloModel::inspect(path.toStdString());
        std::printf("[TENSORS] %s\n", tensorInfo.tensorSummary().c_str());
        CHECK(!tensorInfo.inputs.empty() && !tensorInfo.outputs.empty(), "real model tensors discovered");
        const auto expected = tensorInfo.classNames;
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
        // A fixed-shape export (images[1,3,640,640]) only runs at its own size:
        // the resolution menu must not offer sizes that cannot work.
        if (auto* sizes = h.window().findChild<QComboBox*>("yoloInputSize")) {
            const auto& dims = tensorInfo.inputs.front().dimensions;
            const auto numeric = [](const std::string& d) {
                return !d.empty() && d.find_first_not_of("0123456789") == std::string::npos;
            };
            const bool fixed = dims.size() == 4 && numeric(dims[2]) && numeric(dims[3]);
            const auto* model = qobject_cast<QStandardItemModel*>(sizes->model());
            for (int row = 1; row < sizes->count() && model && fixed; ++row) {
                const bool usable = sizes->itemData(row).toInt() == std::stoi(dims[2]);
                CHECK(model->item(row)->isEnabled() == usable,
                    qPrintable(QString("fixed-size model: %1 is %2").arg(sizes->itemText(row), usable ? "offered" : "disabled")));
            }
            if (fixed) {
                CHECK(sizes->itemText(0).contains(QString::fromStdString("fixed " + dims[2])),
                    qPrintable("Automatic names the fixed size: " + sizes->itemText(0)));
            }
            std::printf("[INFO] resolution menu: %s\n", qPrintable(sizes->itemText(0)));
        }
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

// Opt-in offline benchmark, independent of the playback or export clock.
static int benchmarkSubjects(const QString& source, const QString& output) {
    QFile file(output);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return 2;
    QTextStream csv(&file);
    csv << "model,backend,load_ms,height,pass,second,pts,decode_ms,detect_ms,mask_ms,objects,people,outlines,ids,ram_bytes\n";
    QStringList models = qEnvironmentVariable("Z_TEST_YOLO_MODELS").split(';', Qt::SkipEmptyParts);
    models << QString();
    for (const auto& path : models) {
        Detector detector;
        QElapsedTimer timer;
        timer.start();
        std::string error;
        if (!path.isEmpty() && !detector.setYoloModel(path.toStdString(), &error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 3;
        }
        const auto loadMs = timer.elapsed();
        const auto model = path.isEmpty() ? QString("regions") : QFileInfo(path).completeBaseName();
        for (const auto& video : source.split(';', Qt::SkipEmptyParts)) {
            VideoDecoder decoder;
            if (!decoder.openFile(video.toStdString(), false, false)) return 4;
            decoder.setSequentialScan(true);
            const double start = decoder.getDuration() > 341 ? 338.0 : 0.0;
            for (int pass = 0; pass < 2; ++pass) {
                detector.reset();
                DecodedVideoFrame frame;
                for (int i = 0; i < 30; ++i) {
                    const double time = start + i / 15.0;
                    timer.restart();
                    if (!decoder.decodeFrameAt(time, frame)) return 5;
                    const auto decoded = timer.nsecsElapsed();
                    const auto boxes = detector.detectFrame(frame, true);
                    const auto detected = timer.nsecsElapsed();
                    auto mask = Detector::buildMaskFromBoxes(frame.width, frame.height, boxes, 0, DetectionShape::Segmentation);
                    const auto masked = timer.nsecsElapsed();
                    int people = 0, outlines = 0;
                    QStringList ids;
                    for (const auto& box : boxes) {
                        if (box.label == "person") {
                            ++people;
                            ids << QString::number(box.trackId);
                        }
                        if (box.outlineIsSemantic) ++outlines;
                    }
                    const auto backend = QString::fromStdString(detector.status()).section(':', 0, 0);
                    csv << model << ',' << backend << ',' << loadMs << ',' << frame.height << ',' << pass << ','
                        << time << ',' << frame.timestamp << ',' << decoded / 1e6 << ',' << (detected-decoded) / 1e6 << ','
                        << (masked-detected) / 1e6 << ',' << boxes.size() << ',' << people << ',' << outlines << ','
                        << ids.join('|') << ',' << privateBytes() << '\n';
                    if (pass == 0 && frame.height == 720 && i % 10 == 0 && model.contains("seg")) {
                        QImage rgb(frame.rgbData.data(), frame.width, frame.height, frame.width * 3, QImage::Format_RGB888);
                        QImage image = rgb.copy();
                        QPainter painter(&image);
                        painter.setPen(QPen(QColor(255,70,142), 2));
                        painter.setBrush(QColor(255,70,142,60));
                        for (const auto& box : boxes) {
                            QPolygonF poly;
                            for (const auto& p : box.outline) poly << QPointF(p.x * frame.width, p.y * frame.height);
                            painter.drawPolygon(poly);
                        }
                        painter.end();
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
                        image.flipped(Qt::Vertical).save(output + QString(".%1.png").arg(i));
#else
                        image.mirrored(false, true).save(output + QString(".%1.png").arg(i));
#endif
                    }
                }
                csv.flush();
                std::printf("[AI] %s %d pass %d complete\n", qPrintable(model), decoder.getHeight(), pass);
                std::fflush(stdout);
            }
        }
    }
    return 0;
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

    if (argc == 4 && QString(argv[1]) == "--bench-subjects") {
        return benchmarkSubjects(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]));
    }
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
    if (wants("models") || wants("maskmodes")) {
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
        if (wants("pages")) testScanPages();
        if (wants("vfr")) testVariableRate(h, dir);
        if (wants("models") && !modelPaths.isEmpty()) testModelClasses(h, modelPaths);
        if (wants("maskmodes")) {
            const QString footage = qEnvironmentVariable("Z_MASK_FOOTAGE");
            if (footage.isEmpty() || modelPaths.isEmpty() || !QFileInfo::exists(footage)) {
                std::printf("[SKIP] testTrackedMaskModes: set Z_MASK_FOOTAGE and Z_TEST_YOLO_MODELS\n");
            } else {
                testTrackedMaskModes(h, dir, QFileInfo(footage).absoluteFilePath(), modelPaths.front());
            }
        }
        if (wants("scan")) testClipScan(h, dir);
        if (wants("long")) {
            for (const auto& file : qEnvironmentVariable("Z_SCAN_MEDIA").split(';', Qt::SkipEmptyParts))
                measureAnalysis(h, dir, file, qEnvironmentVariable("Z_SCAN_SECONDS", "20").toDouble());
        }
#ifdef Z_HAS_OPENCV_DNN
        if (wants("point")) testPointMotion(h, dir);
#endif
        if (wants("autosave")) testAutosave(h, dir, media);
        if (wants("save")) testSaveFailureAndBackup(h, dir, media);
        if (wants("media")) testMissingAndCorruptMedia(h, dir, media);
        if (wants("undo")) testUndoRedo(h, dir, media);
        if (wants("export")) testExportDialog(h, dir, media);
        if (wants("invalid")) testInvalidData(h, dir, media);
        if (wants("quality")) testQualitySwitchDuringDecode(h, dir);
        if (wants("variants")) testEffectVariants(h, dir, media);
        if (wants("effectregions")) testActiveEffectRegions(h, dir, media);
        if (wants("names")) testNamesColorsMarkers(h, dir, media);
        if (wants("premiere")) testPremiereEditing(h, dir, media);
        if (wants("trimtools")) testPremiereTrimTools(h, dir, media);
        if (wants("history")) testHistoryShuttleThumbnails(h, dir, media);
        if (wants("monitor")) testProgramMonitor(h, dir, media);
        if (wants("markers")) testMarkersPanel(h, dir, media);
        if (wants("composite")) testCompositing(h, dir, media);
        if (wants("generators")) testGenerators(h, dir, media);
        if (wants("source")) testSourceMonitor(h, dir, media);
        if (wants("direct")) testDirectManipulation(h, dir, media);
        if (wants("scopes")) testScopes(h, dir);
        if (wants("scenes")) testSceneDetection(h, dir, media);
        if (wants("stabilize")) testStabilizer(h, dir);
        if (wants("captions")) testCaptions(h, dir, media);
        if (wants("ratestretch")) testRateStretchTool(h, dir, media);
        if (wants("lut")) testApplyLut(h, dir);
        if (wants("mixer")) testAudioTrackMixer(h, dir, media);
        if (wants("loudness")) testLoudnessTools(h, dir, media);
        if (wants("crossfade")) testAudioCrossfades(h, dir, media);
        if (wants("exportloudness")) testExportLoudness(h, dir, media);
        if (wants("shapes")) testShapes(h, dir);
        if (wants("edl")) testExportEdl(h, dir, media);
        if (wants("fx")) testAudioEffectsDialog(h, dir, media);
        if (wants("duck")) testAutoDuckEditor(h, dir);
        if (wants("channels")) testAudioChannelsDialog(h, dir);
        if (wants("trackselect")) testTrackSelectTools(h, dir, media);
        if (wants("basics2")) testEditingBasicsMore(h, dir, media);
        if (wants("presets")) testExportPresetsAndChapters(h, dir, media);
        if (wants("duplicates")) testDuplicatesAndTracks(h, dir, media);
        if (wants("silence")) testRemoveSilence(h, dir, media);
        if (wants("denoise")) testDeNoiseEditor(h, dir, media);
        if (wants("keyinterp")) testKeyframeInterpolationEditor(h, dir, media);
        if (only.contains("layersbench")) benchmarkLayerPlayback(h, dir);
        if (wants("timeline")) testTimelineLinkingAndSelection(h, dir, media);
        if (wants("shortcuts")) testShortcutTooltips(h);
        if (wants("audio")) testAudioPlaybackInEditor(h, dir, media);
        if (wants("audiotimeline")) testAudioTimelineEditing(h, dir, media);
        if (only.contains("audiodiag")) diagnoseAudioUnderruns(h, dir, media);
        if (wants("stress")) testStressAndMemory(h, dir, media);
        if (wants("shutdown")) testShutdownDuringWork(h, dir, media);
    }
    if (!modelPaths.isEmpty()) QSettings().remove("Detection");
    std::printf(failures == 0 ? "[PASS] Editor tests\n" : "[FAIL] Editor tests: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
