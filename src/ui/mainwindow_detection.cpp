#include "ui/mainwindow.h"
#include "core/appstate.h"
#include "core/effectmasks.h"
#include "core/timelineedit.h"
#include "engine/builtineffects.h"
#include "engine/generators.h"
#include "engine/yolomodel.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProgressDialog>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStatusBar>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <unordered_map>

namespace {
struct DetectionModel {
    const char* file;
    const char* name;
    const char* use;
    qint64 bytes;
    const char* sha256;
};
constexpr auto kModelSource = "https://huggingface.co/zwh20081/yolo26-onnx";
constexpr auto kModelRevision = "08680d55d85937d5b759a9926fd2b1378d413c74";
constexpr DetectionModel kModels[] = {
    {"yolo26n-seg.onnx", "Nano", "Quick previews", 11218161,
     "7c26e6908a2ded81162e7f40e9b6c783394069bd12d500f0c325afdeb2e644f4"},
    {"yolo26s-seg.onnx", "Small", "Everyday editing", 41911848,
     "66e12271280d46570f6afb3da87521b2392848a52ce27223dcfc801847b07c67"},
    {"yolo26m-seg.onnx", "Medium", "Finer detail", 94615350,
     "4add95cf47b737ba6ad6db84d524cbd6b34cba1c0f08bb5a71f2c2bcde23a900"},
    {"yolo26l-seg.onnx", "Large", "Difficult shots", 112265465,
     "f01538179ba7c810cb114aca380ed4f1cce1a21116280f7431ef9ee75ce119b8"},
    {"yolo26x-seg.onnx", "Extra large", "Most demanding", 251680287,
     "d4a1044d8ab50367daf8732b84387df248534ac3f6cdbe96f23a4dfef40447f6"},
    {"yolo26n.onnx", "Nano", "Quick previews", 9941470,
     "356b2726bbdba982e2a304e14b4d9a18b2726b7705b3206093d21331e4dbdd98"},
    {"yolo26s.onnx", "Small", "Everyday editing", 38290649,
     "47493c1fdc879ddeadff1f16597ab0d9d6434e15d6efc4cf176a51ea88d4f129"},
    {"yolo26m.onnx", "Medium", "Finer detail", 81962721,
     "17d9d4491c8954d69ce95bc8f707d883cae4a1b6508ee9f4dca8e0b38b1addc9"},
    {"yolo26l.onnx", "Large", "Difficult shots", 99612834,
     "61d64b95167210a3445bb4b550be2a3cb777f32e02f71988b6f22c4f200566d0"},
    {"yolo26x.onnx", "Extra large", "Most demanding", 223286978,
     "959f59afec7efc90e41e7f3681086a2c5115278b2471e0d2c0d6818e114b9756"},
};
} // namespace

void MainWindow::onDetectionSettingsChanged() {
    if (!detectSensitivitySlider || !detectMinAreaSlider) return;
    detectionWorkerSettings.sensitivity = detectSensitivitySlider->value() / 100.0f;
    detectionWorkerSettings.minArea = detectMinAreaSlider->value() / 1000.0f;
    scheduleDetectionSettingsRefresh();
}

DetectionWorkerSettings MainWindow::currentDetectionSettings() const {
    DetectionWorkerSettings settings = detectionWorkerSettings;
    settings.peopleDetail = peopleDetailCheck && peopleDetailCheck->isEnabled() && settings.peopleDetail;
    // the gui owns class filtering so existing manual and whole-clip results
    // can be toggled instantly without another heavyweight model pass
    settings.classFilterEnabled = false;
    settings.allowedClasses.clear();
    return settings;
}

void MainWindow::scheduleDetectionSettingsRefresh() {
    if (!detectionSettingsTimer) return;
    detectionSettingsTimer->start();
}

void MainWindow::applyDetectionOverlayOptions() {
    if (!glWidget) return;

    DetectionOverlayOptions options;
    const int style = detectionOverlayStyleCombo ? detectionOverlayStyleCombo->currentData().toInt() : -1;
    const auto shape = detectionShapeCombo ? static_cast<DetectionShape>(detectionShapeCombo->currentData().toInt())
                                          : DetectionShape::Segmentation;
    if (style >= 0) options.style = static_cast<DetectionOverlayStyle>(style);
    else if (shape == DetectionShape::Segmentation) options.style = DetectionOverlayStyle::Silhouette;
    else if (shape == DetectionShape::Ellipse) options.style = DetectionOverlayStyle::Ellipse;
    else options.style = DetectionOverlayStyle::Rectangle;
    // "Match mask" draws boxes where the padded effect mask is
    if (style < 0 && maskPaddingSlider && currentDetectionFrameWidth > 0 && currentDetectionFrameHeight > 0) {
        const float padding = static_cast<float>(maskPaddingSlider->value()) * trackedMaskScale();
        options.padX = padding / static_cast<float>(currentDetectionFrameWidth);
        options.padY = padding / static_cast<float>(currentDetectionFrameHeight);
    }
    options.colorMode = detectionColorModeCombo
        ? static_cast<DetectionColorMode>(detectionColorModeCombo->currentData().toInt())
        : DetectionColorMode::ByTrack;
    options.showLabels = !showDetectionLabelsCheck || showDetectionLabelsCheck->isChecked();
    options.showConfidence = !showDetectionConfidenceCheck || showDetectionConfidenceCheck->isChecked();
    options.showTrackIds = showDetectionTrackIdsCheck && showDetectionTrackIdsCheck->isChecked();
    options.showTrails = !showDetectionTrailsCheck || showDetectionTrailsCheck->isChecked();
    options.showLinks = showDetectionLinksCheck && showDetectionLinksCheck->isChecked();
    options.showCenters = showDetectionCentersCheck && showDetectionCentersCheck->isChecked();
    options.showEspLines = showEspLinesCheck && showEspLinesCheck->isChecked();
    if (style < 0 && shape == DetectionShape::EspLine) options.showEspLines = true;
    options.lineWidth = detectionLineWidthSlider ? detectionLineWidthSlider->value() : 2;
    options.fillOpacity = detectionFillOpacitySlider ? detectionFillOpacitySlider->value() : 0;
    options.labelPointSize = detectionLabelSizeSlider ? detectionLabelSizeSlider->value() : 15;
    options.trailLength = detectionTrailLengthSlider ? detectionTrailLengthSlider->value() : 30;
    options.trailWidth = detectionTrailWidthSlider ? detectionTrailWidthSlider->value() : 2;
    options.trailOpacity = detectionTrailOpacitySlider ? detectionTrailOpacitySlider->value() : 180;
    options.linkDistance = detectionLinkDistanceSlider
        ? detectionLinkDistanceSlider->value() / 100.0f : 0.25f;

    glWidget->setDetectionOverlayOptions(options);
    glWidget->setShowDetections(!showBoxesCheck || showBoxesCheck->isChecked());
}

QJsonObject MainWindow::automaticMaskSettings() const {
    return {{"enabled", applyMaskCheck->isChecked()}, {"shape", detectionShapeCombo->currentData().toInt()},
            {"invert", invertMaskCheck->isChecked()}, {"feather", maskFeatherSlider->value()},
            {"padding", maskPaddingSlider->value()}, {"width", maskOutlineWidthSlider->value()}};
}

void MainWindow::saveAutomaticMask() {
    if (!displayingScan || !applyMaskCheck) return;
    auto* clip = detectionClip(detectionSourceClipId);
    if (!clip || clip->detectionScan.isEmpty()) return;
    if (detectionTrackLocked(detectionSourceClipId)) {
        restoreAutomaticMask(*clip);
        statusBar()->showMessage("Unlock the video track to change the subject mask.", 3500);
        return;
    }
    const auto settings = automaticMaskSettings();
    if (settings == clip->detectionScan.value("effectMask").toObject()) return;
    AppState::instance().pushUndoState();
    clip->detectionScan["effectMask"] = settings;
}

QJsonObject MainWindow::guideSettings() const {
    return {{"show", showBoxesCheck->isChecked()}, {"names", showDetectionLabelsCheck->isChecked()},
            {"confidence", showDetectionConfidenceCheck->isChecked()}, {"ids", showDetectionTrackIdsCheck->isChecked()},
            {"style", detectionOverlayStyleCombo->currentData().toInt()}, {"colors", detectionColorModeCombo->currentData().toInt()},
            {"line", detectionLineWidthSlider->value()}, {"fill", detectionFillOpacitySlider->value()}, {"text", detectionLabelSizeSlider->value()}};
}

void MainWindow::showGuides(const QJsonObject& settings) {
    if (settings.isEmpty() || settings == guideSettings()) return;
    const QScopedValueRollback<bool> restoring(restoringAutomaticMask, true);
    showBoxesCheck->setChecked(settings.value("show").toBool(true));
    showDetectionLabelsCheck->setChecked(settings.value("names").toBool(true));
    showDetectionConfidenceCheck->setChecked(settings.value("confidence").toBool(true));
    showDetectionTrackIdsCheck->setChecked(settings.value("ids").toBool());
    detectionOverlayStyleCombo->setCurrentIndex(std::max(0, detectionOverlayStyleCombo->findData(settings.value("style").toInt(-1))));
    detectionColorModeCombo->setCurrentIndex(std::max(0, detectionColorModeCombo->findData(settings.value("colors").toInt())));
    detectionLineWidthSlider->setValue(settings.value("line").toInt(2));
    detectionFillOpacitySlider->setValue(settings.value("fill").toInt());
    detectionLabelSizeSlider->setValue(settings.value("text").toInt(15));
}

// theres nothing to find in a title or a scene, so the guides of the footage under it stay up
const ProjectClip* MainWindow::scannedBelow(const TimelineTrack* top, const ProjectClip& front, double time) const {
    if (!top || front.generator.empty() || layerCoversFrame(*top, front, layerCompositeFor(*top, front, time))) return nullptr;
    const auto& tracks = Project::instance().getTracks();
    for (auto track = std::make_reverse_iterator(tracks.begin() + (top - tracks.data())); track != tracks.rend(); ++track) {
        if (track->type == TimelineTrackType::Audio || track->hidden) continue;
        for (const auto& clip : track->clips) {
            if (!clip.enabled || clip.generator == Generators::kAdjustment || time < clip.timelineStart || time >= clip.timelineStart + clip.sourceDuration) continue;
            const double at = pictureSourceTime(clip, time);
            if (clip.generator.empty() && !clip.detectionScan.isEmpty() && at >= clip.detectionScan.value("start").toDouble() - 0.0001 &&
                at < clip.detectionScan.value("end").toDouble()) return &clip;
            if (layerCoversFrame(*track, clip, layerCompositeFor(*track, clip, time))) return nullptr;
        }
    }
    return nullptr;
}

// guides end up in the export, so a scanned clip keeps its own
void MainWindow::saveGuides() {
    if (restoringAutomaticMask) return;
    auto* clip = displayingScan ? detectionClip(detectionSourceClipId) : nullptr;
    if (!clip || clip->detectionScan.isEmpty()) {
        looseGuides = guideSettings();
    } else if (detectionTrackLocked(detectionSourceClipId)) {
        const auto saved = clip->detectionScan.value("guides").toObject();
        showGuides(saved.isEmpty() ? looseGuides : saved);
        statusBar()->showMessage("Unlock the video track to change its guides.", 3500);
    } else if (guideSettings() != clip->detectionScan.value("guides").toObject()) {
        AppState::instance().pushUndoState();
        clip->detectionScan["guides"] = guideSettings();
    }
    applyDetectionOverlayOptions();
}

void MainWindow::restoreAutomaticMask(const ProjectClip& clip) {
    if (!applyMaskCheck) return;
    const auto guides = clip.detectionScan.value("guides").toObject();
    showGuides(guides.isEmpty() ? looseGuides : guides);
    const auto settings = clip.detectionScan.value("effectMask").toObject();
    const QSignalBlocker a(applyMaskCheck), b(detectionShapeCombo), c(invertMaskCheck);
    // leave slider signals connected to the numeric readouts, not to project edits
    const QScopedValueRollback<bool> restoring(restoringAutomaticMask, true);
    applyMaskCheck->setChecked(settings.value("enabled").toBool(false));
    const int shape = settings.value("shape").toInt(int(DetectionShape::Segmentation));
    detectionShapeCombo->setCurrentIndex(std::max(0, detectionShapeCombo->findData(shape)));
    invertMaskCheck->setChecked(settings.value("invert").toBool());
    maskFeatherSlider->setValue(settings.value("feather").toInt(6));
    maskPaddingSlider->setValue(settings.value("padding").toInt());
    maskOutlineWidthSlider->setValue(settings.value("width").toInt(6));
    borderWidthRow->setVisible(shape == int(DetectionShape::Outline) || shape == int(DetectionShape::EspLine));
    applyDetectionOverlayOptions();
}

void MainWindow::refreshDetectionMask() {
    if (!glWidget) return;

    updateTrackedMaskControls();
    const bool maskOn = applyMaskCheck && applyMaskCheck->isChecked();
    glWidget->setMaskEnabled(maskOn);
    glWidget->setMaskInverted(invertMaskCheck && invertMaskCheck->isChecked());
    ++maskGeneration;
    const uint64_t generation = maskGeneration;
    if (maskOn && currentDetections.empty()) {
        glWidget->setMaskData(1, 1, std::vector<uint8_t>{0});
        appliedMaskGeneration = generation;
        return;
    }
    if (!maskOn || currentDetectionFrameWidth <= 0 || currentDetectionFrameHeight <= 0) {
        glWidget->setMaskData(0, 0, {});
        appliedMaskGeneration = generation;
        return;
    }

    const DetectionShape shape = detectionShapeCombo
        ? static_cast<DetectionShape>(detectionShapeCombo->currentData().toInt())
        : DetectionShape::Rectangle;
    const float scale = trackedMaskScale();
    const float feather = (maskFeatherSlider ? static_cast<float>(maskFeatherSlider->value()) : 6.0f) * scale;
    const float padding = (maskPaddingSlider ? static_cast<float>(maskPaddingSlider->value()) : 0.0f) * scale;
    const float outlineWidth = (maskOutlineWidthSlider ? static_cast<float>(maskOutlineWidthSlider->value()) : 6.0f) * scale;
    if (!detectionWorker || preparingExportFrame) return;
    const QPointer<MainWindow> window(this);
    detectionWorker->requestMaskBuild(
        currentDetectionFrameWidth, currentDetectionFrameHeight, currentDetections,
        feather, shape, outlineWidth, padding, generation,
        [window](DetectionWorkerResult&& result) {
            if (window) window->postDetectionWorkerResult(std::move(result));
        });
}

void MainWindow::refreshDetectionMaskTargets() {
    // which shader effects of the selected clip the tracked-subject mask
    // limits: the same references as their "applies to" in active effects
    if (!detectionMaskEffectTargets || !detectionMaskAllEffectsCheck) return;
    syncingDetectionMaskTargets = true;
    const QSignalBlocker blocker(detectionMaskEffectTargets);
    const QSignalBlocker allEffectsBlocker(detectionMaskAllEffectsCheck);
    detectionMaskEffectTargets->clear();

    bool all = true;
    int count = 0;
    if (const ProjectClip* clip = currentClip()) {
        for (const auto& effect : clip->effects) {
            if (BuiltinEffects::isDecoderEffect(effect.pluginId) || !isListedEffect(effect)) continue;
            auto* item = new QListWidgetItem(effectLabel(effect), detectionMaskEffectTargets);
            item->setData(Qt::UserRole, QString::fromStdString(effect.instanceId));
            const bool tracked = EffectMasks::findRef(effect, EffectMasks::kTrackedSubjects) != nullptr;
            item->setSelected(tracked);
            all = all && tracked;
            ++count;
        }
    }
    const bool editable = canEditMasks();
    detectionMaskAllEffectsCheck->setChecked(count == 0 || all);
    detectionMaskAllEffectsCheck->setEnabled(editable && count > 0);
    detectionMaskEffectTargets->setEnabled(editable && count > 0 && !all);
    detectionMaskEffectTargets->setVisible(count > 0 && !all);
    syncingDetectionMaskTargets = false;
}

void MainWindow::updateDetectionMaskTargets() {
    if (syncingDetectionMaskTargets || !detectionMaskEffectTargets || !detectionMaskAllEffectsCheck) return;
    ProjectClip* clip = currentClip();
    if (!clip || !canEditMasks()) return;
    const bool all = detectionMaskAllEffectsCheck->isChecked();
    std::set<std::string> wanted;
    for (int row = 0; row < detectionMaskEffectTargets->count(); ++row) {
        const auto* item = detectionMaskEffectTargets->item(row);
        if (all || item->isSelected()) wanted.insert(item->data(Qt::UserRole).toString().toStdString());
    }
    bool changed = false;
    for (const auto& effect : clip->effects) {
        if (BuiltinEffects::isDecoderEffect(effect.pluginId) || !isListedEffect(effect)) continue;
        const bool tracked = EffectMasks::findRef(effect, EffectMasks::kTrackedSubjects) != nullptr;
        changed = changed || tracked != (wanted.count(effect.instanceId) > 0);
    }
    if (changed) {
        AppState::instance().pushUndoState();
        for (auto& effect : clip->effects) {
            if (BuiltinEffects::isDecoderEffect(effect.pluginId) || !isListedEffect(effect)) continue;
            const EffectMaskRef* ref = EffectMasks::findRef(effect, EffectMasks::kTrackedSubjects);
            const bool outside = ref && ref->outside;
            EffectMasks::setRef(effect, EffectMasks::kTrackedSubjects, wanted.count(effect.instanceId) > 0, outside);
        }
    }
    {
        const QSignalBlocker blocker(detectionMaskEffectTargets);
        if (all) {
            for (int row = 0; row < detectionMaskEffectTargets->count(); ++row) {
                detectionMaskEffectTargets->item(row)->setSelected(true);
            }
        }
        detectionMaskEffectTargets->setEnabled(!all && detectionMaskEffectTargets->count() > 0);
        detectionMaskEffectTargets->setVisible(!all && detectionMaskEffectTargets->count() > 0);
    }
    if (changed) {
        updateEffectMaskBadges();
        onTimelineScrubbed(currentPlayhead);
    }
}

bool MainWindow::detectionTrackLocked(const QString& clipId) const {
    if (clipId.isEmpty()) return false;
    const auto& tracks = Project::instance().getTracks();
    const auto location = TimelineEdit::findClip(tracks, clipId.toStdString());
    return location && tracks[location.track].locked;
}

ProjectClip* MainWindow::detectionClip(const QString& id) {
    if (id.isEmpty()) return nullptr;
    const auto key = id.toStdString();
    for (auto& track : Project::instance().getTracks()) {
        if (track.type != TimelineTrackType::Video) continue;
        for (auto& clip : track.clips) if (clip.id == key) return &clip;
    }
    return nullptr;
}

// store each sample independently. undo snapshots share unchanged values;
// playback only needs to read the two samples bracketing the playhead
QJsonArray MainWindow::encodeSample(const DetectionWorkerResult& result) {
    const auto points = [](const auto& path) {
        // a fiftieth of a pixel is plenty, all the digits made projects huge
        const auto shorter = [](float v) { return std::round(double(v) * 1e5) / 1e5; };
        QJsonArray data;
        for (const auto& point : path) {
            data.append(shorter(point.x));
            data.append(shorter(point.y));
        }
        return data;
    };
    QJsonArray boxes;
    for (const auto& box : result.detections) {
        QJsonArray fields{box.trackId, QString::fromStdString(box.label), box.confidence,
            box.x, box.y, box.w, box.h, points(box.trail), points(box.outline), box.outlineIsSemantic};
        if (box.recovered || box.estimatedOutline || box.interpolated) {
            fields.append(QJsonObject{{"recovered", box.recovered}, {"estimatedOutline", box.estimatedOutline},
                                      {"interpolated", box.interpolated}});
        }
        boxes.append(fields);
    }
    return {result.sourceTime, result.width, result.height, boxes};
}

MainWindow::CachedDetectionSample MainWindow::decodeSample(const QJsonValue& value) {
    const auto row = value.toArray();
    if (row.size() != 4) return {};
    CachedDetectionSample sample{row.at(0).toDouble(), row.at(1).toInt(), row.at(2).toInt(), {}};
    const auto readPoints = [](const QJsonArray& coords, auto& path) {
        for (qsizetype i = 1; i < coords.size(); i += 2) {
            path.push_back({float(coords.at(i-1).toDouble()), float(coords.at(i).toDouble())});
        }
    };
    for (const auto& entry : row.at(3).toArray()) {
        const auto fields = entry.toArray();
        if (fields.size() < 10) continue;
        DetectionBox box;
        box.trackId = fields.at(0).toInt();
        box.label = fields.at(1).toString().toStdString();
        box.confidence = fields.at(2).toDouble();
        box.x = fields.at(3).toDouble();
        box.y = fields.at(4).toDouble();
        box.w = fields.at(5).toDouble();
        box.h = fields.at(6).toDouble();
        readPoints(fields.at(7).toArray(), box.trail);
        readPoints(fields.at(8).toArray(), box.outline);
        box.outlineIsSemantic = fields.at(9).toBool();
        if (fields.size() > 10) {
            const auto evidence = fields.at(10).toObject();
            box.recovered = evidence.value("recovered").toBool();
            box.estimatedOutline = evidence.value("estimatedOutline").toBool();
            box.interpolated = evidence.value("interpolated").toBool();
        }
        sample.detections.push_back(std::move(box));
    }
    return sample;
}

void MainWindow::saveTrackVisibility() {
    auto* clip = detectionClip(detectionSourceClipId);
    if (!displayingScan || !clip) return;
    if (detectionTrackLocked(detectionSourceClipId)) {
        auto& rejected = rejectedDetectionTracks[clip->id];
        rejected.clear();
        for (const auto& id : clip->detectionScan.value("hidden").toArray()) rejected.insert(id.toInt());
        statusBar()->showMessage("Unlock the video track to change visible subjects.", 3500);
        return;
    }
    QJsonArray hidden;
    for (int id : rejectedDetectionTracks[clip->id]) hidden.append(id);
    if (hidden == clip->detectionScan.value("hidden").toArray()) return;
    AppState::instance().pushUndoState();
    clip->detectionScan["hidden"] = hidden;
}

void MainWindow::renameDetectionTrack() {
    const QString clipId = detectionSourceClipId;
    auto* clip = detectionClip(clipId);
    auto* item = detectionList->currentItem();
    if (!displayingScan || !clip || !item || clip->detectionScan.isEmpty()) {
        scanStatus->setText("Select a tracked object from a completed scan to rename it.");
        return;
    }
    if (detectionTrackLocked(clipId)) {
        scanStatus->setText("Unlock the video track to rename subjects.");
        return;
    }
    const QString id = item->data(Qt::UserRole).toString();
    const auto revision = clip->detectionScan.value("revision");
    auto names = clip->detectionScan.value("names").toObject();
    bool ok = false;
    const auto name = QInputDialog::getText(this, "Rename Track", "Name tag (blank restores the model label):",
        QLineEdit::Normal, names.value(id).toString(), &ok).trimmed().left(96);
    clip = detectionClip(clipId);
    if (!ok || !clip || detectionTrackLocked(clipId) || clip->detectionScan.value("revision") != revision ||
        name == names.value(id).toString()) return;
    AppState::instance().pushUndoState();
    if (name.isEmpty()) names.remove(id);
    else names.insert(id, name);
    clip->detectionScan["names"] = names;
    applyCurrentDetectionFilters();
}

void MainWindow::clearSelectedScan() {
    if (detectionScanInProgress) cancelDetectionScan();
    if (auto* clip = detectionClip(detectionSourceClipId); clip && !clip->detectionScan.isEmpty()) {
        if (detectionTrackLocked(detectionSourceClipId)) {
            scanStatus->setText("Unlock the video track to clear this scan.");
            return;
        }
        AppState::instance().pushUndoState();
        clip->detectionScan = {};
    }
    clearDetections();
    scanStatus->setText("Cleared current detections.");
}

void MainWindow::clearDetections() {
    ++detectionGeneration;
    ++maskGeneration;
    ++detectionScanGeneration;
    if (detectionWorker) detectionWorker->cancelScan();
    setScanBusy(false);
    if (featureStatus && pendingScan.contains("pointMask")) featureStatus->setText("Tracking cancelled. No keys applied.");
    currentDetections.clear();
    rawCurrentDetections.clear();
    detectionSourceClipId.clear();
    lastDetectionPlayhead = -1.0;
    currentDetectionFrameWidth = 0;
    currentDetectionFrameHeight = 0;
    detectionWorkerTrackClipId.clear();
    detectionWorkerTrackSourceTime = -1.0;
    rejectedDetectionTracks.clear();
    displayingScan = false;
    pendingScan = {};
    pendingSamples = {};
    pendingPages = {};
    pendingClipId.clear();
    if (scanProgress) { scanProgress->setRange(0, 1); scanProgress->setValue(0); }
    if (detectionList) detectionList->clear();
    if (glWidget) {
        glWidget->setDetections({});
        glWidget->setMaskData(0, 0, {});
        glWidget->setMaskEnabled(false);
    }
    if (applyMaskCheck) {
        const QSignalBlocker blocker(applyMaskCheck);
        applyMaskCheck->setChecked(false);
    }
    if (statusBar()) statusBar()->showMessage("Detections cleared", 2000);
}

void MainWindow::restoreClassFilter(const QJsonValue& selection) {
    if (!detectionClassList) return;
    activeClassFilter = selection;
    detectionClassFilterEnabled = selection.isArray();
    allowedDetectionClasses.clear();
    for (const auto& name : selection.toArray()) allowedDetectionClasses.insert(name.toString().toStdString());
    const QSignalBlocker blocker(detectionClassList);
    for (int row = 0; row < detectionClassList->count(); ++row) {
        auto* item = detectionClassList->item(row);
        const auto name = item->data(Qt::UserRole).toString().toStdString();
        const bool keep = !detectionClassFilterEnabled || allowedDetectionClasses.contains(name);
        item->setCheckState(keep ? Qt::Checked : Qt::Unchecked);
    }
    clearClassFilter->setVisible(detectionClassFilterEnabled);
}

void MainWindow::updateClassFilterFromUi() {
    if (!detectionClassList) return;
    QJsonArray names;
    for (int row = 0; row < detectionClassList->count(); ++row) {
        const auto* item = detectionClassList->item(row);
        if (item->checkState() == Qt::Checked) names.append(item->data(Qt::UserRole).toString());
    }
    const QJsonValue selection = names.size() == detectionClassList->count()
        ? QJsonValue(QJsonValue::Undefined) : QJsonValue(names);
    if (auto* clip = displayingScan ? detectionClip(detectionSourceClipId) : nullptr) {
        auto& scan = clip->detectionScan;
        if (detectionTrackLocked(detectionSourceClipId)) {
            restoreClassFilter(scan.value("classFilter"));
            statusBar()->showMessage("Unlock the video track to filter this scan.", 3500);
            return;
        }
        if (selection.isArray() && scan.value("model").toString() != QFileInfo(loadedYoloModelPath).fileName()) {
            restoreClassFilter(scan.value("classFilter"));
            statusBar()->showMessage("Load the model used by this scan before filtering its classes.", 5000);
            return;
        }
        if (!scan.isEmpty() && selection != scan.value("classFilter")) {
            AppState::instance().pushUndoState();
            scan.insert("classFilter", selection);
        }
    }
    restoreClassFilter(selection);
    applyCurrentDetectionFilters();
}

void MainWindow::refreshDetectionList() {
    if (!detectionList) return;
    const QSignalBlocker blocker(detectionList);
    const int selectedId = detectionList->currentItem() ? detectionList->currentItem()->data(Qt::UserRole).toInt() : -1;
    const auto* clip = displayingScan ? detectionClip(detectionSourceClipId) : nullptr;
    const auto names = clip ? clip->detectionScan.value("names").toObject() : QJsonObject{};
    detectionList->clear();

    const auto rejectedIt = rejectedDetectionTracks.find(detectionSourceClipId.toStdString());
    for (const auto& box : rawCurrentDetections) {
        if (detectionClassFilterEnabled && !allowedDetectionClasses.contains(box.label)) continue;
        const QString track = box.trackId > 0 ? QString("#%1  ").arg(box.trackId) : QString();
        QString evidence = box.interpolated ? "estimated" : QString::number(qRound(box.confidence * 100)) + "%";
        if (box.recovered) evidence += " · recovered";
        if (!box.interpolated && box.estimatedOutline) evidence += " · estimated outline";
        auto* item = new QListWidgetItem(QString("%1%2  ·  %3")
            .arg(track)
            .arg(names.value(QString::number(box.trackId)).toString(QString::fromStdString(box.label.empty() ? "object" : box.label)))
            .arg(evidence), detectionList);
        item->setToolTip(QString("%1 × %2 px · %3 · %4").arg(qRound(box.w * currentDetectionFrameWidth))
            .arg(qRound(box.h * currentDetectionFrameHeight)).arg(box.outlineIsSemantic ? "Silhouette" : "Box").arg(evidence));
        if (box.trackId > 0) {
            item->setData(Qt::UserRole, box.trackId);
            if (selectedId == box.trackId) detectionList->setCurrentItem(item);
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            const bool rejected = rejectedIt != rejectedDetectionTracks.end() &&
                rejectedIt->second.contains(box.trackId);
            item->setCheckState(rejected ? Qt::Unchecked : Qt::Checked);
        }
    }
}

void MainWindow::applyCurrentDetectionFilters() {
    currentDetections.clear();
    const auto* clip = displayingScan ? detectionClip(detectionSourceClipId) : nullptr;
    const auto names = clip ? clip->detectionScan.value("names").toObject() : QJsonObject{};
    const auto rejectedIt = rejectedDetectionTracks.find(detectionSourceClipId.toStdString());
    for (const auto& box : rawCurrentDetections) {
        if (detectionClassFilterEnabled && !allowedDetectionClasses.contains(box.label)) continue;
        if (box.trackId > 0 && rejectedIt != rejectedDetectionTracks.end() &&
            rejectedIt->second.contains(box.trackId)) {
            continue;
        }
        currentDetections.push_back(box);
        const auto alias = names.value(QString::number(box.trackId)).toString();
        if (!alias.isEmpty()) currentDetections.back().label = alias.toStdString();
    }
    refreshDetectionList();
    if (glWidget) {
        glWidget->setDetections(currentDetections);
        applyDetectionOverlayOptions();
    }
    refreshDetectionMask();
}

void MainWindow::applyDetectionResults(
    std::vector<DetectionBox> detections,
    const QString& sourceClipId,
    double sourceTime,
    int width,
    int height,
    bool fromPrecomputedScan) {
    displayingScan = fromPrecomputedScan;
    rawCurrentDetections = std::move(detections);
    detectionSourceClipId = sourceClipId;
    lastDetectionPlayhead = sourceTime;
    currentDetectionFrameWidth = width;
    currentDetectionFrameHeight = height;
    applyCurrentDetectionFilters();
}

MainWindow::CachedDetectionSample MainWindow::sampleScan(const ProjectClip& clip, double sourceTime) const {
    const auto& scan = clip.detectionScan;
    const ScanPages::View samples(scan);
    if (samples.isEmpty() || scan.value("path").toString() != QString::fromStdString(clip.filePath) ||
        sourceTime < scan.value("start").toDouble() - 0.0001 || sourceTime >= scan.value("end").toDouble()) return {};
    const auto after = samples.lower(sourceTime + 1e-8);
    const auto previous = decodeSample(samples.at(std::max<qsizetype>(0, after - 1)));
    const auto next = after < samples.size() ? decodeSample(samples.at(after)) : CachedDetectionSample{};
    const CachedDetectionSample* first = &previous;
    const CachedDetectionSample* second = next.sourceTime > first->sourceTime ? &next : nullptr;
    auto trackedDetections = first->detections;
    const auto motion = detectionTrackMotionCombo
        ? static_cast<DetectionTrackMotion>(detectionTrackMotionCombo->currentData().toInt())
        : DetectionTrackMotion::Stepped;
    const CachedDetectionSample* geometrySample = first;
    if (second && motion == DetectionTrackMotion::NearestSample &&
        sourceTime - first->sourceTime > second->sourceTime - sourceTime) {
        trackedDetections = second->detections;
        geometrySample = second;
    } else if (second && motion == DetectionTrackMotion::Smooth) {
        const float progress = std::clamp(static_cast<float>((sourceTime - first->sourceTime) /
            (second->sourceTime - first->sourceTime)), 0.0f, 1.0f);
        std::unordered_map<int, const DetectionBox*> byId;
        for (const auto& candidate : second->detections) byId.emplace(candidate.trackId, &candidate);
        for (auto& box : trackedDetections) {
            const auto it = byId.find(box.trackId);
            if (box.trackId <= 0 || it == byId.end()) continue;
            const auto* match = it->second;
            const float x = box.x, y = box.y, w = box.w, h = box.h;
            box.x += (match->x - box.x) * progress;
            box.y += (match->y - box.y) * progress;
            box.w += (match->w - box.w) * progress;
            box.h += (match->h - box.h) * progress;
            if (progress > 0.0001f) {
                box.interpolated = true;
                box.estimatedOutline = box.outlineIsSemantic;
                box.confidence = 0;
            }
            // keep the semantic outline attached to the interpolated bounds
            for (auto& point : box.outline) {
                point.x = box.x + (point.x - x) * box.w / std::max(w, 0.00001f);
                point.y = box.y + (point.y - y) * box.h / std::max(h, 0.00001f);
            }
        }
    }

    return {sourceTime, geometrySample->width, geometrySample->height, std::move(trackedDetections)};
}

bool MainWindow::applyPrecomputedDetectionsForClip(const ProjectClip& clip, double sourceTime) {
    const auto& scan = clip.detectionScan;
    auto sample = sampleScan(clip, sourceTime);
    if (sample.width <= 0 || sample.height <= 0) {
        if (displayingScan) {
            const QSignalBlocker blocker(applyMaskCheck);
            applyMaskCheck->setChecked(false);
            showGuides(looseGuides);
            restoreClassFilter(QJsonValue::Undefined);
            applyDetectionResults({}, {}, -1, 0, 0);
        }
        return false;
    }
    restoreAutomaticMask(clip);
    if (scan.value("classFilter") != activeClassFilter) restoreClassFilter(scan.value("classFilter"));
    auto& hidden = rejectedDetectionTracks[clip.id];
    hidden.clear();
    for (const auto& id : scan.value("hidden").toArray()) hidden.insert(id.toInt());
    applyDetectionResults(std::move(sample.detections), QString::fromStdString(clip.id), sourceTime,
        sample.width, sample.height, true);
    return true;
}

void MainWindow::postDetectionWorkerResult(DetectionWorkerResult&& result) {
    const QPointer<MainWindow> window(this);
    if (!window) return;
    const auto payload = std::make_shared<DetectionWorkerResult>(std::move(result));
    QMetaObject::invokeMethod(window.data(), [window, payload] {
        if (window) window->handleDetectionWorkerResult(payload);
    }, Qt::QueuedConnection);
}

void MainWindow::handleDetectionWorkerResult(const std::shared_ptr<DetectionWorkerResult>& result) {
    if (!result) return;

    switch (result->type) {
    case DetectionWorkerResultType::ModelLoaded: {
        if (result->generation != modelLoadGeneration) return;
        yoloModelReady = result->modelReady;
        const QString path = QString::fromStdString(result->modelPath);
        loadingYoloModelPath.clear();
        // only a successful load is shown as loaded; the previous model is
        // unloaded by the worker either way
        for (auto& entry : yoloModels) {
            if (entry.state == YoloModelEntry::State::Loaded || entry.state == YoloModelEntry::State::Loading) {
                entry.state = YoloModelEntry::State::Available;
            }
        }
        if (YoloModelEntry* entry = yoloModelEntry(path)) {
            entry->state = result->success ? YoloModelEntry::State::Loaded : YoloModelEntry::State::Failed;
            entry->detail = QString::fromStdString(result->status);
            if (result->success) {
                entry->task = QString::fromStdString(result->modelTask);
                entry->classNames = result->classNames;
                entry->classSource = QString::fromStdString(result->classSource);
            }
        }
        loadedYoloModelPath = result->success ? path : QString();
        if (result->success) {
            rememberYoloModel(path);
            setDetectionClasses(result->classNames, QString::fromStdString(result->classSource), QString());
            updateYoloInputSizeOptions(result->inputSize, result->inputFixed);
        } else {
            updateYoloInputSizeOptions(0, false);
            const auto* entry = yoloModelEntry(path);
            if (entry) setDetectionClasses(entry->classNames, entry->classSource, "Load failed. Filtering is unavailable.");
            else setDetectionClasses({}, QString(), "Load failed. Choose another model.");
        }
        populateYoloModelCombo(path);
        detectionStatusLabel->clear();
        statusBar()->showMessage(result->success ? "Loaded " + QFileInfo(path).fileName() : QString::fromStdString(result->status),
                                 result->success ? 3500 : 10000);
        if (result->success && !displayingScan) queueDetectionForCurrentFrame(true);
        return;
    }

    case DetectionWorkerResultType::FrameDetected:
        if (result->generation == liveInFlight) liveInFlight = 0;
        if (result->generation != detectionGeneration || preparingExportFrame) return;
        if (!result->success) {
            applyDetectionResults({}, {}, -1, 0, 0);
            if (detectionStatusLabel) detectionStatusLabel->setText(QString::fromStdString(result->status));
            if (statusBar()) statusBar()->showMessage(QString::fromStdString(result->status), 5000);
            return;
        }
        applyDetectionResults(std::move(result->detections), QString::fromStdString(result->sourceClipId),
            result->sourceTime, result->width, result->height);
        if (detectionStatusLabel) detectionStatusLabel->setText(QString::fromStdString(result->status));
        if (statusBar()) statusBar()->showMessage(
                QString("Detected %1 object(s)").arg(currentDetections.size()), 2500);
        return;

    case DetectionWorkerResultType::MaskBuilt:
        if (result->generation != maskGeneration || !applyMaskCheck || !applyMaskCheck->isChecked()) return;
        if (glWidget) glWidget->setMaskData(result->width, result->height, std::move(result->mask));
        appliedMaskGeneration = result->generation;
        return;

    case DetectionWorkerResultType::ScanStarted:
        if (result->generation != detectionScanGeneration) return;
        scanClock.restart();
        scanProgress->setRange(0, result->sampleCount);
        scanProgress->setValue(0);
        scanStatus->setText(QString::fromStdString(result->status));
        return;
    case DetectionWorkerResultType::ScanSample: {
        if (result->generation != detectionScanGeneration) return;
        if (pendingScan.contains("pointMask")) pendingSamples.append(encodeSample(*result));
        else pendingPages.append(encodeSample(*result));
        if (pendingScan.contains("pointMask") && featureStatus) {
            featureStatus->setText(QString("%1 / %2 · %3 · pause/cancel in Detect → Scan")
                .arg(result->sampleIndex).arg(result->sampleCount).arg(QString::fromStdString(result->status)));
        }
        if (result->bufferedSample) return;
        [[fallthrough]];
    }
    case DetectionWorkerResultType::ScanProgress: {
        if (result->generation != detectionScanGeneration) return;
        scanProgress->setValue(result->sampleIndex);
        const double seconds = scanClock.elapsed() / 1000.0;
        QString eta;
        if (result->sampleIndex >= 3 && seconds > 1.0) {
            const auto remaining = qRound(seconds * (result->sampleCount - result->sampleIndex) / result->sampleIndex);
            eta = QString(" · about %1 s left").arg(remaining);
        }
        scanStatus->setText(QString("%1 · %2 samples/s · %3 s elapsed%4")
            .arg(QString::fromStdString(result->status))
            .arg(result->sampleIndex / std::max(0.001, seconds), 0, 'f', 1)
            .arg(seconds, 0, 'f', 1).arg(eta));
        return;
    }
    case DetectionWorkerResultType::ScanFinished: {
        if (result->generation != detectionScanGeneration) return;
        if (scanProgress->maximum() == 0) scanProgress->setRange(0, 1);
        setScanBusy(false);
        auto* clip = detectionClip(pendingClipId);
        QString message = QString::fromStdString(result->status);
        if (pendingScan.contains("pointMask")) {
            message = commitPointTrack(*result);
            if (featureStatus) featureStatus->setText(message);
        } else if (result->success && !result->cancelled) {
            if (detectionTrackLocked(pendingClipId)) {
                message = "Scan not applied. The destination track is locked.";
            } else if (!clip || QString::fromStdString(clip->filePath) != pendingScan.value("path").toString() ||
                clip->sourceStart != pendingScan.value("trim").toDouble() ||
                clip->sourceDuration != pendingScan.value("duration").toDouble() ||
                clip->detectionScan.value("revision").toString() != pendingScan.value("baseRevision").toString() ||
                pendingPages.size() != result->sampleCount || !pendingPages.size()) {
                message = "Scan not applied. Clip changed or samples were incomplete. Scan again.";
            } else {
                const bool marked = pendingScan.take("marked").toBool();
                pendingScan.remove("baseRevision");
                pendingScan.remove("trim");
                pendingScan.remove("duration");
                pendingScan["pages"] = pendingPages.finish();
                auto maskOptions = automaticMaskSettings();
                maskOptions["enabled"] = autoMaskOnBake->isChecked();
                pendingScan["effectMask"] = maskOptions;
                if (const auto guides = clip->detectionScan.value("guides").toObject(); !guides.isEmpty()) pendingScan["guides"] = guides;
                int detached = 0;
                const auto completed = marked ? ScanPages::replace(clip->detectionScan, ScanPages::View(pendingScan),
                    pendingScan.value("start").toDouble(), pendingScan.value("end").toDouble(), detached) : pendingScan;
                if (completed.isEmpty()) message = "Range could not be reconciled. Original scan kept.";
                else {
                    AppState::instance().pushUndoState();
                    clip->detectionScan = completed;
                    if (maskOptions.value("enabled").toBool()) ensureTrackedSubjectRefs(*clip);
                    rejectedDetectionTracks.erase(clip->id);
                    subjectBrowser->clear();
                    if (detectPanelVisible && detectionPages->currentIndex() == 0) {
                        detectionPages->setCurrentIndex(1);
                        browseSubjects();
                    }
                    if (latestDetectionFrameClipId == pendingClipId) {
                        applyPrecomputedDetectionsForClip(*clip, latestDetectionFrameSourceTime);
                    }
                    message = QString("Scan complete · %1 samples in %2 s. Save the project to keep it.")
                        .arg(result->sampleCount).arg(scanClock.elapsed() / 1000.0, 0, 'f', 1);
                    if (marked) message += QString(" %1 new or ambiguous IDs. Check both boundaries.").arg(detached);
                }
            }
        }
        pendingPages = {};
        pendingSamples = {};
        pendingClipId.clear();
        pendingScan = {};
        scanStatus->setText(message);
        statusBar()->showMessage(message, 6000);
        return;
    }
    }
}

void MainWindow::queueDetectionForCurrentFrame(bool forceTrackingReset) {
    if (!detectionWorker || detectionScanInProgress || preparingExportFrame) return;
    if (latestDetectionFrame && !latestDetectionFrameClipId.isEmpty()) {
        const QString sourceClipId = latestDetectionFrameClipId;
        const double sourceTime = latestDetectionFrameSourceTime;
        const bool resetTracking = forceTrackingReset || sourceClipId != detectionWorkerTrackClipId ||
            (detectionWorkerTrackSourceTime >= 0.0 &&
                (sourceTime + 0.001 < detectionWorkerTrackSourceTime || sourceTime - detectionWorkerTrackSourceTime > 1.0));
        detectionWorkerTrackClipId = sourceClipId;
        detectionWorkerTrackSourceTime = sourceTime;
        const uint64_t generation = ++detectionGeneration;
        const QPointer<MainWindow> window(this);
        detectionWorker->requestFrameDetection(latestDetectionFrame, sourceClipId.toStdString(), sourceTime,
            currentDetectionSettings(), resetTracking, generation,
            [window](DetectionWorkerResult&& result) {
                if (window) window->postDetectionWorkerResult(std::move(result));
            });
        if (detectionStatusLabel) detectionStatusLabel->setText("Detecting current frame on the background worker…");
        return;
    }

    const ProjectClip* clip = currentClip();
    if (!clip) {
        if (statusBar()) statusBar()->showMessage("No clip under playhead to detect", 2500);
        return;
    }
    const double sourceTime = clip->sourceStart + clipLocalPlayhead(*clip);
    queueDetectionForSource(QString::fromStdString(clip->filePath), QString::fromStdString(clip->id),
        sourceTime, forceTrackingReset);
}

void MainWindow::queueDetectionForSource(
    const QString& sourcePath,
    const QString& sourceClipId,
    double sourceTime,
    bool forceTrackingReset) {
    if (!detectionWorker || sourcePath.isEmpty() || sourceClipId.isEmpty()) return;
    const bool resetTracking = forceTrackingReset || sourceClipId != detectionWorkerTrackClipId ||
        (detectionWorkerTrackSourceTime >= 0.0 &&
            (sourceTime + 0.001 < detectionWorkerTrackSourceTime || sourceTime - detectionWorkerTrackSourceTime > 1.0));
    detectionWorkerTrackClipId = sourceClipId;
    detectionWorkerTrackSourceTime = sourceTime;
    const uint64_t generation = ++detectionGeneration;
    const QPointer<MainWindow> window(this);
    detectionWorker->requestSourceFrameDetection(sourcePath.toStdString(), sourceClipId.toStdString(), sourceTime,
        currentDetectionSettings(), resetTracking, generation,
        [window](DetectionWorkerResult&& result) {
            if (window) window->postDetectionWorkerResult(std::move(result));
        });
    if (detectionStatusLabel) detectionStatusLabel->setText("Decoding and detecting on the background worker…");
}

void MainWindow::runDetectionOnCurrentFrame() {
    queueDetectionForCurrentFrame();
}

void MainWindow::followMaskPoint(bool backwards) {
    if (!detectionWorker || detectionScanInProgress || !loadingYoloModelPath.isEmpty()) {
        featureStatus->setText("Finish or cancel the current analysis first.");
        return;
    }
    MaskOwner owner;
    auto* mask = editableMask(&owner);
    auto* clip = currentClip();
    if (!mask || !clip || owner.layer || !detectionClip(QString::fromStdString(clip->id)) ||
        currentPlayhead < clip->timelineStart || currentPlayhead >= clip->timelineStart + clip->sourceDuration) {
        featureStatus->setText("Select a video clip mask and place the playhead inside it.");
        return;
    }
    // content time (footage seconds): backwards = towards earlier footage
    double duration = backwards ? owner.localTime : clip->sourceSpan() - owner.localTime;
    // in/out marks limit the solve to the footage on their side of the playhead
    for (const double mark : {markIn, markOut}) {
        if (mark < 0.0) continue;
        const double content = clip->contentAtTimeline(mark);
        if (backwards ? content < owner.localTime : content > owner.localTime) {
            duration = std::min(duration, std::abs(content - owner.localTime));
        }
    }
    if (duration < 0.001) {
        featureStatus->setText("No frames in that direction.");
        return;
    }
    auto settings = currentDetectionSettings();
    settings.followPoint = true;
    settings.backwards = backwards;
    settings.seedX = mask->evalProp(mask->posXCurve, mask->posX, owner.localTime);
    settings.seedY = 1.0 - mask->evalProp(mask->posYCurve, mask->posY, owner.localTime);
    pendingClipId = QString::fromStdString(clip->id);
    pendingSamples = {};
    const double seed = clip->sourceStart + owner.localTime;
    pendingScan = {{"pointMask", QString::fromStdString(mask->id)}, {"path", QString::fromStdString(clip->filePath)},
        {"trim", clip->sourceStart}, {"duration", clip->sourceDuration}, {"start", seed}, {"backwards", backwards}};
    setScanBusy(true);
    scanProgress->setRange(0, 0);
    featureStatus->setText("Tracking center… Pause or cancel in Detect → Scan.");
    const QPointer<MainWindow> window(this);
    detectionWorker->requestClipScan(clip->filePath, clip->id, seed, duration, 0.01, settings, ++detectionScanGeneration,
        [window](DetectionWorkerResult&& result) {
            if (window) window->postDetectionWorkerResult(std::move(result));
        });
}

QString MainWindow::commitPointTrack(const DetectionWorkerResult& result) {
    const auto reason = QString::fromStdString(result.status);
    if (!result.success || result.cancelled || pendingSamples.size() < 2) return reason + " No keys applied.";
    if (detectionTrackLocked(pendingClipId)) return "Track locked. No keys applied.";
    auto* clip = detectionClip(pendingClipId);
    if (!clip || clip->filePath != pendingScan.value("path").toString().toStdString() ||
        clip->sourceStart != pendingScan.value("trim").toDouble() || clip->sourceDuration != pendingScan.value("duration").toDouble())
        return "Clip changed. Run point tracking again.";
    const auto id = pendingScan.value("pointMask").toString().toStdString();
    const auto it = std::find_if(clip->masks.begin(), clip->masks.end(), [&](const auto& m) { return m.id == id; });
    if (it == clip->masks.end()) return "Mask removed. No keys applied.";
    ClipMask copy = *it;
    copy.id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    copy.name += " · point track";
    const auto start = pendingSamples.first().toArray().at(0).toDouble() - clip->sourceStart;
    const auto stop = pendingSamples.last().toArray().at(0).toDouble() - clip->sourceStart;
    const double left = std::min(start, stop), right = std::max(start, stop);
    const double guard = 0.0011; // outside the key editor's 1 ms merge tolerance
    // replace only the solved interval on the new copy, keeping original keys outside it
    for (auto* curve : {&copy.posXCurve, &copy.posYCurve}) {
        const double base = curve == &copy.posXCurve ? copy.posX : copy.posY;
        const double before = copy.evalProp(*curve, base, left - guard);
        const double after = copy.evalProp(*curve, base, right + guard);
        const auto original = curve->getKeyframes();
        curve->clear();
        for (const auto& key : original) {
            if (key.time < left - 1e-8) curve->getKeyframes().push_back(key);
        }
        if (left >= guard && (curve->getKeyframes().empty() || curve->getKeyframes().back().time < left - guard))
            curve->getKeyframes().push_back({left - guard, before, InterpolationMode::Step});
        for (qsizetype n = 0; n < pendingSamples.size(); ++n) {
            const auto i = start > stop ? pendingSamples.size() - n - 1 : n;
            const auto sample = decodeSample(pendingSamples.at(i));
            if (sample.detections.empty()) return "Missing point sample. No keys applied.";
            const auto& point = sample.detections.front();
            curve->getKeyframes().push_back({sample.sourceTime - clip->sourceStart,
                curve == &copy.posXCurve ? point.x : 1.0 - point.y});
        }
        // do not extrapolate a failed track over the rest of the shot
        curve->getKeyframes().back().mode = InterpolationMode::Step;
        if (right + guard < clip->sourceSpan() && std::none_of(original.begin(), original.end(), [&](const auto& k) {
            return k.time > right && k.time <= right + guard;
        })) curve->getKeyframes().push_back({right + guard, after});
        for (const auto& key : original) {
            if (key.time > right + 1e-8) curve->getKeyframes().push_back(key);
        }
    }
    AppState::instance().pushUndoState();
    it->enabled = false;
    copy.enabled = true;
    // the tracked copy replaces the original for the effects that used it
    EffectMasks::copyMask(clip->effects, it->id, copy.id);
    clip->masks.push_back(std::move(copy));
    refreshActiveEffectsList();
    if (currentClip() == clip && customMaskList) customMaskList->setCurrentRow(customMaskList->count() - 1);
    onTimelineScrubbed(currentPlayhead);
    return QString("%1 position keys · stopped at %2 s. %3").arg(pendingSamples.size()).arg(stop, 0, 'f', 2).arg(reason);
}

void MainWindow::browseSubjects() {
    subjectBrowser->clear();
    auto* clip = detectionClip(selectedClipId);
    if (!clip) clip = detectionClip(activeClipId);
    if (!clip || clip->detectionScan.isEmpty()) {
        scanStatus->setText("Select a scanned video clip.");
        return;
    }
    const auto& scan = clip->detectionScan;
    const bool marked = markIn >= 0 && markOut > markIn;
    double start = clip->sourceStart;
    double end = clip->sourceStart + clip->sourceSpan();
    if (marked) {
        const double a = clip->sourceAtTimeline(markIn);
        const double b = clip->sourceAtTimeline(markOut);
        start = std::max(start, std::min(a, b));
        end = std::min(end, std::max(a, b));
    }
    // source seconds -> where that footage plays on the timeline
    const auto toTimeline = [clip](double sourceTime) { return clip->timelineAtContent(sourceTime - clip->sourceStart); };
    const auto rows = ScanPages::subjects(ScanPages::View(scan), start, end);
    const auto names = scan.value("names").toObject();
    for (auto it = rows.cbegin(); it != rows.cend(); ++it) {
        const auto& subject = it.value();
        const auto label = names.value(QString::number(it.key())).toString(subject.label);
        const double firstOnTimeline = toTimeline(subject.first);
        const double lastOnTimeline = toTimeline(subject.last);
        auto* item = new QListWidgetItem(QString("#%1 %2 · %3–%4 s · %5")
            .arg(it.key()).arg(label).arg(std::min(firstOnTimeline, lastOnTimeline), 0, 'f', 2)
            .arg(std::max(firstOnTimeline, lastOnTimeline), 0, 'f', 2)
            .arg(subject.count ? QString::number(qRound(100 * subject.sum / subject.count)) + "%" : "estimated"), subjectBrowser);
        item->setData(Qt::UserRole, it.key());
        item->setData(Qt::UserRole+1, firstOnTimeline);
        item->setData(Qt::UserRole+2, QString::fromStdString(clip->id));
        item->setData(Qt::UserRole+3, scan.value("revision").toString());
        item->setToolTip(QString("%1 observations · %2 estimates · mean measured confidence · double-click to seek")
            .arg(subject.count).arg(subject.estimates));
    }
    if (!detectionScanInProgress) scanStatus->setText(QString("%1 subjects in %2. Double-click to seek.")
        .arg(rows.size()).arg(marked ? "In–Out" : "clip"));
}

void MainWindow::setScanBusy(bool busy) {
    detectionScanInProgress = busy;
    if (!scanActivity) return;
    scanOptions->setVisible(!busy);
    scanOptions->setEnabled(!busy);
    scanActivity->setVisible(busy);
    cancelDetectionScanButton->setEnabled(busy);
    pauseScanButton->setEnabled(busy);
    if (!busy) pauseScanButton->setChecked(false);
    detectionStatusLabel->clear();
}

void MainWindow::detectEntireActiveClip() { startDetectionScan(false); }

void MainWindow::startDetectionScan(bool marked) {
    if (!detectionWorker) return;

    if (detectionScanInProgress || !loadingYoloModelPath.isEmpty()) {
        scanStatus->setText("Wait for the current operation to finish before scanning.");
        return;
    }
    const ProjectClip* targetClip = detectionClip(selectedClipId);
    if (!targetClip) targetClip = detectionClip(activeClipId);
    if (!targetClip || targetClip->filePath.empty() || targetClip->sourceDuration <= 0.0) {
        scanStatus->setText("Select a video clip before scanning.");
        if (statusBar()) statusBar()->showMessage(scanStatus->text(), 3500);
        return;
    }

    if (detectionTrackLocked(QString::fromStdString(targetClip->id))) {
        scanStatus->setText("Unlock the video track to scan this clip.");
        statusBar()->showMessage(scanStatus->text(), 3500);
        return;
    }
    detectionWorker->cancelScan();
    const uint64_t generation = ++detectionScanGeneration;
    const std::string clipId = targetClip->id;
    // the scan covers the footage the clip plays (its source span), or the
    // footage between the in and out marks, whatever the clip's speed
    double start = targetClip->sourceStart;
    double end = targetClip->sourceStart + targetClip->sourceSpan();
    if (marked) {
        const double a = targetClip->sourceAtTimeline(markIn);
        const double b = targetClip->sourceAtTimeline(markOut);
        start = std::max(start, std::min(a, b));
        end = std::min(end, std::max(a, b));
    }
    const auto& base = targetClip->detectionScan;
    const auto modelFile = QFileInfo(loadedYoloModelPath).fileName();
    if (marked && (markIn < 0 || markOut <= markIn || start >= end || base.isEmpty() ||
        base.value("path").toString() != QString::fromStdString(targetClip->filePath) ||
        base.value("model").toString() != modelFile || start < base.value("start").toDouble() || end > base.value("end").toDouble())) {
        scanStatus->setText("Use In and Out inside an existing scan of this clip and load the same model.");
        return;
    }
    const int sampling = scanSampling->currentData().toInt();
    const double interval = (sampling < 0 ? detectionScanIntervalSlider->value() : sampling) / 1000.0;
    pendingPages = {};
    pendingClipId = QString::fromStdString(clipId);
    pendingSamples = {};
    pendingScan = {{"start", start}, {"end", end}, {"trim", targetClip->sourceStart}, {"duration", targetClip->sourceDuration},
                   {"marked", marked}, {"baseRevision", base.value("revision").toString()}, {"perFrame", sampling == 0},
                   {"trackingAssist", detectionWorkerSettings.trackingAssist},
                   {"peopleDetail", currentDetectionSettings().peopleDetail},
                   {"interval", interval}, {"path", QString::fromStdString(targetClip->filePath)},
                   {"model", QFileInfo(loadedYoloModelPath).fileName()}, {"revision", QUuid::createUuid().toString()}};
    if (activeClassFilter.isArray()) pendingScan.insert("classFilter", activeClassFilter);
    ++detectionGeneration;
    scanProgress->setRange(0, 0);
    setScanBusy(true);
    scanStatus->setText("Queued · opening video…");

    const QPointer<MainWindow> window(this);
    auto settings = currentDetectionSettings();
    settings.everySourceFrame = sampling == 0;
    detectionWorker->requestClipScan(targetClip->filePath, clipId, start,
        end - start, interval, settings, generation,
        [window](DetectionWorkerResult&& result) {
            if (window) window->postDetectionWorkerResult(std::move(result));
        });
}

void MainWindow::cancelDetectionScan() {
    if (detectionWorker) detectionWorker->cancelScan();
    ++detectionScanGeneration;
    setScanBusy(false);
    if (featureStatus && pendingScan.contains("pointMask")) featureStatus->setText("Tracking cancelled. No keys applied.");
    pendingScan = {};
    pendingSamples = {};
    pendingPages = {};
    pendingClipId.clear();
    if (scanProgress->maximum() == 0) scanProgress->setRange(0, 1);
    scanStatus->setText("Cancelled. Previous completed scan kept.");
    statusBar()->showMessage(scanStatus->text(), 4000);
}

void MainWindow::beginYoloModelLoad(const QString& path) {
    if (!detectionWorker || path.isEmpty()) return;
    // results and track IDs belong to one network. invalidate old work
    // before a new set of class IDs can become active
    if (!rawCurrentDetections.empty() || detectionScanInProgress) {
        clearDetections();
    } else {
        ++detectionGeneration;
        ++maskGeneration;
    }
    const uint64_t generation = ++modelLoadGeneration;
    yoloModelReady = false;
    loadingYoloModelPath = path;
    loadedYoloModelPath.clear();
    if (!yoloModelEntry(path)) {
        YoloModelEntry entry;
        entry.path = path;
        entry.name = QFileInfo(path).completeBaseName();
        yoloModels.push_back(entry);
    }
    for (auto& entry : yoloModels) {
        if (entry.state == YoloModelEntry::State::Loaded || entry.state == YoloModelEntry::State::Loading) {
            entry.state = YoloModelEntry::State::Available;
            entry.detail = entry.classNames.empty() ? QString() : QString("%1 classes.").arg(entry.classNames.size());
        }
    }
    if (YoloModelEntry* entry = yoloModelEntry(path)) entry->state = YoloModelEntry::State::Loading;
    populateYoloModelCombo(path);
    // preview the selected file's metadata, but only enable filtering once
    // the detection worker confirms this exact generation loaded
    if (const auto* entry = yoloModelEntry(path)) {
        setDetectionClasses(entry->classNames, entry->classSource,
            QString("Loading %1…").arg(QFileInfo(path).fileName()));
    }
    if (detectionStatusLabel) detectionStatusLabel->setText(
        QString("Loading %1 on the background worker…").arg(QFileInfo(path).fileName()));
    const QPointer<MainWindow> window(this);
    detectionWorker->requestModelLoad(path.toStdString(), currentDetectionSettings(), generation,
        [window](DetectionWorkerResult&& result) {
            if (window) window->postDetectionWorkerResult(std::move(result));
        });
}

void MainWindow::drainModelDownload(QNetworkReply* reply) {
    if (!reply || reply != modelDownloadReply.data() || !modelDownloadFile) return;
    constexpr qint64 chunkSize = 1024 * 1024;
    while (reply->bytesAvailable() > 0) {
        const QByteArray bytes = reply->read(std::min(chunkSize, reply->bytesAvailable()));
        if (bytes.isEmpty()) break;
        if (modelDownloadBytes + bytes.size() > modelDownloadLimit || modelDownloadFile->write(bytes) != bytes.size()) {
            modelDownloadError = "Model exceeded its expected size or could not be written. Check the disk and retry.";
            if (reply->isRunning()) reply->abort();
            return;
        }
        modelDownloadHash->addData(bytes);
        modelDownloadBytes += bytes.size();
    }
}

void MainWindow::chooseYoloModel() {
    const QString start = loadedYoloModelPath.isEmpty() ? QString() : QFileInfo(loadedYoloModelPath).absolutePath();
    const QString path = QFileDialog::getOpenFileName(this, "Load YOLO ONNX model", start, "ONNX model (*.onnx)");
    if (path.isEmpty()) return;
    QSettings settings;
    QStringList known = settings.value("Detection/KnownModels").toStringList();
    if (!known.contains(path)) known << path;
    settings.setValue("Detection/KnownModels", known);
    beginYoloModelLoad(path);
}

QStringList MainWindow::yoloModelSearchFolders() const {
    QStringList folders;
    folders << modelDownloadFolder
            << QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/models"
            << QCoreApplication::applicationDirPath() + "/models";
    folders << QSettings().value("Detection/ModelFolders").toStringList();
    folders.removeDuplicates();
    return folders;
}

MainWindow::YoloModelEntry* MainWindow::yoloModelEntry(const QString& path) {
    const QString wanted = QFileInfo(path).absoluteFilePath();
    for (auto& entry : yoloModels) {
        if (QFileInfo(entry.path).absoluteFilePath().compare(wanted, Qt::CaseInsensitive) == 0) return &entry;
    }
    return nullptr;
}

void MainWindow::rememberYoloModel(const QString& path) {
    QSettings settings;
    settings.setValue("Detection/LastModel", path);
}

void MainWindow::refreshYoloModels() {
    if (yoloDiscoveryRunning) return;
    yoloDiscoveryRunning = true;
    if (yoloModelInfoLabel && yoloModels.empty()) yoloModelInfoLabel->setText("Looking for installed models…");
    QSettings settings;
    const QStringList folders = yoloModelSearchFolders();
    QStringList remembered = settings.value("Detection/KnownModels").toStringList();
    const QString last = settings.value("Detection/LastModel").toString();
    if (!last.isEmpty() && !remembered.contains(last)) remembered << last;
    const QPointer<MainWindow> window(this);
    // listing folders and reading model headers touches the disk: keep it
    // off the ui thread. folders are not searched recursively
    QThreadPool::globalInstance()->start([window, folders, remembered] {
        std::vector<YoloModelEntry> found;
        QStringList seen;
        const auto add = [&](const QString& file, bool rememberedFile) {
            const QString absolute = QFileInfo(file).absoluteFilePath();
            if (seen.contains(absolute, Qt::CaseInsensitive)) return;
            seen << absolute;
            YoloModelEntry entry;
            entry.path = absolute;
            entry.name = QFileInfo(file).completeBaseName();
            // same file names in different folders (best.onnx): show the folder too
            if (entry.name.compare("best", Qt::CaseInsensitive) == 0 || entry.name.compare("last", Qt::CaseInsensitive) == 0) {
                entry.name = QFileInfo(file).dir().dirName() + "/" + entry.name;
            }
            if (!QFileInfo::exists(file)) {
                if (!rememberedFile) return;
                entry.state = YoloModelEntry::State::Missing;
                entry.detail = "This model was moved or deleted: " + absolute;
                found.push_back(entry);
                return;
            }
            const YoloModelInfo info = YoloModel::inspect(absolute.toStdString());
            entry.task = QString::fromStdString(info.task);
            if (!info.validOnnx) {
                entry.state = YoloModelEntry::State::Unsupported;
                entry.detail = "Not a readable ONNX model (" + QString::fromStdString(info.error) + ").";
            } else if (!info.incompatibility().empty()) {
                entry.state = YoloModelEntry::State::Unsupported;
                entry.detail = QString::fromStdString(info.incompatibility() + info.tensorSummary());
            } else {
                entry.classNames = info.classNames;
                entry.classSource = QString::fromStdString(info.classSource);
                entry.detail = !entry.classNames.empty()
                    ? QString("%1 classes listed in %2.").arg(entry.classNames.size()).arg(entry.classSource)
                    : QString("No class names stored in this model; classes will be numbered after loading.");
                if (!info.task.empty()) entry.detail += QString(" Task: %1.").arg(QString::fromStdString(info.task));
                entry.detail += QString::fromStdString(info.tensorSummary());
            }
            found.push_back(entry);
        };
        for (const QString& folder : folders) {
            const QDir dir(folder);
            if (!dir.exists()) continue;
            for (const QFileInfo& file : dir.entryInfoList({"*.onnx"}, QDir::Files | QDir::Readable, QDir::Name)) add(file.absoluteFilePath(), false);
            // one level of sub-folders (e.g. models/<name>/best.onnx), never deeper
            for (const QFileInfo& sub : dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable, QDir::Name)) {
                for (const QFileInfo& file : QDir(sub.absoluteFilePath()).entryInfoList({"*.onnx"}, QDir::Files | QDir::Readable, QDir::Name)) {
                    add(file.absoluteFilePath(), false);
                }
            }
        }
        for (const QString& file : remembered) add(file, true);
        QMetaObject::invokeMethod(qApp, [window, found = std::move(found)]() mutable {
            if (!window) return;
            window->yoloDiscoveryRunning = false;
            // keep the live loading/loaded/failed state of models we already know
            for (auto& entry : found) {
                if (const YoloModelEntry* old = window->yoloModelEntry(entry.path)) {
                    if (old->state == YoloModelEntry::State::Loaded || old->state == YoloModelEntry::State::Loading ||
                        old->state == YoloModelEntry::State::Failed) {
                        if (entry.state != YoloModelEntry::State::Missing) {
                            entry.state = old->state;
                            entry.detail = old->detail;
                            if (old->state == YoloModelEntry::State::Loaded) {
                                entry.classNames = old->classNames;
                                entry.classSource = old->classSource;
                            }
                        }
                    }
                }
            }
            // browse may have started a load after this scan took its snapshot
            for (const auto& old : window->yoloModels) {
                if ((old.state == YoloModelEntry::State::Loaded || old.state == YoloModelEntry::State::Loading) &&
                    std::none_of(found.begin(), found.end(), [&](const auto& entry) {
                        return entry.path.compare(old.path, Qt::CaseInsensitive) == 0;
                    })) found.push_back(old);
            }
            window->yoloModels = std::move(found);
            const QString last = QSettings().value("Detection/LastModel").toString();
            const QString select = !window->loadedYoloModelPath.isEmpty() ? window->loadedYoloModelPath
                : (!window->loadingYoloModelPath.isEmpty() ? window->loadingYoloModelPath : last);
            window->populateYoloModelCombo(select);
            if (window->detectionClassSourceLabel && window->loadedYoloModelPath.isEmpty() && window->loadingYoloModelPath.isEmpty()) {
                const auto* entry = window->yoloModelEntry(window->yoloModelCombo->currentData().toString());
                if (entry) window->setDetectionClasses(entry->classNames, entry->classSource, "Model not loaded.");
                else window->setDetectionClasses({}, QString(), "Download a model or use Browse.");
                window->autoLoadSelectedYoloModel();
            }
        }, Qt::QueuedConnection);
    });
}

void MainWindow::populateYoloModelCombo(const QString& select) {
    if (!yoloModelCombo) return;
    const QSignalBlocker blocker(yoloModelCombo);
    yoloModelCombo->clear();
    int selectIndex = -1;
    for (const auto& entry : yoloModels) {
        QString suffix;
        switch (entry.state) {
        case YoloModelEntry::State::Loaded: suffix = "  · loaded"; break;
        case YoloModelEntry::State::Loading: suffix = "  · loading…"; break;
        case YoloModelEntry::State::Missing: suffix = "  · missing"; break;
        case YoloModelEntry::State::Unsupported: suffix = "  · unsupported"; break;
        case YoloModelEntry::State::Failed: suffix = "  · failed to load"; break;
        case YoloModelEntry::State::Available: break;
        }
        if (!entry.classNames.empty()) suffix += QString(" · %1 classes").arg(entry.classNames.size());
        yoloModelCombo->addItem(entry.name + suffix, entry.path);
        if (entry.state == YoloModelEntry::State::Unsupported || entry.state == YoloModelEntry::State::Missing) {
            if (auto* items = qobject_cast<QStandardItemModel*>(yoloModelCombo->model())) {
                items->item(yoloModelCombo->count() - 1)->setEnabled(false);
            }
        }
        yoloModelCombo->setItemData(yoloModelCombo->count() - 1, entry.path + "\n" + entry.detail, Qt::ToolTipRole);
        if (!select.isEmpty() && QFileInfo(entry.path).absoluteFilePath().compare(QFileInfo(select).absoluteFilePath(), Qt::CaseInsensitive) == 0) {
            selectIndex = yoloModelCombo->count() - 1;
        }
    }
    if (yoloModels.empty()) yoloModelCombo->addItem("No models found", QString());
    if (selectIndex < 0) {
        for (int i = 0; i < static_cast<int>(yoloModels.size()); ++i) {
            if (yoloModels[i].state == YoloModelEntry::State::Available) {
                selectIndex = i;
                break;
            }
        }
    }
    yoloModelCombo->setCurrentIndex(std::max(0, selectIndex));
    updateYoloModelInfo();
}

void MainWindow::updateYoloModelInfo() {
    if (!yoloModelCombo || !yoloModelInfoLabel) return;
    const QString path = yoloModelCombo->currentData().toString();
    const YoloModelEntry* entry = path.isEmpty() ? nullptr : yoloModelEntry(path);
    if (yoloLoadModelButton) {
        const bool loadable = entry && (entry->state == YoloModelEntry::State::Available || entry->state == YoloModelEntry::State::Failed);
        yoloLoadModelButton->setEnabled(loadable);
        yoloLoadModelButton->setVisible(loadable);
        yoloLoadModelButton->setText(entry && entry->state == YoloModelEntry::State::Failed ? "Retry" : "Load");
    }
    yoloModelInfoLabel->setToolTip(entry ? entry->detail : yoloModelSearchFolders().join("\n"));
    if (!entry) {
        yoloModelInfoLabel->setText("Motion regions only. Choose Models to detect people and outlines.");
        return;
    }
    QString state;
    switch (entry->state) {
    case YoloModelEntry::State::Loaded:
        if (entry->task == "segment") state = "Silhouettes available · use Auto on the Mask tab.";
        else if (entry->task == "detect") state = "Boxes only. Choose a segmentation model for outlines.";
        else state = "Loaded · Test frame to check for outlines.";
        break;
    case YoloModelEntry::State::Loading: state = "Loading model…"; break;
    case YoloModelEntry::State::Missing: state = "File missing. Choose another model or open its new location."; break;
    case YoloModelEntry::State::Unsupported: state = "Unsupported. " + entry->detail; break;
    case YoloModelEntry::State::Failed: state = "Load failed. " + entry->detail; break;
    case YoloModelEntry::State::Available: state = "Installed, not loaded."; break;
    }
    yoloModelInfoLabel->setText(state);
}

void MainWindow::loadSelectedYoloModel() {
    if (!yoloModelCombo) return;
    const QString path = yoloModelCombo->currentData().toString();
    const YoloModelEntry* entry = path.isEmpty() ? nullptr : yoloModelEntry(path);
    if (!entry || (entry->state != YoloModelEntry::State::Available && entry->state != YoloModelEntry::State::Failed)) return;
    beginYoloModelLoad(path);
}

void MainWindow::autoLoadSelectedYoloModel() {
    if (detectionScanInProgress || !detectPanelVisible || yoloModelReady || !loadingYoloModelPath.isEmpty() || !yoloModelCombo) return;
    const auto* entry = yoloModelEntry(yoloModelCombo->currentData().toString());
    if (entry && entry->state == YoloModelEntry::State::Available) loadSelectedYoloModel();
}

void MainWindow::updateYoloInputSizeOptions(int modelInputSize, bool fixedInput) {
    if (!yoloInputSizeCombo) return;
    auto* model = qobject_cast<QStandardItemModel*>(yoloInputSizeCombo->model());
    const QSignalBlocker blocker(yoloInputSizeCombo);
    if (modelInputSize <= 0) {
        yoloInputSizeCombo->setItemText(0, "Automatic (model input)");
    } else {
        yoloInputSizeCombo->setItemText(0, fixedInput
            ? QString("Automatic — fixed %1 px model").arg(modelInputSize)
            : QString("Automatic (%1 px)").arg(modelInputSize));
    }
    for (int index = 1; index < yoloInputSizeCombo->count(); ++index) {
        const int size = yoloInputSizeCombo->itemData(index).toInt();
        const bool usable = !fixedInput || size == modelInputSize;
        if (QStandardItem* item = model ? model->item(index) : nullptr) {
            item->setEnabled(usable);
            item->setToolTip(usable ? QString()
                : QString("This model was exported with a fixed %1×%1 input, so it cannot run at %2 px. "
                          "Re-export it with dynamic=True or imgsz=%2 to use this size.")
                      .arg(modelInputSize).arg(size));
        }
    }
    yoloInputSizeCombo->setToolTip(fixedInput
        ? QString("This model only runs at its exported %1×%1 input size.").arg(modelInputSize)
        : QString("Higher resolutions find smaller objects but run slower. Automatic uses the model's own input size; "
                  "if a model fails at a larger size, Z falls back to Automatic and says so in the status."));
    const int current = yoloInputSizeCombo->currentIndex();
    if (current > 0 && model && model->item(current) && !model->item(current)->isEnabled()) {
        yoloInputSizeCombo->setCurrentIndex(0);
        detectionWorkerSettings.yoloInputSize = 0;
    }
}

void MainWindow::setDetectionClasses(const std::vector<std::string>& names, const QString& source, const QString& state) {
    if (!detectionClassList) return;
    {
        const QSignalBlocker blocker(detectionClassList);
        detectionClassList->clear();
        for (size_t id = 0; id < names.size(); ++id) {
            const QString name = QString::fromStdString(names[id]);
            auto* item = new QListWidgetItem(name, detectionClassList);
            item->setData(Qt::UserRole, name);
            item->setToolTip(QString("Class id %1").arg(id));
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setCheckState(Qt::Checked);
        }
    }
    const bool canFilter = state.isEmpty() && !names.empty() && yoloModelReady;
    detectionClassList->setEnabled(canFilter);
    detectionClassAll->setEnabled(canFilter);
    detectionClassNone->setEnabled(canFilter);
    const bool hasPeople = canFilter && std::any_of(names.begin(), names.end(), SubjectTracker::isPerson);
    peopleOnlyButton->setEnabled(hasPeople);
    peopleDetailCheck->setEnabled(hasPeople);
    if (detectionClassFilterEdit) {
        detectionClassFilterEdit->clear();
        detectionClassFilterEdit->setEnabled(!names.empty());
    }
    if (detectionClassSourceLabel) {
        if (!state.isEmpty()) {
            detectionClassSourceLabel->setText(names.empty() ? state
                : QString("%1 classes (preview). %2").arg(names.size()).arg(state));
        } else if (names.empty()) {
            detectionClassSourceLabel->setText("This model's class count could not be determined; detections are labelled by class number.");
        } else if (source.isEmpty()) {
            detectionClassSourceLabel->setText(QString("%1 classes. This model has no class-name metadata, so they are numbered by class id.").arg(names.size()));
        } else {
            detectionClassSourceLabel->setText(QString("%1 classes, read from %2.").arg(names.size()).arg(source));
        }
    }
    const auto* clip = displayingScan ? detectionClip(detectionSourceClipId) : nullptr;
    restoreClassFilter(clip ? clip->detectionScan.value("classFilter") : QJsonValue(QJsonValue::Undefined));
    applyCurrentDetectionFilters();
}

void MainWindow::showModelPicker() {
    if (modelDownloadInProgress && modelDownloadProgress) {
        modelDownloadProgress->show();
        modelDownloadProgress->raise();
        return;
    }
    QDialog picker(this);
    picker.setObjectName("modelPicker");
    picker.setWindowTitle("Detection models");
    picker.resize(620, 494);
    auto* layout = new QVBoxLayout(&picker);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    auto* heading = new QLabel("PEOPLE & OBJECTS", &picker);
    heading->setProperty("zRole", "section");
    layout->addWidget(heading);
    auto* description = new QLabel("Start with Small · Outlines for people. Boxes find objects without tracing their shape. Larger models take more time and memory. All run locally.", &picker);
    description->setWordWrap(true);
    layout->addWidget(description);
    auto* list = new QTreeWidget(&picker);
    list->setObjectName("huggingFaceModels");
    list->setRootIsDecorated(false);
    list->setHeaderLabels({"YOLO26", "Output", "Best for", "Size", "On this PC"});
    list->setMinimumHeight(148);
    list->header()->setStretchLastSection(false);
    list->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    list->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    for (int i = 0; i < int(std::size(kModels)); ++i) {
        const auto& model = kModels[i];
        const QString file = QString::fromLatin1(model.file);
        const QString path = QDir(modelDownloadFolder).filePath(QString::fromLatin1(model.file));
        const bool local = QFileInfo(path).isFile();
        const bool active = local && QFileInfo(path) == QFileInfo(loadedYoloModelPath);
        const QString output = file.endsWith("-seg.onnx") ? "Outlines" : "Boxes";
        auto* row = new QTreeWidgetItem(list, {QString::fromLatin1(model.name), output, QString::fromUtf8(model.use),
            QString::number(model.bytes / 1000000., 'f', 1) + " MB", active ? "Loaded" : local ? "Local file" : "—"});
        row->setData(0, Qt::UserRole, file);
        row->setToolTip(0, file + " · 640 px · COCO");
        row->setToolTip(4, local ? path : "Not in the download folder");
    }
    layout->addWidget(list, 1);
    auto* source = new QLabel(QString("<a style='color:#FF8BB6' href='%1'>Hugging Face · zwh20081/yolo26-onnx</a> &nbsp; · &nbsp; AGPL-3.0" )
        .arg(QString::fromLatin1(kModelSource)), &picker);
    source->setOpenExternalLinks(true);
    layout->addWidget(source);
    auto* actions = new QHBoxLayout;
    auto* browse = new QPushButton("Open ONNX…", &picker);
    auto* folder = new QPushButton("Add folder…", &picker);
    auto* rescan = new QPushButton("Rescan", &picker);
    for (auto* button : {browse, folder, rescan}) actions->addWidget(button);
    actions->addStretch();
    auto* use = new QPushButton(&picker);
    use->setObjectName("modelInstall");
    use->setProperty("zRole", "primary");
    actions->addWidget(use);
    layout->addLayout(actions);
    connect(list, &QTreeWidget::currentItemChanged, &picker, [this, use, list] {
        const int i = list->indexOfTopLevelItem(list->currentItem());
        use->setEnabled(i >= 0);
        if (i < 0) return;
        const QString path = QDir(modelDownloadFolder).filePath(QString::fromLatin1(kModels[i].file));
        const bool local = QFileInfo(path).isFile();
        const bool active = local && QFileInfo(path) == QFileInfo(loadedYoloModelPath);
        use->setText(active ? "Already loaded" : local ? "Load local file" : "Download and load");
        use->setToolTip(local ? "Use the existing file without overwriting it: " + path
                               : "Download the pinned ONNX weights and verify their size and SHA-256 before loading.");
        use->setEnabled(!active);
    });
    list->setCurrentItem(list->topLevelItem(1));
    connect(use, &QPushButton::clicked, &picker, &QDialog::accept);
    connect(browse, &QPushButton::clicked, &picker, [&picker] { picker.done(2); });
    connect(folder, &QPushButton::clicked, &picker, [&picker] { picker.done(3); });
    connect(rescan, &QPushButton::clicked, &picker, [&picker] { picker.done(4); });
    switch (picker.exec()) {
    case QDialog::Accepted: downloadYoloModel(list->indexOfTopLevelItem(list->currentItem())); break;
    case 2: chooseYoloModel(); break;
    case 3: {
        const QString path = QFileDialog::getExistingDirectory(this, "Add YOLO model folder");
        if (path.isEmpty()) return;
        QSettings settings;
        QStringList folders = settings.value("Detection/ModelFolders").toStringList();
        if (!folders.contains(path)) folders << path;
        settings.setValue("Detection/ModelFolders", folders);
        refreshYoloModels();
        break;
    }
    case 4: refreshYoloModels(); break;
    default: break;
    }
}

void MainWindow::downloadYoloModel(int index) {
    if (!modelDownloadManager || modelDownloadInProgress || index < 0 || index >= int(std::size(kModels))) return;
    const auto model = kModels[index];
    const auto fileName = QString::fromLatin1(model.file);
    const QString modelPath = QDir(modelDownloadFolder).filePath(QString::fromLatin1(model.file));
    if (QFileInfo::exists(modelPath)) {
        if (!detectionScanInProgress) beginYoloModelLoad(modelPath);
        return;
    }
    const QUrl modelUrl(QString::fromLatin1(kModelSource) + "/resolve/" + QString::fromLatin1(kModelRevision) + "/" + fileName);
    QDir().mkpath(QFileInfo(modelPath).absolutePath());
    modelDownloadFile = std::make_unique<QSaveFile>(modelPath);
    if (!modelDownloadFile->open(QIODevice::WriteOnly)) {
        const auto message = "Cannot save the model: " + modelDownloadFile->errorString();
        modelDownloadFile.reset();
        detectionStatusLabel->setText(message);
        statusBar()->showMessage(message, 7000);
        return;
    }
    modelDownloadError.clear();
    modelDownloadBytes = 0;
    modelDownloadLimit = model.bytes;
    modelDownloadHash = std::make_unique<QCryptographicHash>(QCryptographicHash::Sha256);
    modelDownloadInProgress = true;
    auto* progress = new QProgressDialog("Downloading " + fileName + " from Hugging Face…", "Cancel", 0, 100, this);
    progress->setWindowTitle("Detection models");
    progress->setMinimumDuration(0);
    progress->setAutoClose(false);
    progress->setAutoReset(false);
    progress->show();
    modelPickerButton->setText("Download…");
    QNetworkRequest request(modelUrl);
    request.setTransferTimeout(60000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    auto* reply = modelDownloadManager->get(request);
    const auto generation = modelLoadGeneration;
    modelDownloadReply = reply;
    modelDownloadProgress = progress;
    connect(progress, &QProgressDialog::canceled, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::downloadProgress, progress, [progress, model](qint64 received, qint64) {
        progress->setValue(int(std::clamp<qint64>(received * 100 / model.bytes, 0, 99)));
    });
    connect(reply, &QNetworkReply::readyRead, this, [this, reply] { drainModelDownload(reply); });
    connect(reply, &QNetworkReply::finished, this, [this, reply, progress, model, modelPath, generation] {
        progress->deleteLater();
        reply->deleteLater();
        if (reply != modelDownloadReply.data()) return;
        if (reply->error() == QNetworkReply::NoError) drainModelDownload(reply);
        modelDownloadReply.clear();
        modelDownloadProgress.clear();
        modelDownloadInProgress = false;
        modelPickerButton->setText("Models…");
        auto file = std::move(modelDownloadFile);
        auto hash = std::move(modelDownloadHash);
        QString message;
        if (!modelDownloadError.isEmpty()) message = modelDownloadError;
        else if (reply->error() == QNetworkReply::OperationCanceledError || progress->wasCanceled()) {
            message = "Download cancelled. No model was installed.";
        } else if (reply->error() != QNetworkReply::NoError) {
            message = "Model download failed. Try again in Models. " + reply->errorString();
        } else if (!hash || modelDownloadBytes != model.bytes || hash->result().toHex() != model.sha256) {
            message = "Model verification failed. Nothing was installed. Retry in Models.";
        } else if (QFileInfo::exists(modelPath)) {
            message = "A model with this name already exists. The local file was kept.";
        } else if (!file || !file->commit()) {
            message = "Could not save the model. Check the download folder and free space.";
        } else if (detectionScanInProgress || modelLoadGeneration != generation) {
            refreshYoloModels();
            message = "Model installed. Select it when ready; the current model is unchanged.";
        } else {
            beginYoloModelLoad(modelPath);
            return;
        }
        detectionStatusLabel->setText(message);
        statusBar()->showMessage(message, 7000);
    });
}

QString MainWindow::runExportDetection(const std::function<bool()>& cancelled) {
    const QString clipId = latestDetectionFrameClipId;
    const double sourceTime = latestDetectionFrameSourceTime;
    const bool resetTracking = clipId != detectionWorkerTrackClipId ||
        detectionWorkerTrackSourceTime < 0.0 ||
        sourceTime + 0.001 < detectionWorkerTrackSourceTime ||
        sourceTime - detectionWorkerTrackSourceTime > 3.0;
    detectionWorkerTrackClipId = clipId;
    detectionWorkerTrackSourceTime = sourceTime;
    auto promise = std::make_shared<std::promise<DetectionWorkerResult>>();
    auto future = promise->get_future();
    const uint64_t generation = ++detectionGeneration;
    const auto token = detectionWorker->requestFrameDetection(latestDetectionFrame, clipId.toStdString(), sourceTime,
        currentDetectionSettings(), resetTracking, generation,
        [promise = std::move(promise)](DetectionWorkerResult&& result) { promise->set_value(std::move(result)); });
    if (!token) return "The detection worker is unavailable. Restart Z or use a saved scan.";
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (future.wait_for(std::chrono::milliseconds(16)) != std::future_status::ready) {
        if (cancelled() || std::chrono::steady_clock::now() >= deadline) {
            token->store(true);
            detectionWorkerTrackClipId.clear();
            return "Detection stopped before this frame was ready. Try a smaller model or scan the clip first.";
        }
    }
    try {
        auto result = future.get();
        if (!result.success) return "Detection failed: " + QString::fromStdString(result.status);
        if (generation != detectionGeneration || latestDetectionFrameClipId != clipId ||
            latestDetectionFrameSourceTime != sourceTime || result.generation != generation) {
            return "The detection target changed. Retry the export or scan the clip first.";
        }
        applyDetectionResults(std::move(result.detections), clipId, sourceTime, result.width, result.height);
    } catch (const std::future_error&) {
        return "Detection was interrupted. Retry the export or scan the clip first.";
    }
    return {};
}

// convert source-pixel mask widths to the detection resolution
float MainWindow::trackedMaskScale() {
    const ProjectClip* clip = detectionClip(detectionSourceClipId);
    if (!clip || currentDetectionFrameHeight <= 0) return 1.0f;
    int sourceWidth = 0;
    int sourceHeight = 0;
    const std::string mediaId = clip->mediaId.empty() ? clip->id : clip->mediaId;
    if (!VideoEngine::instance().getVideoSize(mediaId, sourceWidth, sourceHeight) || sourceHeight <= 0) return 1.0f;
    return static_cast<float>(currentDetectionFrameHeight) / static_cast<float>(sourceHeight);
}

// border width only shapes the two border styles
void MainWindow::updateTrackedMaskControls() {
    if (!detectionShapeCombo || !maskOutlineWidthSlider) return;
    const auto shape = static_cast<DetectionShape>(detectionShapeCombo->currentData().toInt());
    const bool border = shape == DetectionShape::Outline || shape == DetectionShape::EspLine;
    maskOutlineWidthSlider->setEnabled(border);
    maskOutlineWidthSlider->setToolTip(border
        ? QStringLiteral("Width of the solid border, in source pixels. Feather softens both sides of it.")
        : QStringLiteral("Only used by Box border and Box border + tracer."));
}
