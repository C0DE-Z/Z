#include "mediaexporter.h"
#include "core/audiotimeline.h"
#include "engine/audiovoice.h"
#include "engine/loudness.h"
#include <algorithm>
#include <cmath>
#include "engine/videoengine.h"
#include "core/project.h"
#include "utils/logging.h"
#include "engine/glwidget.h"
#include "engine/compositing.h"
#include "ui/preferencesdialog.h"
#include <QFileDialog>
#include <QStorageInfo>
#include <QFile>
#include <QProgressDialog>
#include <QProcess>
#include <QCoreApplication>
#include <QEventLoop>
#include <QDialog>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QComboBox>
#include <QSpinBox>
#include <QCheckBox>
#include <QLabel>
#include <QPushButton>
#include <QMessageBox>
#include <QDesktopServices>
#include <QUrl>
#include <QElapsedTimer>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QDoubleSpinBox>
#include <QSettings>
#include <vector>

namespace {
class ExportConfigDialog : public QDialog {
public:
    ExportConfigDialog(QWidget* parent, int srcW, int srcH, double srcFps, double totalDur, double markIn, double markOut)
        : QDialog(parent), srcW(srcW), srcH(srcH), srcFps(srcFps), totalDur(totalDur), markIn(markIn), markOut(markOut) {
        setWindowTitle("Export Video");
        resize(460, 360);
        setModal(true);

        QVBoxLayout* mainLayout = new QVBoxLayout(this);
        mainLayout->setContentsMargins(14, 14, 14, 14);
        mainLayout->setSpacing(10);

        QLabel* titleLabel = new QLabel("E X P O R T   S E T T I N G S", this);
        titleLabel->setStyleSheet("font-weight: bold; color: #e855f4; font-size: 12px;");
        mainLayout->addWidget(titleLabel);

        QFormLayout* form = new QFormLayout();
        form->setSpacing(8);

        // Presets fill in the settings below for common destinations.
        presetCombo = new QComboBox(this);
        presetCombo->setObjectName("exportPreset");
        presetCombo->addItem("Custom", "custom");
        presetCombo->addItem("Match Sequence (High Quality)", "match");
        presetCombo->addItem("YouTube 1080p HD", "youtube1080");
        presetCombo->addItem("YouTube 2160p 4K UHD", "youtube2160");
        presetCombo->addItem("Vimeo 1080p HD", "vimeo1080");
        presetCombo->addItem("Social 720p (small file)", "social720");
        presetCombo->addItem("Broadcast Master (EBU R128)", "broadcast");
        presetCombo->setToolTip("Sets resolution, quality and loudness for a destination; change any of them afterwards.");
        form->addRow("Preset:", presetCombo);

        resCombo = new QComboBox(this);
        resCombo->addItem(QString("Source Resolution (%1x%2)").arg(srcW).arg(srcH), QSize(srcW, srcH));
        resCombo->addItem("1080p Full HD (1920x1080)", QSize(1920, 1080));
        resCombo->addItem("4K Ultra HD (3840x2160)", QSize(3840, 2160));
        resCombo->addItem("720p HD (1280x720)", QSize(1280, 720));
        const QString defaultResolution = PreferencesDialog::getDefaultExportResolution();
        if (defaultResolution.contains("1080", Qt::CaseInsensitive)) resCombo->setCurrentIndex(1);
        else if (defaultResolution.contains("4K", Qt::CaseInsensitive)) resCombo->setCurrentIndex(2);
        else if (defaultResolution.contains("720", Qt::CaseInsensitive)) resCombo->setCurrentIndex(3);
        form->addRow("Resolution Preset:", resCombo);

        fpsCombo = new QComboBox(this);
        fpsCombo->addItem(QString("Source Framerate (%1 fps)").arg(srcFps, 0, 'f', 2), srcFps);
        fpsCombo->addItem("60 fps (Smooth)", 60.0);
        fpsCombo->addItem("30 fps (Standard)", 30.0);
        fpsCombo->addItem("24 fps (Cinematic)", 24.0);
        form->addRow("Framerate:", fpsCombo);

        qualityCombo = new QComboBox(this);
        qualityCombo->addItem("Archival / Master (CRF 16 - Very High Quality)", 16);
        qualityCombo->addItem("High Quality (CRF 18 - Recommended)", 18);
        qualityCombo->addItem("Balanced (CRF 22 - Standard)", 22);
        qualityCombo->addItem("Web / Social (CRF 26 - Small File)", 26);
        const int qualityIndex = qualityCombo->findData(PreferencesDialog::getDefaultExportCrf());
        qualityCombo->setCurrentIndex(qualityIndex >= 0 ? qualityIndex : 1);
        form->addRow("Quality & Compression:", qualityCombo);

        encoderCombo = new QComboBox(this);
        encoderCombo->addItem("Auto (GPU when available)", static_cast<int>(ExportEncoder::Auto));
        encoderCombo->addItem("GPU: NVIDIA NVENC (fastest)", static_cast<int>(ExportEncoder::Nvenc));
        encoderCombo->addItem("CPU: x264 (smallest files)", static_cast<int>(ExportEncoder::X264));
        encoderCombo->setToolTip("NVENC exported about 5x faster than x264 in our benchmark at equal or better "
            "measured quality (SSIM/PSNR), with files about 15% larger. "
            "Falls back to x264 when no NVIDIA encoder is available.");
        form->addRow("Encoder:", encoderCombo);

        rangeCombo = new QComboBox(this);
        rangeCombo->addItem(QString("Entire Timeline (0:00 - %1s)").arg(totalDur, 0, 'f', 1), 0);
        if (markIn >= 0.0 && markOut > markIn) {
            rangeCombo->addItem(QString("In/Out Marked Range (%1s - %2s)").arg(markIn, 0, 'f', 1).arg(markOut, 0, 'f', 1), 1);
            rangeCombo->setCurrentIndex(1);
        }
        form->addRow("Export Range:", rangeCombo);

        includeAudioCheck = new QCheckBox("Include Master Audio (Stereo AAC)", this);
        includeAudioCheck->setChecked(true);
        form->addRow("", includeAudioCheck);

        // Loudness normalization of the soundtrack (EBU R128 / ITU-R BS.1770).
        auto* loudnessRow = new QHBoxLayout();
        normalizeLoudnessCheck = new QCheckBox("Normalize loudness to", this);
        normalizeLoudnessCheck->setObjectName("exportNormalizeLoudness");
        normalizeLoudnessCheck->setToolTip("Measures the exported soundtrack (integrated loudness, ITU-R BS.1770 / EBU R128) and "
            "sets its level to the target. The gain is held back if the sample peak would rise above -1 dBFS; the "
            "result then stays below the target (no limiter is applied).");
        loudnessTargetSpin = new QDoubleSpinBox(this);
        loudnessTargetSpin->setObjectName("exportLoudnessTarget");
        loudnessTargetSpin->setRange(-40.0, -5.0);
        loudnessTargetSpin->setDecimals(1);
        loudnessTargetSpin->setSingleStep(0.5);
        loudnessTargetSpin->setSuffix(" LUFS");
        loudnessTargetSpin->setToolTip("-23 LUFS: EBU R128 broadcast. -24 LKFS: ATSC A/85. "
            "-16 LUFS: podcasts and most streaming video. -14 LUFS: music streaming.");
        QSettings settings;
        normalizeLoudnessCheck->setChecked(settings.value("Export/NormalizeLoudness", false).toBool());
        loudnessTargetSpin->setValue(settings.value("Export/LoudnessTarget", -23.0).toDouble());
        loudnessRow->addWidget(normalizeLoudnessCheck);
        loudnessRow->addWidget(loudnessTargetSpin);
        loudnessRow->addStretch();
        form->addRow("", loudnessRow);
        connect(includeAudioCheck, &QCheckBox::toggled, this, [this](bool on) {
            normalizeLoudnessCheck->setEnabled(on);
            loudnessTargetSpin->setEnabled(on);
        });

        chaptersCheck = new QCheckBox("Write sequence markers as chapters", this);
        chaptersCheck->setObjectName("exportChapters");
        chaptersCheck->setToolTip("Each marker in the export range starts a chapter named after it (players and YouTube show them).");
        chaptersCheck->setChecked(QSettings().value("Export/Chapters", false).toBool());
        form->addRow("", chaptersCheck);

        preserveAlphaCheck = new QCheckBox("Preserve transparency (MOV ProRes 4444; slower)", this);
        preserveAlphaCheck->setToolTip("Leave this off for ordinary opaque exports. MP4 output cannot preserve alpha.");
        preserveAlphaCheck->setChecked(false);
        form->addRow("", preserveAlphaCheck);

        mainLayout->addLayout(form);
        mainLayout->addStretch();
        connect(presetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { applyPreset(); });

        QHBoxLayout* btnLayout = new QHBoxLayout();
        btnLayout->addStretch();
        QPushButton* cancelBtn = new QPushButton("Cancel", this);
        QPushButton* exportBtn = new QPushButton("Choose Destination & Render...", this);
        exportBtn->setStyleSheet("QPushButton { background: #5a1a63; border: 1px solid #e855f4; color: white; padding: 6px 14px; font-weight: bold; } QPushButton:hover { background: #7a2286; }");
        connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
        connect(exportBtn, &QPushButton::clicked, this, &QDialog::accept);
        btnLayout->addWidget(cancelBtn);
        btnLayout->addWidget(exportBtn);
        mainLayout->addLayout(btnLayout);
    }

    ExportSettings getSettings(const QString& outputPath) const {
        ExportSettings s;
        s.outputPath = outputPath;
        QSize sz = resCombo->currentData().toSize();
        s.width = sz.width();
        s.height = sz.height();
        s.fps = fpsCombo->currentData().toDouble();
        s.crf = qualityCombo->currentData().toInt();
        s.includeAudio = includeAudioCheck->isChecked();
        s.normalizeLoudness = normalizeLoudnessCheck->isChecked();
        s.loudnessTarget = loudnessTargetSpin->value();
        s.chapters = chaptersCheck->isChecked();
        s.preserveAlpha = preserveAlphaCheck->isChecked();
        QSettings settings;
        settings.setValue("Export/NormalizeLoudness", s.normalizeLoudness);
        settings.setValue("Export/LoudnessTarget", s.loudnessTarget);
        settings.setValue("Export/Chapters", s.chapters);
        s.encoder = static_cast<ExportEncoder>(encoderCombo->currentData().toInt());

        if (rangeCombo->currentData().toInt() == 1 && markIn >= 0.0 && markOut > markIn) {
            s.startTime = markIn;
            s.duration = markOut - markIn;
        } else {
            s.startTime = 0.0;
            s.duration = totalDur;
        }
        return s;
    }

private:
    void applyPreset() {
        const QString preset = presetCombo->currentData().toString();
        if (preset == "custom") return;
        struct Values {
            int resolution;   // index in resCombo: 0 source, 1 1080p, 2 4K, 3 720p
            int crf;
            bool loudness;
            double target;
        };
        Values v{0, 18, false, -23.0};
        if (preset == "match") v = {0, 18, false, -23.0};
        else if (preset == "youtube1080") v = {1, 18, true, -14.0};
        else if (preset == "youtube2160") v = {2, 18, true, -14.0};
        else if (preset == "vimeo1080") v = {1, 18, true, -16.0};
        else if (preset == "social720") v = {3, 26, true, -14.0};
        else if (preset == "broadcast") v = {0, 16, true, -23.0};
        resCombo->setCurrentIndex(v.resolution);
        fpsCombo->setCurrentIndex(0); // the sequence's own rate
        const int quality = qualityCombo->findData(v.crf);
        if (quality >= 0) qualityCombo->setCurrentIndex(quality);
        includeAudioCheck->setChecked(true);
        normalizeLoudnessCheck->setChecked(v.loudness);
        loudnessTargetSpin->setValue(v.target);
    }

    int srcW, srcH;
    double srcFps, totalDur, markIn, markOut;
    QComboBox* presetCombo = nullptr;
    QCheckBox* chaptersCheck = nullptr;
    QComboBox* resCombo = nullptr;
    QComboBox* fpsCombo = nullptr;
    QComboBox* qualityCombo = nullptr;
    QComboBox* encoderCombo = nullptr;
    QComboBox* rangeCombo = nullptr;
    QCheckBox* includeAudioCheck = nullptr;
    QCheckBox* normalizeLoudnessCheck = nullptr;
    QDoubleSpinBox* loudnessTargetSpin = nullptr;
    QCheckBox* preserveAlphaCheck = nullptr;
};
}

namespace {
// The soundtrack of [start, start + duration): every audible clip as the
// preview mixer plays it (AudioTimeline::build), rebased to the export start.
// Clips whose media has no audio stream are left out. Empty when silent.
std::vector<AudioTimelineSegment> exportAudioSegments(double start, double duration) {
    auto segments = AudioTimeline::clipToRange(
        AudioTimeline::build(Project::instance().getTracks(), Project::instance().mediaDurations()), start, duration);
    segments.erase(std::remove_if(segments.begin(), segments.end(), [](const AudioTimelineSegment& segment) {
        return !VideoEngine::instance().hasAudioStream(segment.mediaId);
    }), segments.end());
    return segments;
}

// Removes a temporary file when the export returns, whatever the outcome.
struct TemporaryFile {
    QString path;
    ~TemporaryFile() {
        if (!path.isEmpty()) QFile::remove(path);
    }
};
} // namespace

void MediaExporter::exportVideo(
    QWidget* parentWindow,
    const QString& activeClipId,
    const QString& activeFilePath,
    GLWidget* glWidget,
    std::function<void(double)> scrubCallback,
    std::function<void()> togglePlaybackCallback,
    bool wasPlaying,
    double markIn,
    double markOut,
    QSize sequenceSize,
    double sequenceFps
) {
    if (activeClipId.isEmpty()) {
        QMessageBox::information(parentWindow, "Export Video", "Please import and select a video clip on the timeline before exporting.");
        return;
    }

    double fps = sequenceFps > 0.0 ? sequenceFps : VideoEngine::instance().getFps(activeClipId.toStdString());
    if (fps <= 0.0) fps = 30.0;
    // "Source resolution" is the sequence frame (else the clip's native size),
    // not the preview widget's.
    int srcW = sequenceSize.isValid() ? sequenceSize.width() : 0;
    int srcH = sequenceSize.isValid() ? sequenceSize.height() : 0;
    if (srcW <= 0 && !VideoEngine::instance().getVideoSize(activeClipId.toStdString(), srcW, srcH)) {
        srcW = glWidget->getLastFrameWidth();
        srcH = glWidget->getLastFrameHeight();
    }
    if (srcW <= 0) srcW = glWidget->width();
    if (srcH <= 0) srcH = glWidget->height();
    if (srcW <= 0) srcW = 1920;
    if (srcH <= 0) srcH = 1080;

    double duration = 0.0;
    for (const auto& t : Project::instance().getTracks()) {
        for (const auto& c : t.clips) {
            duration = std::max(duration, c.timelineStart + c.sourceDuration);
        }
    }
    if (duration <= 0.0) duration = 10.0;

    ExportConfigDialog configDialog(parentWindow, srcW, srcH, fps, duration, markIn, markOut);
    if (configDialog.exec() != QDialog::Accepted) {
        return;
    }

    const QString suggestedName = QString("%1.mov").arg(activeClipId.isEmpty() ? "render" : activeClipId);
    const QString defaultPath = QDir::homePath() + "/" + suggestedName;
    QString selectedFilter = "QuickTime MOV (*.mov)";
    QString outputPath = QFileDialog::getSaveFileName(
        parentWindow,
        "Save Rendered Video",
        defaultPath,
        "QuickTime MOV (*.mov);;MP4 Video (*.mp4);;All Files (*)",
        &selectedFilter
    );

    if (outputPath.isEmpty()) return;

    const QString lower = outputPath.toLower();
    QString extension = ".mov";
    if (selectedFilter.contains("MP4", Qt::CaseInsensitive) || lower.endsWith(".mp4")) {
        extension = ".mp4";
    } else if (selectedFilter.contains("MOV", Qt::CaseInsensitive) || lower.endsWith(".mov")) {
        extension = ".mov";
    }

    if (!lower.endsWith(".mov") && !lower.endsWith(".mp4")) {
        outputPath += extension;
    }

    ExportSettings settings = configDialog.getSettings(outputPath);

    // FFmpeg writes to a temporary file next to the destination, which
    // replaces the destination only after a successful finish. A cancelled,
    // failed or interrupted export therefore never deletes an existing file
    // the user chose to overwrite, and never leaves a truncated video under
    // the real name.
    const QString finalOutputPath = QFileInfo(settings.outputPath).absoluteFilePath();
    {
        const QFileInfo finalInfo(finalOutputPath);
        settings.outputPath = finalInfo.absolutePath() + "/" + finalInfo.completeBaseName() +
            ".partial." + finalInfo.suffix();
        QFile::remove(settings.outputPath); // stale leftover of an interrupted export
        const QStorageInfo storage(finalInfo.absolutePath());
        // ~50 Mbit/s is well above what the H.264 presets produce at 1080p;
        // ProRes 4444 needs far more, so scale the estimate for alpha exports.
        const double bytesPerSecond = (settings.preserveAlpha ? 60.0 : 6.25) * 1024.0 * 1024.0;
        const qint64 estimate = static_cast<qint64>(settings.duration * bytesPerSecond);
        if (storage.isValid() && storage.bytesAvailable() >= 0 && storage.bytesAvailable() < estimate) {
            const auto choice = QMessageBox::warning(parentWindow, "Low Disk Space",
                QString("The export may need up to about %1 MB, but only %2 MB are free on %3.\n\n"
                        "If the disk fills up, the export stops with an error and no file is created. Continue anyway?")
                    .arg(estimate / (1024 * 1024)).arg(storage.bytesAvailable() / (1024 * 1024))
                    .arg(QDir::toNativeSeparators(storage.rootPath())),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
            if (choice != QMessageBox::Yes) return;
        }
    }

    qInfo().noquote() << "[Export] Rendering" << QDir::toNativeSeparators(finalOutputPath)
                      << "via temporary file" << QDir::toNativeSeparators(settings.outputPath);
    const bool logsWereEnabled = AppLogging::enabled();
    AppLogging::setEnabled(false);

    const bool asyncWasEnabled = VideoEngine::instance().isAsyncDecodeEnabled();

    if (wasPlaying) {
        togglePlaybackCallback();
    }

    // Export always decodes at full resolution (the preview may be set to
    // 1/2 or 1/4 quality) and lets the async worker decode ahead so decoding
    // overlaps rendering and encoding. Every return path restores the
    // preview settings through this guard; async decode itself is restored
    // explicitly below as before.
    struct ExportDecodeGuard {
        int previousQuality = VideoEngine::instance().playbackQuality();
        ExportDecodeGuard() {
            VideoEngine::instance().setPlaybackQuality(1);
            VideoEngine::instance().setExportPrefetch(true);
            VideoEngine::instance().setAsyncDecodeEnabled(true);
        }
        ~ExportDecodeGuard() {
            VideoEngine::instance().setExportPrefetch(false);
            VideoEngine::instance().setPlaybackQuality(previousQuality);
        }
    } exportDecodeGuard;

    int totalFrames = std::max(1, static_cast<int>(settings.duration * settings.fps));
    QProgressDialog progress("Initializing video render pipeline...", "Cancel Export", 0, totalFrames, parentWindow);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    progress.setAutoClose(false);
    progress.setAutoReset(false);
    progress.show();

    int exportW = settings.width;
    int exportH = settings.height;
    if (exportW % 2 != 0) exportW--;
    if (exportH % 2 != 0) exportH--;

    const QString ffmpegPath = ExportEncoding::ffmpegExecutable();
    const bool isMov = settings.outputPath.toLower().endsWith(".mov");
    if (settings.preserveAlpha && !isMov) {
        QMessageBox::information(parentWindow, "Transparency Export",
            "MP4 does not support the alpha format used by Z. This export will be opaque. "
            "Choose MOV and enable Preserve transparency when you need an alpha channel.");
        settings.preserveAlpha = false;
    }

   
    EncoderSpec spec;
    spec.width = exportW;
    spec.height = exportH;
    spec.fps = settings.fps;
    spec.crf = settings.crf;
    spec.preserveAlpha = settings.preserveAlpha;
    spec.outputPath = settings.outputPath;
    spec.input = (!settings.preserveAlpha && !glWidget->exportNeedsCpuOverlay())
        ? ExportPixelInput::Yuv420 : ExportPixelInput::Rgba;
    // BT.709 for HD output, BT.601 for SD, on every path, and tagged.
    spec.matrix = exportMatrixForSize(exportW, exportH);
    glWidget->setExportYuvMatrix(spec.matrix);
    progress.setLabelText("Checking hardware encoder...");
    QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
    spec.useNvenc = ExportEncoding::resolveNvenc(settings.encoder, settings.preserveAlpha, ffmpegPath);
    if (settings.encoder == ExportEncoder::Nvenc && !spec.useNvenc && !settings.preserveAlpha) {
        qWarning() << "NVENC requested but unavailable; exporting with x264.";
    }
    // The soundtrack is mixed by the playback mixer itself (renderSoundtrack:
    // same decoding, speed/pitch processing, clip automation, fades, track and
    // master gain as preview) into a temporary raw float file next to the
    // output; FFmpeg only encodes it to AAC alongside the video.
    TemporaryFile soundtrackFile;
    TemporaryFile chaptersFile;
    QString loudnessNote;
    int chapterCount = 0;
    if (settings.chapters) {
        // Markers in the range, in time order: each chapter runs to the next one.
        std::vector<TimelineMarker> markers;
        for (const TimelineMarker& marker : Project::instance().getMarkers()) {
            if (marker.time >= settings.startTime - 1e-9 && marker.time < settings.startTime + settings.duration - 1e-3) {
                markers.push_back(marker);
            }
        }
        std::sort(markers.begin(), markers.end(), [](const TimelineMarker& a, const TimelineMarker& b) { return a.time < b.time; });
        if (!markers.empty()) {
            const auto escape = [](QString text) {
                text.replace("\\", "\\\\").replace("=", "\\=").replace(";", "\\;").replace("#", "\\#").replace("\n", "\\\n");
                return text;
            };
            // MP4 / MOV chapter tracks start at 0 (and YouTube expects a
            // chapter at 0:00): time before the first marker is its own chapter.
            if (markers.front().time - settings.startTime > 1e-3) {
                TimelineMarker opening;
                opening.time = settings.startTime;
                opening.name = "Start";
                markers.insert(markers.begin(), opening);
            }
            QString metadata = ";FFMETADATA1\n";
            for (size_t i = 0; i < markers.size(); ++i) {
                const double start = markers[i].time - settings.startTime;
                const double end = i + 1 < markers.size() ? markers[i + 1].time - settings.startTime : settings.duration;
                const QString title = markers[i].name.empty() ? QString("Chapter %1").arg(i + 1) : QString::fromStdString(markers[i].name);
                metadata += QString("[CHAPTER]\nTIMEBASE=1/1000\nSTART=%1\nEND=%2\ntitle=%3\n")
                                .arg(std::llround(start * 1000.0)).arg(std::llround(end * 1000.0)).arg(escape(title));
            }
            const QFileInfo outputInfo(settings.outputPath);
            chaptersFile.path = outputInfo.absolutePath() + "/" + outputInfo.completeBaseName() + ".chapters.txt";
            QFile file(chaptersFile.path);
            if (file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(metadata.toUtf8()) > 0) {
                file.close();
                spec.chaptersPath = chaptersFile.path;
                chapterCount = static_cast<int>(markers.size());
            }
        }
    }
    if (settings.includeAudio) {
        spec.duration = settings.duration;
        const std::vector<AudioTimelineSegment> soundtrack = exportAudioSegments(settings.startTime, settings.duration);
        const AudioBusConfig buses = AudioTimeline::buses(Project::instance().getTracks(), Project::instance().masterAudioEffects());
        float masterGain = static_cast<float>(Project::instance().getMasterVolume());
        if (!soundtrack.empty() && settings.normalizeLoudness) {
            // Measure the mix exactly as it will be exported, then set the
            // master gain for the target (held back by the peak ceiling).
            progress.setLabelText("Measuring loudness...");
            progress.setRange(0, 1000);
            QElapsedTimer measureUi;
            measureUi.start();
            const Loudness::Result measured = Loudness::measure(soundtrack, 0.0, settings.duration, masterGain,
                [&](double fraction) {
                    if (measureUi.elapsed() >= 66) {
                        measureUi.restart();
                        progress.setValue(static_cast<int>(fraction * 1000.0));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
                    }
                    return !progress.wasCanceled();
                }, &buses);
            if (measured.cancelled) {
                VideoEngine::instance().setAsyncDecodeEnabled(asyncWasEnabled);
                AppLogging::setEnabled(logsWereEnabled);
                scrubCallback(settings.startTime);
                if (wasPlaying) togglePlaybackCallback();
                QMessageBox::information(parentWindow, "Export Canceled", "Video export was canceled. No file was written; your project is unchanged.");
                return;
            }
            if (measured.ok && std::isfinite(measured.integrated)) {
                double gainDb = settings.loudnessTarget - measured.integrated;
                bool peakLimited = false;
                if (std::isfinite(measured.samplePeakDb) && measured.samplePeakDb + gainDb > settings.peakCeiling) {
                    gainDb = settings.peakCeiling - measured.samplePeakDb;
                    peakLimited = true;
                }
                masterGain = static_cast<float>(masterGain * std::pow(10.0, gainDb / 20.0));
                const double reached = measured.integrated + gainDb;
                loudnessNote = QString("Loudness: %1 LUFS measured, %2 dB applied, %3 LUFS exported%4.")
                    .arg(measured.integrated, 0, 'f', 1)
                    .arg(gainDb >= 0.0 ? QString("+%1").arg(gainDb, 0, 'f', 1) : QString::number(gainDb, 'f', 1))
                    .arg(reached, 0, 'f', 1)
                    .arg(peakLimited ? QString(" (held back so the sample peak stays at %1 dBFS; target %2 LUFS)")
                                           .arg(settings.peakCeiling, 0, 'f', 1).arg(settings.loudnessTarget, 0, 'f', 1)
                                     : QString());
                qInfo() << "[Export]" << loudnessNote;
            } else {
                loudnessNote = "Loudness: the soundtrack is silent; no normalization was applied.";
            }
        }
        if (!soundtrack.empty()) {
            constexpr int kSoundtrackRate = 48000;
            const QFileInfo partialInfo(settings.outputPath);
            soundtrackFile.path = partialInfo.absolutePath() + "/" + partialInfo.completeBaseName() + ".audio.f32";
            QFile soundtrackOut(soundtrackFile.path);
            const int64_t soundtrackFrames = static_cast<int64_t>(std::llround(settings.duration * kSoundtrackRate));
            int64_t mixedFrames = 0;
            bool writeFailed = !soundtrackOut.open(QIODevice::WriteOnly | QIODevice::Truncate);
            progress.setLabelText("Mixing soundtrack...");
            progress.setRange(0, 1000);
            QElapsedTimer mixTimer;
            mixTimer.start();
            QElapsedTimer mixUi;
            mixUi.start();
            const bool mixed = !writeFailed && renderSoundtrack(soundtrack, kSoundtrackRate, soundtrackFrames,
                masterGain,
                [&](const float* samples, int frames) {
                    const qint64 bytes = static_cast<qint64>(frames) * 2 * static_cast<qint64>(sizeof(float));
                    if (soundtrackOut.write(reinterpret_cast<const char*>(samples), bytes) != bytes) {
                        writeFailed = true;
                        return false;
                    }
                    mixedFrames += frames;
                    if (mixUi.elapsed() >= 66) {
                        mixUi.restart();
                        progress.setValue(static_cast<int>(1000 * mixedFrames / std::max<int64_t>(1, soundtrackFrames)));
                        progress.setLabelText(QString("Mixing soundtrack: %1 of %2 s")
                            .arg(static_cast<double>(mixedFrames) / kSoundtrackRate, 0, 'f', 1)
                            .arg(settings.duration, 0, 'f', 1));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
                    }
                    return !progress.wasCanceled();
                }, &buses);
            soundtrackOut.close();
            if (soundtrackOut.error() != QFileDevice::NoError) writeFailed = true;
            qInfo() << "Export profile: soundtrack mix" << mixTimer.elapsed() << "ms for" << settings.duration
                    << "s," << soundtrack.size() << "clip segments";
            if (!mixed || writeFailed) {
                const bool canceled = progress.wasCanceled() && !writeFailed;
                VideoEngine::instance().setAsyncDecodeEnabled(asyncWasEnabled);
                AppLogging::setEnabled(logsWereEnabled);
                scrubCallback(settings.startTime);
                if (wasPlaying) togglePlaybackCallback();
                if (canceled) {
                    QMessageBox::information(parentWindow, "Export Canceled", "Video export was canceled. No file was written; your project is unchanged.");
                } else {
                    QMessageBox::critical(parentWindow, "Export Failed",
                        QString("The soundtrack could not be written to a temporary file in\n%1\n\n"
                                "No video was saved. Your project and source media are not affected. Check that the "
                                "folder is writable and the disk is not full, then export again.")
                            .arg(QDir::toNativeSeparators(partialInfo.absolutePath())));
                }
                return;
            }
            spec.soundtrackPath = soundtrackFile.path;
            spec.soundtrackRate = kSoundtrackRate;
            progress.setRange(0, totalFrames);
            progress.setValue(0);
        }
    }
    const QStringList arguments = ExportEncoding::buildArguments(spec);
    const QString encoderLabel = settings.preserveAlpha ? "ProRes 4444" : (spec.useNvenc ? "NVENC" : "x264");
    qInfo() << "Export encoder:" << encoderLabel << "input" << (spec.input == ExportPixelInput::Yuv420 ? "yuv420p (GPU)" : "rgba");

    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
#ifdef _WIN32
    env.insert("PATH", "C:\\msys64\\mingw64\\bin;C:\\msys64\\usr\\bin;" + env.value("PATH"));
#else
    env.insert("PATH", "/usr/local/bin:/opt/homebrew/bin:/usr/bin:" + env.value("PATH"));
#endif
    proc.setProcessEnvironment(env);
    proc.setProcessChannelMode(QProcess::MergedChannels);

    proc.start(ffmpegPath, arguments);
    if (!proc.waitForStarted()) {
        QMessageBox::critical(parentWindow, "Export Failed", "Could not start FFmpeg encoder process. Please verify FFmpeg is installed and accessible.");
        VideoEngine::instance().setAsyncDecodeEnabled(asyncWasEnabled);
        AppLogging::setEnabled(logsWereEnabled);
        scrubCallback(settings.startTime);
        if (wasPlaying) togglePlaybackCallback();
        return;
    }

    QElapsedTimer timer;
    timer.start();

    // Render directly at the selected export size and read back once. The
    // QOpenGLWidget context is single-threaded; FFmpeg consumes the pipe on its
    // own process while this thread prepares the next ordered frame.
    std::vector<uint8_t> rgbaBuffer;
    std::vector<uint8_t> frameBuffer;
    const qint64 frameBytes = ExportEncoding::bytesPerFrame(spec);
    const bool yuvInput = spec.input == ExportPixelInput::Yuv420;
    // Progress and UI refresh about 15 times a second. Every processEvents
    // repaints the main window (timeline, preview, progress dialog); doing it
    // every third frame - and on every wait for the encoder - cost about as
    // much time as encoding at NVENC speeds. Cancel stays responsive: it is
    // checked every frame and the dialog sees the click within one interval.
    QElapsedTimer uiRefresh;
    uiRefresh.start();
    auto refreshUiIfDue = [&]() {
        if (uiRefresh.elapsed() < 66) return;
        uiRefresh.restart();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
    };
    auto writeFrame = [&](const std::vector<uint8_t>& frame) {
        if (static_cast<qint64>(frame.size()) != frameBytes) return false;
        qint64 offset = 0;
        while (offset < frameBytes) {
            const qint64 chunkSize = std::min<qint64>(frameBytes - offset, 4 * 1024 * 1024);
            const qint64 accepted = proc.write(
                reinterpret_cast<const char*>(frame.data() + offset), chunkSize);
            if (accepted < 0) return false;
            if (accepted == 0) {
                proc.waitForBytesWritten(50);
                refreshUiIfDue();
                if (progress.wasCanceled() || proc.state() == QProcess::NotRunning) return false;
                continue;
            }
            offset += accepted;
        }
        // Let FFmpeg drain in the background; only block when the queue is deep.
        while (proc.bytesToWrite() > frameBytes * 3) {
            proc.waitForBytesWritten(50);
            refreshUiIfDue();
            if (progress.wasCanceled() || proc.state() == QProcess::NotRunning) return false;
        }
        return true;
    };
    int encodedFrames = 0;
    qint64 scrubAndDecodeNs = 0;
    qint64 renderAndReadbackNs = 0;
    qint64 pipeWriteNs = 0;

    // Common cleanup for every abandoned export.
    auto abandonExport = [&]() {
        glWidget->resetExportYuv420Pipeline();
        glWidget->releaseExportTargets();
        proc.kill();
        proc.waitForFinished();
        QFile::remove(settings.outputPath);
        VideoEngine::instance().setAsyncDecodeEnabled(asyncWasEnabled);
        AppLogging::setEnabled(logsWereEnabled);
        scrubCallback(settings.startTime);
        if (wasPlaying) togglePlaybackCallback();
    };
    auto reportWriteFailure = [&]() {
        const bool canceled = progress.wasCanceled();
        const QString encoderOutput = QString::fromLocal8Bit(proc.readAllStandardOutput()).trimmed();
        abandonExport();
        if (canceled) {
            QMessageBox::information(parentWindow, "Export Canceled", "Video export was canceled. No file was written; your project is unchanged.");
        } else {
            qWarning() << "[Export] Encoder stopped accepting frames:" << encoderOutput.right(2000);
            QMessageBox box(QMessageBox::Critical, "Export Failed",
                QString("The video encoder (FFmpeg) stopped accepting frames after %1 of %2, so no video was saved.\n\n"
                        "Your project and source media are not affected. Common causes are a full disk or a folder you "
                        "cannot write to.").arg(encodedFrames).arg(totalFrames),
                QMessageBox::Ok, parentWindow);
            box.setDetailedText(encoderOutput.isEmpty() ? QStringLiteral("No output from FFmpeg.") : encoderOutput.right(4000));
            box.exec();
        }
    };
    auto updateProgress = [&]() {
        if (uiRefresh.elapsed() >= 66 || encodedFrames == totalFrames) {
            uiRefresh.restart();
            const double elapsedSec = timer.elapsed() / 1000.0;
            const double fpsRender = encodedFrames / std::max(0.001, elapsedSec);
            const double remainingSec = (totalFrames - encodedFrames) / std::max(0.001, fpsRender);
            progress.setLabelText(QString("Rendering and encoding frame %1 of %2 (%3 fps, %5)\nETA: %4s remaining")
                .arg(encodedFrames).arg(totalFrames)
                .arg(fpsRender, 0, 'f', 1)
                .arg(static_cast<int>(remainingSec))
                .arg(encoderLabel));
            progress.setValue(encodedFrames);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        }
    };
    // YUV frames use the pipelined readback: each render returns the previous
    // frame's pixels, so the GPU copy overlaps the next frame's CPU work.
    // Output order and bytes are identical to the synchronous path.
    glWidget->resetExportYuv420Pipeline();
    auto flushPipelinedFrame = [&]() {
        bool havePending = false;
        if (!glWidget->finishExportYuv420Pipeline(frameBuffer, havePending)) return false;
        if (!havePending) return true;
        QElapsedTimer writeTimer;
        writeTimer.start();
        if (!writeFrame(frameBuffer)) return false;
        pipeWriteNs += writeTimer.nsecsElapsed();
        ++encodedFrames;
        updateProgress();
        return true;
    };

    for (int i = 0; i < totalFrames; ++i) {
        if (progress.wasCanceled()) {
            abandonExport();
            QMessageBox::information(parentWindow, "Export Canceled", "Video export was canceled. No file was written; your project is unchanged.");
            return;
        }

        const double time = settings.startTime + (static_cast<double>(i) / settings.fps);
        QElapsedTimer stageTimer;
        stageTimer.start();
        scrubCallback(time);
        scrubAndDecodeNs += stageTimer.nsecsElapsed();
        stageTimer.restart();
        bool rendered = false;
        bool haveFrame = true;
        if (yuvInput) {
            rendered = glWidget->renderExportFrameYuv420Pipelined(exportW, exportH, frameBuffer, haveFrame);
            if (!rendered) {
                // e.g. a detection overlay appeared mid-export: emit the
                // pending pipelined frame first to keep order, then render
                // this one synchronously (RGBA + CPU conversion with the same
                // coefficients as the GPU path if the YUV path is refused).
                if (!flushPipelinedFrame()) {
                    reportWriteFailure();
                    return;
                }
                haveFrame = true;
                rendered = glWidget->renderExportFrameYuv420(exportW, exportH, frameBuffer);
                if (!rendered && glWidget->renderExportFrame(exportW, exportH, rgbaBuffer)) {
                    frameBuffer.resize(static_cast<size_t>(frameBytes));
                    rgbaToI420(rgbaBuffer.data(), exportW, exportH, frameBuffer.data(), spec.matrix);
                    rendered = true;
                }
            }
        } else {
            rendered = glWidget->renderExportFrame(exportW, exportH, rgbaBuffer);
            if (rendered && !settings.preserveAlpha) {
                flattenRgbaOntoBlack(rgbaBuffer.data(), rgbaBuffer.size() / 4);
            }
        }
        if (!rendered) {
            abandonExport();
            QMessageBox::critical(parentWindow, "Export Error", QString("Failed to capture GPU frame %1 of %2.").arg(i + 1).arg(totalFrames));
            return;
        }
        renderAndReadbackNs += stageTimer.nsecsElapsed();

        if (!haveFrame) continue; // first pipelined frame: nothing to write yet
        stageTimer.restart();
        if (!writeFrame(yuvInput ? frameBuffer : rgbaBuffer)) {
            reportWriteFailure();
            return;
        }
        pipeWriteNs += stageTimer.nsecsElapsed();
        ++encodedFrames;
        updateProgress();
    }
    if (yuvInput && !flushPipelinedFrame()) {
        reportWriteFailure();
        return;
    }
    glWidget->releaseExportTargets(); // all frames rendered

    const double scrubMsPerFrame = scrubAndDecodeNs / 1.0e6 / std::max(1, encodedFrames);
    const double renderMsPerFrame = renderAndReadbackNs / 1.0e6 / std::max(1, encodedFrames);
    const double pipeMsPerFrame = pipeWriteNs / 1.0e6 / std::max(1, encodedFrames);
    qInfo() << "Export profile:" << encodedFrames << "frames; timeline scrub/decode avg"
        << scrubMsPerFrame << "ms; GPU render/readback avg" << renderMsPerFrame
        << "ms; FFmpeg pipe wait/write avg" << pipeMsPerFrame << "ms";

    proc.closeWriteChannel();
    progress.setLabelText("Finalizing MOV container and encoding audio...");
    progress.setRange(0, 0);

    QElapsedTimer encoderFinalizeTimer;
    encoderFinalizeTimer.start();
    bool canceledDuringFinalize = false;
    while (proc.state() != QProcess::NotRunning) {
        proc.waitForFinished(100);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (progress.wasCanceled()) {
            proc.kill();
            proc.waitForFinished();
            canceledDuringFinalize = true;
            break;
        }
    }
    if (canceledDuringFinalize) {
        QFile::remove(settings.outputPath);
        VideoEngine::instance().setAsyncDecodeEnabled(asyncWasEnabled);
        AppLogging::setEnabled(logsWereEnabled);
        scrubCallback(settings.startTime);
        if (wasPlaying) togglePlaybackCallback();
        QMessageBox::information(parentWindow, "Export Canceled", "Video export was canceled while finalizing. No file was written; your project is unchanged.");
        return;
    }
    const bool encoderFinished = proc.state() == QProcess::NotRunning;
    qInfo() << "Export profile: FFmpeg finalization" << encoderFinalizeTimer.elapsed() << "ms";
    bool published = false;
    QString publishError;
    if (encoderFinished && proc.exitCode() == 0) {
        // Replace the destination only now (the user confirmed overwriting).
        if (QFileInfo::exists(finalOutputPath) && !QFile::remove(finalOutputPath)) {
            publishError = QStringLiteral("the existing file could not be replaced (is it open in another program?)");
        } else if (!QFile::rename(settings.outputPath, finalOutputPath)) {
            publishError = QStringLiteral("the finished video could not be moved into place");
        } else {
            published = true;
        }
    }
    if (!encoderFinished || proc.exitCode() != 0) {
        const QString errOutput = QString::fromLocal8Bit(proc.readAllStandardOutput()).trimmed();
        QFile::remove(settings.outputPath);
        qWarning() << "[Export] FFmpeg failed, exit code" << proc.exitCode() << ":" << errOutput.right(2000);
        QMessageBox box(QMessageBox::Critical, "Export Failed",
            QString("The video encoder (FFmpeg) stopped with an error, so no video was saved to:\n%1\n\n"
                    "Your project and source media are not affected. Common causes are a full disk, a folder "
                    "you cannot write to, or an encoder setting this machine does not support - try another "
                    "folder or encoder and export again.")
                .arg(QDir::toNativeSeparators(finalOutputPath)),
            QMessageBox::Ok, parentWindow);
        box.setDetailedText(errOutput.isEmpty() ? QStringLiteral("FFmpeg exit code %1 (no error output).").arg(proc.exitCode()) : errOutput.right(4000));
        box.exec();
    } else if (!published) {
        qWarning() << "[Export] Could not publish" << settings.outputPath << "to" << finalOutputPath << ":" << publishError;
        QMessageBox::warning(parentWindow, "Export Saved Under a Temporary Name",
            QString("The video was rendered, but %1.\n\nIt has been kept as:\n%2\n\nRename it yourself, or close the "
                    "program using the old file and export again.")
                .arg(publishError, QDir::toNativeSeparators(settings.outputPath)));
    } else {
        QMessageBox msg(parentWindow);
        msg.setWindowTitle("Export Complete");
        msg.setText(QString("Video rendered and saved.\n\nFile: %1%2%3").arg(QDir::toNativeSeparators(finalOutputPath),
            loudnessNote.isEmpty() ? QString() : "\n\n" + loudnessNote,
            chapterCount > 0 ? QString("\n\n%1 chapter%2 from the sequence markers.").arg(chapterCount).arg(chapterCount == 1 ? "" : "s")
                             : QString()));
        QPushButton* openFolderBtn = msg.addButton("Open Containing Folder", QMessageBox::ActionRole);
        QPushButton* playBtn = msg.addButton("Play Video", QMessageBox::ActionRole);
        msg.addButton("Close", QMessageBox::RejectRole);
        msg.exec();

        if (msg.clickedButton() == openFolderBtn) {
            QFileInfo fileInfo(finalOutputPath);
            QDesktopServices::openUrl(QUrl::fromLocalFile(fileInfo.absolutePath()));
        } else if (msg.clickedButton() == playBtn) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(finalOutputPath));
        }
    }

    VideoEngine::instance().setAsyncDecodeEnabled(asyncWasEnabled);
    AppLogging::setEnabled(logsWereEnabled);

    scrubCallback(settings.startTime);
    if (wasPlaying) {
        togglePlaybackCallback();
    }
}
