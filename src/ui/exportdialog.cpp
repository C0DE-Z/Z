#include "media/mediaexporter.h"
#include "ui/editorcontrols.h"
#include "ui/mainwindow.h"
#include "ui/dialoglayout.h"
#include <QDesktopServices>
#include <QUrl>
#include <QStatusBar>
#include "core/project.h"
#include "ui/preferencesdialog.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

namespace {
class ExportConfigDialog : public QDialog {
public:
    ExportConfigDialog(QWidget* parent, int srcW, int srcH, double srcFps, double totalDur, double markIn, double markOut)
        : QDialog(parent), totalDur(totalDur), markIn(markIn), markOut(markOut) {
        setWindowTitle("Export Video");
        setObjectName("exportOptions");
        setMinimumSize(388, 285);
        setModal(true);

        QVBoxLayout* mainLayout = new QVBoxLayout(this);
        mainLayout->setContentsMargins(14, 14, 14, 14);
        mainLayout->setSpacing(10);

        auto* page = new QWidget(this);
        auto* fields = new QVBoxLayout(page);
        fields->setContentsMargins(0, 0, 4, 0);
        fields->setAlignment(Qt::AlignTop);
        fields->setSpacing(UiMetrics::inset);
        auto* form = new QFormLayout();
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setSpacing(8);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        auto* advanced = new QWidget(this);
        advanced->setObjectName("advancedExportOptions");
        auto* detail = new QFormLayout(advanced);
        detail->setContentsMargins(0, 0, 0, 0);
        detail->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        detail->setSpacing(UiMetrics::inset);
        detail->setRowWrapPolicy(QFormLayout::WrapLongRows);

        presetCombo = new FocusWheel<QComboBox>(this);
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

        resCombo = new FocusWheel<QComboBox>(this);
        resCombo->setObjectName("exportResolution");
        resCombo->addItem(QString("Match sequence (%1 × %2)").arg(srcW).arg(srcH), QSize(srcW, srcH));
        resCombo->addItem("1080p Full HD (1920x1080)", QSize(1920, 1080));
        resCombo->addItem("4K Ultra HD (3840x2160)", QSize(3840, 2160));
        resCombo->addItem("720p HD (1280x720)", QSize(1280, 720));
        const QString defaultResolution = PreferencesDialog::getDefaultExportResolution();
        if (defaultResolution.contains("1080", Qt::CaseInsensitive)) resCombo->setCurrentIndex(1);
        else if (defaultResolution.contains("4K", Qt::CaseInsensitive)) resCombo->setCurrentIndex(2);
        else if (defaultResolution.contains("720", Qt::CaseInsensitive)) resCombo->setCurrentIndex(3);
        form->addRow("Resolution:", resCombo);

        fpsCombo = new FocusWheel<QComboBox>(this);
        fpsCombo->setObjectName("exportFrameRate");
        fpsCombo->addItem(QString("Match sequence (%1 fps)").arg(srcFps, 0, 'f', 2), srcFps);
        fpsCombo->addItem("60 fps (Smooth)", 60.0);
        fpsCombo->addItem("30 fps (Standard)", 30.0);
        fpsCombo->addItem("24 fps (Cinematic)", 24.0);
        detail->addRow("Frame rate:", fpsCombo);

        qualityCombo = new FocusWheel<QComboBox>(this);
        qualityCombo->setObjectName("exportQuality");
        qualityCombo->addItem("Archival / Master (CRF 16 - Very High Quality)", 16);
        qualityCombo->addItem("High Quality (CRF 18 - Recommended)", 18);
        qualityCombo->addItem("Balanced (CRF 22 - Standard)", 22);
        qualityCombo->addItem("Web / Social (CRF 26 - Small File)", 26);
        const int qualityIndex = qualityCombo->findData(PreferencesDialog::getDefaultExportCrf());
        qualityCombo->setCurrentIndex(qualityIndex >= 0 ? qualityIndex : 1);
        detail->addRow("Quality:", qualityCombo);

        encoderCombo = new FocusWheel<QComboBox>(this);
        encoderCombo->setObjectName("exportEncoder");
#ifdef Q_OS_MACOS
        encoderCombo->addItem("Auto", static_cast<int>(ExportEncoder::Auto));
        encoderCombo->addItem("GPU: Apple VideoToolbox", static_cast<int>(ExportEncoder::VideoToolbox));
#else
        encoderCombo->addItem("Auto (NVENC when available)", static_cast<int>(ExportEncoder::Auto));
        encoderCombo->addItem("GPU: NVIDIA NVENC", static_cast<int>(ExportEncoder::Nvenc));
        encoderCombo->addItem("GPU: Intel Quick Sync", static_cast<int>(ExportEncoder::QuickSync));
        encoderCombo->addItem("GPU: AMD AMF", static_cast<int>(ExportEncoder::Amf));
#endif
        encoderCombo->addItem("CPU: x264", static_cast<int>(ExportEncoder::X264));
        encoderCombo->setToolTip("GPU encoders are much faster. x264 is slower and makes smaller files at the same quality. "
                                 "A GPU encoder this computer cannot run falls back to x264. Transparent video uses ProRes 4444.");
        detail->addRow("Encoder:", encoderCombo);

        rangeCombo = new FocusWheel<QComboBox>(this);
        rangeCombo->setObjectName("exportRange");
        rangeCombo->addItem(QString("Entire Timeline (0:00 - %1s)").arg(totalDur, 0, 'f', 1), 0);
        if (markIn >= 0.0 && markOut > markIn) {
            rangeCombo->addItem(QString("In/Out Marked Range (%1s - %2s)").arg(markIn, 0, 'f', 1).arg(markOut, 0, 'f', 1), 1);
            rangeCombo->setCurrentIndex(1);
        }
        form->addRow("Range:", rangeCombo);

        includeAudioCheck = new QCheckBox("Include Master Audio (Stereo AAC)", this);
        includeAudioCheck->setObjectName("exportAudio");
        includeAudioCheck->setChecked(true);
        form->addRow("", includeAudioCheck);

        // loudness normalization of the soundtrack (ebu r128 / itu-r bs.1770)
        auto* loudnessRow = new QHBoxLayout();
        normalizeLoudnessCheck = new QCheckBox("Normalize loudness to", this);
        normalizeLoudnessCheck->setObjectName("exportNormalizeLoudness");
        normalizeLoudnessCheck->setToolTip("Measures the exported soundtrack (integrated loudness, ITU-R BS.1770 / EBU R128) and "
            "sets its level to the target. The gain is held back if the sample peak would rise above -1 dBFS; the "
            "result then stays below the target (no limiter is applied).");
        loudnessTargetSpin = new FocusWheel<QDoubleSpinBox>(this);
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
        detail->addRow(loudnessRow);
        loudnessTargetSpin->setAccessibleName("Loudness target");
        chaptersCheck = new QCheckBox("Write sequence markers as chapters", this);
        chaptersCheck->setObjectName("exportChapters");
        chaptersCheck->setToolTip("Each marker in the export range starts a chapter named after it (players and YouTube show them).");
        chaptersCheck->setChecked(QSettings().value("Export/Chapters", false).toBool());
        detail->addRow(chaptersCheck);

        preserveAlphaCheck = new QCheckBox("Preserve transparency (MOV ProRes 4444; slower)", this);
        preserveAlphaCheck->setObjectName("exportAlpha");
        preserveAlphaCheck->setToolTip("Leave this off for ordinary opaque exports. MP4 output cannot preserve alpha.");
        preserveAlphaCheck->setChecked(false);
        detail->addRow(preserveAlphaCheck);

        fields->addLayout(form);
        for (auto* box : {presetCombo, resCombo, rangeCombo, qualityCombo, fpsCombo, encoderCombo}) {
            box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            box->setMinimumContentsLength(12);
            box->setFocusPolicy(Qt::StrongFocus);
            box->setAccessibleDescription(box->currentText());
            connect(box, &QComboBox::currentTextChanged, box, [box](const QString& text) {
                box->setAccessibleDescription(text);
            });
        }
        auto* expand = new QPushButton(this);
        expand->setObjectName("exportAdvanced");
        expand->setCheckable(true);
        expand->setAutoDefault(false);
        expand->setProperty("zRole", "disclosure");
        fields->addWidget(expand);
        fields->addWidget(advanced);
        mainLayout->addWidget(DialogLayout::scrollPage(page, "exportFields"), 1);
        summary = new QLabel(this);
        summary->setObjectName("exportSummary");
        summary->setTextFormat(Qt::PlainText);
        summary->setWordWrap(true);
        summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
        summary->setAccessibleName("Output summary");
        mainLayout->addWidget(summary);
        const auto showDetails = [this, page, expand, advanced](bool expanded) {
            expand->setText(expanded ? "Hide advanced options" : "Advanced options…");
            advanced->setVisible(expanded);
            page->layout()->activate();
            const int width = isVisible() ? this->width() : 492;
            const int pageHeight = std::max(page->sizeHint().height(), page->heightForWidth(width - 48));
            const int height = pageHeight + std::max(56, summary->heightForWidth(width - 28)) + 86;
            DialogLayout::fit(this, QSize(width, height));
        };
        connect(expand, &QPushButton::toggled, this, showDetails);
        connect(presetCombo, &QComboBox::currentIndexChanged, this, [this] {
            applyingPreset = true;
            applyPreset();
            applyingPreset = false;
            updateSummary();
        });
        const auto custom = [this] {
            if (applyingPreset) return;
            presetCombo->setCurrentIndex(0);
            updateSummary();
        };
        for (auto* box : {resCombo, fpsCombo, qualityCombo}) connect(box, &QComboBox::currentIndexChanged, this, custom);
        for (auto* check : {includeAudioCheck, normalizeLoudnessCheck}) connect(check, &QCheckBox::toggled, this, custom);
        connect(loudnessTargetSpin, &QDoubleSpinBox::valueChanged, this, custom);
        connect(preserveAlphaCheck, &QCheckBox::toggled, this, custom);
        connect(encoderCombo, &QComboBox::currentIndexChanged, this, &ExportConfigDialog::updateSummary);
        connect(chaptersCheck, &QCheckBox::toggled, this, &ExportConfigDialog::updateSummary);
        connect(rangeCombo, &QComboBox::currentIndexChanged, this, &ExportConfigDialog::updateSummary);
        updateSummary();

        QHBoxLayout* btnLayout = new QHBoxLayout();
        btnLayout->addStretch();
        QPushButton* cancelBtn = new QPushButton("Cancel", this);
        auto* exportBtn = new QPushButton("Choose destination…", this);
        exportBtn->setProperty("zRole", "primary");
        exportBtn->setDefault(true);
        exportBtn->setObjectName("chooseExportDestination");
        connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
        connect(exportBtn, &QPushButton::clicked, this, &QDialog::accept);
        btnLayout->addWidget(cancelBtn);
        btnLayout->addWidget(exportBtn);
        mainLayout->addLayout(btnLayout);
        showDetails(false);
    }

    bool needsMov() const { return preserveAlphaCheck->isChecked(); }

    ExportSettings getSettings(const QString& outputPath) const {
        ExportSettings s;
        s.outputPath = outputPath;
        QSize sz = resCombo->currentData().toSize();
        s.width = sz.width();
        s.height = sz.height();
        s.fps = fpsCombo->currentData().toDouble();
        s.crf = qualityCombo->currentData().toInt();
        s.includeAudio = includeAudioCheck->isChecked();
        s.normalizeLoudness = s.includeAudio && normalizeLoudnessCheck->isChecked();
        s.loudnessTarget = loudnessTargetSpin->value();
        s.chapters = chaptersCheck->isChecked();
        s.preserveAlpha = preserveAlphaCheck->isChecked();
        QSettings settings;
        settings.setValue("Export/NormalizeLoudness", normalizeLoudnessCheck->isChecked());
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
    void updateSummary() {
        const auto size = resCombo->currentData().toSize();
        const auto fps = fpsCombo->currentData().toDouble();
        const bool audio = includeAudioCheck->isChecked();
        const bool alpha = needsMov();
        const bool normalize = audio && normalizeLoudnessCheck->isChecked();
        normalizeLoudnessCheck->setEnabled(audio);
        loudnessTargetSpin->setEnabled(normalize);
        qualityCombo->setEnabled(!alpha);
        encoderCombo->setEnabled(!alpha);
        const bool marked = rangeCombo->currentData().toInt() == 1;
        const auto duration = marked ? markOut - markIn : totalDur;
        QStringList fields;
        fields << (marked ? "In/Out" : "Entire timeline") << QString::number(duration, 'f', 2) + " s";
        fields << QString("%1 × %2").arg(size.width() & ~1).arg(size.height() & ~1) << QString::number(fps, 'g', 6) + " fps";
        if (alpha) fields << "MOV · ProRes 4444 + alpha";
        else {
            fields << "H.264" << qualityCombo->currentText().section(" (", 0, 0);
            const auto choice = static_cast<ExportEncoder>(encoderCombo->currentData().toInt());
            fields << (choice == ExportEncoder::Auto ? QStringLiteral("Auto encoder")
                       : choice == ExportEncoder::X264 ? QStringLiteral("x264")
                       : "Prefer " + ExportEncoding::label(choice));
        }
        fields << (audio ? "Stereo AAC if available" : "No audio");
        if (normalize) fields << loudnessTargetSpin->text() + " target";
        if (chaptersCheck->isChecked()) fields << "Marker chapters";
        summary->setText(fields.join("  ·  "));
        summary->setAccessibleDescription(summary->text());
    }

    void applyPreset() {
        const QString preset = presetCombo->currentData().toString();
        if (preset == "custom") return;
        struct Values {
            int resolution;   // index in resCombo: 0 source, 1 1080p, 2 4k, 3 720p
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
        preserveAlphaCheck->setChecked(false);
        resCombo->setCurrentIndex(v.resolution);
        fpsCombo->setCurrentIndex(0); // the sequence's own rate
        const int quality = qualityCombo->findData(v.crf);
        if (quality >= 0) qualityCombo->setCurrentIndex(quality);
        includeAudioCheck->setChecked(true);
        normalizeLoudnessCheck->setChecked(v.loudness);
        loudnessTargetSpin->setValue(v.target);
    }

    QLabel* summary = nullptr;
    bool applyingPreset = false;
    double totalDur, markIn, markOut;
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

bool isOriginalMedia(const QString& path) {
    const QFileInfo target(path);
    const auto matches = [&target](const auto& item) {
        if (item.filePath.empty()) return false;
        const QFileInfo source(QString::fromStdString(item.filePath));
#ifdef Q_OS_WIN
        constexpr auto sensitivity = Qt::CaseInsensitive;
#else
        constexpr auto sensitivity = Qt::CaseSensitive;
#endif
        return source.absoluteFilePath().compare(target.absoluteFilePath(), sensitivity) == 0 ||
               (target.exists() && source.exists() && source == target);
    };
    for (const auto& media : Project::instance().media()) if (matches(media)) return true;
    for (const auto& track : Project::instance().getTracks()) {
        for (const auto& clip : track.clips) if (matches(clip)) return true;
    }
    return false;
}
} // namespace

std::optional<ExportSettings> MediaExporter::chooseDestination(QWidget* parent, const QString& projectPath,
        int width, int height, double fps, double duration, double markIn, double markOut) {
    ExportConfigDialog options(parent, width, height, fps, duration, markIn, markOut);
    if (options.exec() != QDialog::Accepted) return {};
    QSettings settings;
    const QString mov = "QuickTime MOV (*.mov)";
    const QString mp4 = "MP4 Video (*.mp4)";
    const auto initial = settings.value("Export/LastFolder").toString();
    const auto folder = !initial.isEmpty() && QDir(initial).exists() ? initial :
                        projectPath.isEmpty() ? QDir::homePath() : QFileInfo(projectPath).absolutePath();
    const auto name = projectPath.isEmpty() ? QStringLiteral("Sequence") : QFileInfo(projectPath).completeBaseName();
    const bool useMp4 = !options.needsMov() && settings.value("Export/Container") == "mp4";
    QFileDialog save(parent, "Save Rendered Video", folder);
    save.setAcceptMode(QFileDialog::AcceptSave);
    save.setNameFilters(options.needsMov() ? QStringList{mov} : QStringList{mov, mp4});
    save.selectNameFilter(useMp4 ? mp4 : mov);
    save.setDefaultSuffix(useMp4 ? "mp4" : "mov");
    save.selectFile(name + "-export");
    QObject::connect(&save, &QFileDialog::filterSelected, &save, [&](const QString& filter) {
        save.setDefaultSuffix(filter == mp4 ? "mp4" : "mov");
    });
    if (save.exec() != QDialog::Accepted) return {};
    const QString output = save.selectedFiles().value(0);
    if (output.isEmpty()) return {};
    const QFileInfo file(output);
    const QString suffix = file.suffix().toLower();
    if ((suffix != "mp4" && suffix != "mov") || (options.needsMov() && suffix != "mov")) {
        QMessageBox::warning(parent, "Check Video Format", options.needsMov() ?
            "Transparent video needs a MOV destination. Nothing was written. Export again with a .mov name." :
            "Use a .mov or .mp4 filename. Nothing was written.");
        return {};
    }
    if (isOriginalMedia(output) || (!projectPath.isEmpty() && QFileInfo(projectPath) == file)) {
        QMessageBox::warning(parent, "Choose Another Name",
            "That file is used in this project. Export with another name to keep your original media intact.");
        return {};
    }
    settings.setValue("Export/LastFolder", file.absolutePath());
    if (!options.needsMov()) settings.setValue("Export/Container", suffix);
    return options.getSettings(file.absoluteFilePath());
}

void MainWindow::showExportResult(const QString& path, const QString& details) {
    auto* result = statusBar()->findChild<QToolButton*>("lastExport");
    if (!result) {
        result = new QToolButton(statusBar());
        result->setObjectName("lastExport");
        result->setAccessibleName("Last successful export");
        result->setText("Last export");
        result->setPopupMode(QToolButton::InstantPopup);
        result->setFocusPolicy(Qt::StrongFocus);
        auto* menu = new QMenu(result);
        result->setMenu(menu);
        menu->addAction("Show in folder", this, [this, result] {
            const QFileInfo file(result->property("path").toString());
            if (!QDesktopServices::openUrl(QUrl::fromLocalFile(file.absolutePath())))
                statusBar()->showMessage("Could not open the export folder. It may have moved.", 4000);
        });
        menu->addAction("Play video", this, [this, result] {
            const QString file = result->property("path").toString();
            if (!QFileInfo::exists(file) || !QDesktopServices::openUrl(QUrl::fromLocalFile(file)))
                statusBar()->showMessage("Could not open the video. Check its location and default player.", 4000);
        });
        menu->addAction("Details…", this, [this, result] {
            QMessageBox::information(this, "Last Export", result->toolTip());
        });
        menu->addSeparator();
        menu->addAction("Dismiss", result, &QWidget::hide);
        statusBar()->insertPermanentWidget(0, result);
    }
    result->setProperty("path", path);
    result->setToolTip(details);
    result->setAccessibleDescription(details);
    result->show();
    statusBar()->showMessage("Exported " + QFileInfo(path).fileName(), 6000);
}
