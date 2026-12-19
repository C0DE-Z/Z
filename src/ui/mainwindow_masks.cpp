#include "ui/mainwindow.h"
#include "ui/labelui.h"
#include "core/appstate.h"
#include "core/effectmasks.h"
#include "core/labels.h"
#include "engine/maskgenerator.h"

#include <QInputDialog>
#include <QSignalBlocker>
#include <QStatusBar>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace {
// Numbered because list order is the combination order. Effect masks say
// how many effects use them and how ("fx off" = effects run outside).
QString maskListLabel(const ClipMask& mask, int number, const std::vector<AppliedEffect>* effects) {
    const QString mode = mask.mode == MaskMode::Add ? "Add" :
        mask.mode == MaskMode::Subtract ? "Subtract" :
        mask.mode == MaskMode::Intersect ? "Intersect" : "Difference";
    QString text = QString("%1. %2   %3").arg(number).arg(QString::fromStdString(mask.name), mode);
    if (mask.inverted) text += " · inv";
    if (mask.maskSourceClip) {
        text += mask.excludeRegion ? " · remove" : " · cut out";
    } else if (effects) {
        int users = 0;
        const auto use = EffectMasks::usage(*effects, mask.id, &users);
        if (use == EffectMasks::Usage::None) text += " · unused";
        else if (use == EffectMasks::Usage::Outside) text += QString(" · fx off ×%1").arg(users);
        else if (use == EffectMasks::Usage::Mixed) text += QString(" · fx in/out ×%1").arg(users);
        else text += QString(" · fx ×%1").arg(users);
    }
    if (mask.hasAnyKeyframes()) text += " ◆";
    if (!mask.enabled) text += "  (off)";
    return text;
}
} // namespace

void MainWindow::refreshCustomMaskList() {
    if (!customMaskList) return;
    const QString previousId = customMaskList->currentItem()
        ? customMaskList->currentItem()->data(Qt::UserRole).toString() : QString();
    const MaskOwner owner = currentMaskOwner();
    {
        const QSignalBlocker blocker(customMaskList);
        customMaskList->clear();
        if (owner) {
            int selectedRow = -1;
            int number = 0;
            for (const auto& mask : *owner.masks) {
                const QString id = QString::fromStdString(mask.id);
                const QString shape = mask.shapeType == MaskShapeType::Rectangle ? "Rectangle" :
                    mask.shapeType == MaskShapeType::Ellipse ? "Ellipse" :
                    mask.shapeType == MaskShapeType::Bezier ? "Bézier" : "Polygon";
                const QString text = maskListLabel(mask, ++number, owner.effects);
                auto* item = new QListWidgetItem(text, customMaskList);
                item->setIcon(LabelUi::swatch(LabelUi::color(mask.color, Labels::kDefaultMask), !mask.enabled));
                item->setData(Qt::UserRole, id);
                item->setToolTip(QString("%1 mask · %2").arg(shape, text));
                QFont font = item->font();
                font.setItalic(!mask.enabled);
                item->setFont(font);
                if (!previousId.isEmpty() && id == previousId) selectedRow = customMaskList->count() - 1;
            }
            if (selectedRow < 0 && customMaskList->count() > 0) selectedRow = 0;
            customMaskList->setCurrentRow(selectedRow);
        }
    }
    selectCustomMask();
    updateEffectMaskBadges();
}

MainWindow::MaskOwner MainWindow::currentMaskOwner() {
    MaskOwner owner;
    if (layerScope) {
        TimelineTrack* layer = currentLayer();
        if (!layer) return owner;
        owner.masks = &layer->layerMasks;
        owner.effects = &layer->layerEffects;
        owner.localTime = std::max(0.0, currentPlayhead); // layer masks use timeline time
        owner.idBase = "layer_mask_" + std::to_string(layer->id);
        owner.layer = true;
        return owner;
    }
    if (multipleClips || selectedClipId.isEmpty()) return owner;
    ProjectClip* clip = currentClip();
    if (!clip) return owner;
    owner.masks = &clip->masks;
    owner.effects = &clip->effects;
    owner.localTime = clipLocalPlayhead(*clip);
    owner.timelineOffset = clip->timelineStart;
    owner.clip = clip;
    owner.idBase = "mask_" + clip->id;
    return owner;
}

ClipMask* MainWindow::selectedCustomMask(MaskOwner* ownerOut) {
    MaskOwner owner = currentMaskOwner();
    if (ownerOut) *ownerOut = owner;
    if (!owner || !customMaskList || !customMaskList->currentItem()) return nullptr;
    const std::string id = customMaskList->currentItem()->data(Qt::UserRole).toString().toStdString();
    const auto it = std::find_if(owner.masks->begin(), owner.masks->end(), [&id](const ClipMask& mask) { return mask.id == id; });
    return it != owner.masks->end() ? &*it : nullptr;
}

bool MainWindow::canEditMasks() const {
    const auto* layer = currentLayer();
    return layer && layer->type == TimelineTrackType::Video && !layer->locked;
}

ClipMask* MainWindow::editableMask(MaskOwner* owner) {
    return canEditMasks() ? selectedCustomMask(owner) : nullptr;
}

double MainWindow::clipLocalPlayhead(const ProjectClip& clip) const {
    // Content time is measured in footage seconds from the in-point.
    const double local = std::clamp(currentPlayhead - clip.timelineStart, 0.0, clip.sourceDuration);
    return std::clamp(clip.timeMap().sourceAt(local) - clip.sourceStart, 0.0, clip.sourceSpan());
}

std::string MainWindow::uniqueMaskId(const MaskOwner& owner) const {
    int number = static_cast<int>(owner.masks->size()) + 1;
    std::string id;
    do {
        id = owner.idBase + "_" + std::to_string(number++);
    } while (std::any_of(owner.masks->begin(), owner.masks->end(), [&id](const ClipMask& mask) { return mask.id == id; }));
    return id;
}

void MainWindow::addMaskToOwner(MaskOwner& owner, ClipMask mask, const QString& message, const std::string& copiedFromId) {
    if (!canEditMasks()) return;
    const QString id = QString::fromStdString(mask.id);
    // Each new mask (and each copy) gets its own colour.
    mask.color = nextMaskColor(owner);
    AppState::instance().pushUndoState();
    if (copiedFromId.empty()) {
        EffectMasks::useInAll(*owner.effects, mask);
    } else {
        EffectMasks::copyMask(*owner.effects, copiedFromId, mask.id);
    }
    owner.masks->push_back(std::move(mask));
    refreshCustomMaskList();
    for (int row = 0; row < customMaskList->count(); ++row) {
        if (customMaskList->item(row)->data(Qt::UserRole).toString() == id) {
            customMaskList->setCurrentRow(row);
            break;
        }
    }
    if (customMaskEditCheck) customMaskEditCheck->setChecked(true);
    selectCustomMask();
    onTimelineScrubbed(currentPlayhead);
    if (timelinePanel) timelinePanel->update();
    if (statusBar() && !message.isEmpty()) statusBar()->showMessage(message, 4500);
}

void MainWindow::syncMaskToPreview(const MaskOwner& owner) {
    if (!glWidget || !owner) return;
    glWidget->setEditMaskClipTime(owner.localTime);
    if (owner.layer) {
        glWidget->setLayerMasks(*owner.masks, owner.localTime);
    } else {
        glWidget->setClipMasks(*owner.masks, owner.localTime);
    }
    if (timelinePanel) timelinePanel->update();
}

void MainWindow::selectCustomMask() {
    MaskOwner owner;
    ClipMask* selectedMask = selectedCustomMask(&owner);
    const bool hasSelection = selectedMask != nullptr;
    const TimelineTrack* track = currentLayer();
    const bool videoTarget = owner && track && track->type == TimelineTrackType::Video;
    const bool editable = videoTarget && !track->locked;
    if (maskSelectionTools) {
        maskSelectionTools->setVisible(hasSelection);
        maskSelectionTools->setEnabled(editable);
    }
    if (customMaskDrawButton) customMaskDrawButton->setEnabled(editable);
    if (customMaskList) {
        customMaskList->setToolTip(editable ? "Double-click to rename. Right-click for color, enable, duplicate and delete."
                                           : "Select an unlocked video track to edit its masks.");
    }
    if (maskGuidance) {
        if (!videoTarget) maskGuidance->setText(layerScope ? "Select a video track to mask its whole layer."
                                                          : "Select a video clip to draw a mask.");
        else if (!editable) maskGuidance->setText("Unlock this track to edit masks.");
        else if (!hasSelection) maskGuidance->setText("Choose a shape and click Draw, then draw in the preview.");
        else maskGuidance->setText("Masks combine top to bottom.");
    }
    syncingCustomMaskControls = true;
    const std::array<QWidget*, 10> maskControls = {
        customMaskEditCheck, customMaskEnabledCheck, customMaskInvertCheck,
        customMaskFeatherSlider, customMaskOpacitySlider, customMaskExpansionSlider,
        customMaskModeCombo, customMaskTargetCombo, customMaskEffectTargets, customMaskEffectActionCombo
    };
    for (QWidget* control : maskControls) {
        if (control) control->setEnabled(hasSelection);
    }
    if (customMaskClosedCheck) customMaskClosedCheck->setEnabled(hasSelection && selectedMask->hasEditablePath());
    if (hasSelection) {
        // Controls show the value at the playhead, which is what an edit changes.
        const double localTime = owner.localTime;
        const MaskGenerator::Sample sample = MaskGenerator::sample(*selectedMask, localTime);
        if (customMaskEnabledCheck) customMaskEnabledCheck->setChecked(selectedMask->enabled);
        if (customMaskInvertCheck) customMaskInvertCheck->setChecked(selectedMask->inverted);
        if (customMaskClosedCheck) customMaskClosedCheck->setChecked(selectedMask->closed);
        if (customMaskFeatherSlider) customMaskFeatherSlider->setValue(static_cast<int>(std::round(sample.feather)));
        if (customMaskOpacitySlider) customMaskOpacitySlider->setValue(static_cast<int>(std::round(sample.opacity * 100.0)));
        if (customMaskExpansionSlider) customMaskExpansionSlider->setValue(static_cast<int>(std::round(sample.expansion)));
        if (customMaskModeCombo) {
            const int row = customMaskModeCombo->findData(static_cast<int>(selectedMask->mode));
            if (row >= 0) customMaskModeCombo->setCurrentIndex(row);
        }
        // Effect masks show which effects use them (the same data as each
        // effect's "Applies to" in Active Effects); clip masks cut the clip.
        const auto use = EffectMasks::usage(*owner.effects, selectedMask->id);
        if (customMaskTargetCombo) {
            customMaskTargetCombo->setCurrentIndex(selectedMask->maskSourceClip
                ? (selectedMask->excludeRegion ? 3 : 2)
                : (EffectMasks::usedByAll(*owner.effects, selectedMask->id) ? 0 : 1));
        }
        if (customMaskEffectActionCombo) {
            const int action = use == EffectMasks::Usage::Mixed ? 2
                : use == EffectMasks::Usage::Outside ? 1
                : use == EffectMasks::Usage::Inside ? 0
                : (selectedMask->excludeRegion ? 1 : 0);
            customMaskEffectActionCombo->setCurrentIndex(selectedMask->maskSourceClip ? 0 : action);
        }
        // "Inside mask" only applies to effect masks.
        if (customMaskEffectActionRow) customMaskEffectActionRow->setVisible(!selectedMask->maskSourceClip);
        if (customMaskEffectTargets) {
            const QSignalBlocker blocker(customMaskEffectTargets);
            customMaskEffectTargets->clear();
            customMaskEffectTargets->setVisible(!selectedMask->maskSourceClip);
            for (const auto& effect : *owner.effects) {
                auto* item = new QListWidgetItem(customMaskEffectTargets);
                item->setData(Qt::UserRole, QString::fromStdString(effect.instanceId));
                item->setSelected(EffectMasks::findRef(effect, selectedMask->id) != nullptr);
            }
            refreshMaskEffectTargetLabels(owner, *selectedMask);
            customMaskEffectTargets->setEnabled(selectedMask->enabled && !selectedMask->maskSourceClip &&
                customMaskTargetCombo && customMaskTargetCombo->currentIndex() == 1);
        }
        // Detection tracking is per clip.
        if (customMaskTrackButton) customMaskTrackButton->setEnabled(!owner.layer);
    } else {
        if (customMaskEffectTargets) {
            const QSignalBlocker blocker(customMaskEffectTargets);
            customMaskEffectTargets->clear();
        }
        if (customMaskEditCheck) {
            const QSignalBlocker blocker(customMaskEditCheck);
            customMaskEditCheck->setChecked(false);
        }
    }
    if (customMaskFeatherSlider && customMaskValueLabels[0]) {
        customMaskValueLabels[0]->setText(QString("%1 px").arg(customMaskFeatherSlider->value()));
        customMaskValueLabels[1]->setText(QString("%1%").arg(customMaskOpacitySlider->value()));
        customMaskValueLabels[2]->setText(QString("%1 px").arg(customMaskExpansionSlider->value()));
    }
    syncingCustomMaskControls = false;

    if (glWidget) {
        glWidget->setActiveEditMask(editable && hasSelection && customMaskEditCheck && customMaskEditCheck->isChecked()
            ? selectedMask : nullptr);
        glWidget->setEditMaskClipTime(hasSelection ? owner.localTime : 0.0);
        updateTransformOverlay(); // mask editing takes the Program Monitor's input
    }
}

std::string MainWindow::nextMaskColor(const MaskOwner& owner) const {
    if (!owner) return Labels::kMaskCycle[0];
    const auto& masks = *owner.masks;
    return Labels::nextMaskColor(masks.size(), [&masks](const std::string& hex) {
        return std::any_of(masks.begin(), masks.end(), [&hex](const ClipMask& m) { return Labels::normalized(m.color) == hex; });
    });
}

void MainWindow::setSelectedMaskColor(const std::string& hex) {
    MaskOwner owner;
    ClipMask* mask = editableMask(&owner);
    if (!mask || mask->color == hex) return;
    AppState::instance().pushUndoState();
    mask->color = hex;
    refreshCustomMaskList();
    syncMaskToPreview(owner);
    if (glWidget) glWidget->update();
    if (timelinePanel) timelinePanel->update();
}

void MainWindow::showMaskColorMenu(const QPoint& globalPos) {
    MaskOwner owner;
    ClipMask* mask = editableMask(&owner);
    if (!mask) return;
    const std::string current = mask->color;
    QMenu menu(this);
    const auto actions = LabelUi::addColorActions(&menu, current, "Default (Purple)",
        LabelUi::color(std::string(), Labels::kDefaultMask));
    QAction* chosen = menu.exec(globalPos);
    if (const auto hex = LabelUi::resolve(this, chosen, actions, current, "Mask Color")) setSelectedMaskColor(*hex);
}

void MainWindow::showMaskListMenu(const QPoint& pos) {
    if (!customMaskList) return;
    QListWidgetItem* item = customMaskList->itemAt(pos);
    if (!item) return;
    customMaskList->setCurrentItem(item);
    MaskOwner owner;
    ClipMask* mask = editableMask(&owner);
    if (!mask) return;
    const std::string current = mask->color;
    const auto id = mask->id;
    QMenu menu(this);
    QAction* rename = menu.addAction("Rename…");
    QMenu* colorMenu = menu.addMenu(LabelUi::swatch(LabelUi::color(current, Labels::kDefaultMask)), "Mask Color");
    const auto colors = LabelUi::addColorActions(colorMenu, current, "Default (Purple)",
        LabelUi::color(std::string(), Labels::kDefaultMask));
    QAction* enabled = menu.addAction("Enabled");
    enabled->setCheckable(true);
    enabled->setChecked(mask->enabled);
    QAction* duplicate = menu.addAction("Duplicate");
    menu.addSeparator();
    QAction* remove = menu.addAction("Delete");
    QAction* chosen = menu.exec(customMaskList->viewport()->mapToGlobal(pos));
    mask = editableMask(&owner);
    if (!chosen || !mask || mask->id != id) return;
    if (chosen == rename) {
        renameSelectedCustomMask();
    } else if (chosen == enabled) {
        if (customMaskEnabledCheck) customMaskEnabledCheck->setChecked(enabled->isChecked());
    } else if (chosen == duplicate) {
        duplicateSelectedCustomMask();
    } else if (chosen == remove) {
        removeSelectedCustomMask();
    } else if (const auto hex = LabelUi::resolve(this, chosen, colors, current, "Mask Color")) {
        setSelectedMaskColor(*hex);
    }
}

void MainWindow::refreshMaskEffectTargetLabels(const MaskOwner& owner, const ClipMask& mask) {
    if (!customMaskEffectTargets || !owner) return;
    for (int row = 0; row < customMaskEffectTargets->count(); ++row) {
        QListWidgetItem* item = customMaskEffectTargets->item(row);
        const std::string instanceId = item->data(Qt::UserRole).toString().toStdString();
        const auto effect = std::find_if(owner.effects->begin(), owner.effects->end(),
            [&instanceId](const AppliedEffect& e) { return e.instanceId == instanceId; });
        if (effect == owner.effects->end()) continue;
        // Two instances of one effect need telling apart; one does not.
        const auto sameEffect = std::count_if(owner.effects->begin(), owner.effects->end(),
            [&effect](const AppliedEffect& other) { return other.pluginId == effect->pluginId; });
        QString label = effectLabel(*effect);
        if (sameEffect > 1 && effect->name.empty()) label += QString(" #%1").arg(row + 1);
        const EffectMaskRef* ref = EffectMasks::findRef(*effect, mask.id);
        if (ref) label += ref->outside ? "  · outside" : "  · inside";
        item->setText(label);
        item->setToolTip(ref ? (ref->outside ? "Runs everywhere except inside this mask" : "Runs only inside this mask")
                             : "Not limited by this mask");
    }
}

void MainWindow::createCustomMask() {
    MaskOwner owner = currentMaskOwner();
    if (!owner) {
        if (statusBar()) statusBar()->showMessage(layerScope ? "Select a video track first." : "Select a video clip first.", 3000);
        return;
    }
    if (!glWidget || !canEditMasks()) return;
    // Tool data: shape enum, or -1 for freehand.
    const int tool = customMaskShapeCombo ? customMaskShapeCombo->currentData().toInt() : 0;
    const bool freehand = tool < 0;
    const auto shape = freehand ? MaskShapeType::Polygon : static_cast<MaskShapeType>(tool);
    glWidget->beginMaskDrawing(shape, freehand);
    updateTransformOverlay();
    if (!statusBar()) return;
    QString message;
    if (freehand) {
        message = "Freehand: drag in Preview to draw the outline.";
    } else if (shape == MaskShapeType::Polygon) {
        message = "Polygon: click to place corners. Click the first point or press Enter to close.";
    } else if (shape == MaskShapeType::Bezier) {
        message = "Pen: click for corners, drag for curves. Click the first point or press Enter to close.";
    } else {
        message = "Drag in Preview to draw the mask.";
    }
    statusBar()->showMessage(message + " Esc cancels.", 8000);
}

void MainWindow::createCustomMaskFromPreview(
    MaskShapeType shape,
    double posX,
    double posY,
    double scaleX,
    double scaleY) {
    MaskOwner owner = currentMaskOwner();
    if (!owner) return;
    const std::string id = uniqueMaskId(owner);
    const std::string name = (shape == MaskShapeType::Ellipse ? "Ellipse " : "Rectangle ") +
        std::to_string(owner.masks->size() + 1);
    ClipMask mask = shape == MaskShapeType::Ellipse
        ? MaskGenerator::createEllipseMask(id, name)
        : MaskGenerator::createRectangleMask(id, name);
    mask.posX = std::clamp(posX, 0.0, 1.0);
    mask.posY = std::clamp(posY, 0.0, 1.0);
    mask.scaleX = std::clamp(scaleX, 0.01, 2.0);
    mask.scaleY = std::clamp(scaleY, 0.01, 2.0);
    addMaskToOwner(owner, std::move(mask),
        "Mask added. Drag to move; double-click it to edit points.");
}

void MainWindow::createCustomMaskFromPreviewPath(const std::vector<MaskPoint>& points, MaskShapeType shape) {
    MaskOwner owner = currentMaskOwner();
    if (!owner || points.size() < 3) return;
    const std::string prefix = shape == MaskShapeType::Bezier ? "Pen " : "Path ";
    ClipMask mask = MaskGenerator::createPolygonMask(
        uniqueMaskId(owner), points, prefix + std::to_string(owner.masks->size() + 1));
    mask.shapeType = shape == MaskShapeType::Bezier ? MaskShapeType::Bezier : MaskShapeType::Polygon;
    addMaskToOwner(owner, std::move(mask),
        "Mask added. Ctrl-click the outline to add points, Alt-click a point for curve/corner, Delete removes it.");
}

void MainWindow::createCustomMaskFromDetection() {
    if (!canEditMasks()) {
        statusBar()->showMessage("Select an unlocked video clip to create a mask.", 3500);
        return;
    }
    ProjectClip* clip = currentClip();
    if (!clip || !detectionList || !detectionList->currentItem()) {
        if (statusBar()) statusBar()->showMessage("Select a tracked detection first.", 3000);
        return;
    }
    if (detectionSourceClipId.toStdString() != clip->id) {
        if (statusBar()) statusBar()->showMessage("Run detection on the selected clip before creating its mask.", 3500);
        return;
    }

    bool validTrackId = false;
    const int trackId = detectionList->currentItem()->data(Qt::UserRole).toInt(&validTrackId);
    if (!validTrackId || trackId <= 0) {
        if (statusBar()) statusBar()->showMessage("This detection has no tracking ID. Scan the clip or run detection again.", 3500);
        return;
    }
    const auto currentIt = std::find_if(rawCurrentDetections.begin(), rawCurrentDetections.end(), [trackId](const DetectionBox& box) {
        return box.trackId == trackId;
    });
    if (currentIt == rawCurrentDetections.end()) return;
    const DetectionBox selectedBox = *currentIt;

    bool usedComputerVision = false;
    const DecodedVideoFrame emptyFrame;
    const bool frameMatches = latestDetectionFrame && latestDetectionFrameClipId.toStdString() == clip->id &&
        latestDetectionFrameSourceTime + 0.001 >= clip->sourceStart &&
        latestDetectionFrameSourceTime <= clip->sourceStart + clip->sourceSpan() + 0.001;
    const auto shape = static_cast<DetectionShape>(detectionShapeCombo->currentData().toInt());
    if (shape == DetectionShape::Outline || shape == DetectionShape::EspLine) {
        statusBar()->showMessage("Borders and tracers are automatic masks only. Choose Auto, Box or Ellipse for editable paths.", 5500);
        return;
    }
    auto localPoints = MaskGenerator::subjectPath(selectedBox);
    const bool semantic = shape == DetectionShape::Segmentation && !localPoints.empty();
    if (shape == DetectionShape::Rectangle) localPoints = MaskPath::rectanglePoints();
    else if (shape == DetectionShape::Ellipse) localPoints = MaskPath::ellipsePoints();
    else if (!semantic) {
        // A box-only detector may use the existing GrabCut trace, but this
        // is not per-frame segmentation. Keep the distinction visible.
        const auto traced = MaskGenerator::traceObjectOutline(
            frameMatches ? *latestDetectionFrame : emptyFrame, selectedBox, &usedComputerVision);
        if (traced.size() < 3) {
            statusBar()->showMessage("Could not trace a contour for this detection.", 3500);
            return;
        }
        for (const auto& point : traced) {
            const float x = (point.x - selectedBox.x) / std::max(0.0001f, selectedBox.w);
            const float y = (point.y - selectedBox.y) / std::max(0.0001f, selectedBox.h);
            localPoints.push_back({0.25f + x * 0.5f, 0.75f - y * 0.5f});
        }
    }

    const int number = static_cast<int>(clip->masks.size()) + 1;
    std::string id = "mask_" + clip->id + "_" + std::to_string(number);
    while (std::any_of(clip->masks.begin(), clip->masks.end(), [&id](const ClipMask& mask) { return mask.id == id; })) {
        id += "_";
    }
    const auto alias = clip->detectionScan.value("names").toObject().value(QString::number(trackId));
    const std::string maskName = alias.toString(QString::fromStdString(selectedBox.label)).toStdString() +
        " #" + std::to_string(trackId) + (semantic ? " · silhouette" : (usedComputerVision ? " · trace" : " · box"));
    ClipMask mask = MaskGenerator::createPolygonMask(id, localPoints, maskName);
    if (shape == DetectionShape::Ellipse) {
        mask.shapeType = MaskShapeType::Bezier;
        mask.name = "Ellipse · #" + std::to_string(trackId);
    }
    mask.posX = selectedBox.x + selectedBox.w * 0.5;
    mask.posY = 1.0 - (selectedBox.y + selectedBox.h * 0.5);
    mask.scaleX = std::max(0.01, selectedBox.w * 2.0);
    mask.scaleY = std::max(0.01, selectedBox.h * 2.0);

    size_t trackKeyCount = 0;
    const ScanPages::View scanSamples(clip->detectionScan);
    // Live frame IDs and baked scan IDs are independent namespaces.
    if (displayingScan && !scanSamples.isEmpty()) {
        bool visible = false;
        MaskPath::setKeyframe(mask.pathKeyframes, 0, {}, InterpolationMode::Step);
        for (qsizetype index = 0; index < scanSamples.size(); ++index) {
            const auto sample = decodeSample(scanSamples.at(index));
            const double localTime = std::max(0.0, sample.sourceTime - clip->sourceStart);
            if (localTime >= clip->sourceSpan()) break;
            if (index + 1 < scanSamples.size() && scanSamples.at(index+1).toArray().at(0).toDouble() <= clip->sourceStart) continue;
            const auto found = std::find_if(sample.detections.begin(), sample.detections.end(), [trackId](const auto& box) {
                return box.trackId == trackId;
            });
            const bool present = found != sample.detections.end();
            auto path = !present ? std::vector<MaskPoint>{} : (semantic ? MaskGenerator::subjectPath(*found) : localPoints);
            if (path.empty()) {
                if (visible) MaskPath::setKeyframe(mask.pathKeyframes, localTime, {}, InterpolationMode::Step);
                visible = false;
                continue;
            }
            // Contour vertices do not correspond between frames, even at equal
            // counts. Hold shape between samples, interpolate its transform.
            if (semantic || !visible) MaskPath::setKeyframe(mask.pathKeyframes, localTime, path, InterpolationMode::Step);
            visible = true;
            mask.posXCurve.insertKeyframe(localTime, found->x + found->w * 0.5);
            mask.posYCurve.insertKeyframe(localTime, 1.0 - (found->y + found->h * 0.5));
            mask.scaleXCurve.insertKeyframe(localTime, std::max(0.01, found->w * 2.0));
            mask.scaleYCurve.insertKeyframe(localTime, std::max(0.01, found->h * 2.0));
            ++trackKeyCount;
        }
        const double end = clip->detectionScan.value("end").toDouble() - clip->sourceStart;
        if (end > 0 && end < clip->sourceSpan()) MaskPath::setKeyframe(mask.pathKeyframes, end, {}, InterpolationMode::Step);
        if (!trackKeyCount) {
            statusBar()->showMessage("No usable samples for this subject inside the trim.", 4000);
            return;
        }
    }
    if (trackKeyCount == 0) {
        const double localTime = clipLocalPlayhead(*clip);
        mask.posXCurve.insertKeyframe(localTime, mask.posX);
        mask.posYCurve.insertKeyframe(localTime, mask.posY);
        mask.scaleXCurve.insertKeyframe(localTime, mask.scaleX);
        mask.scaleYCurve.insertKeyframe(localTime, mask.scaleY);
        trackKeyCount = 1;
    }

    {
        MaskOwner detectionOwner;
        detectionOwner.masks = &clip->masks;
        detectionOwner.effects = &clip->effects;
        mask.color = nextMaskColor(detectionOwner);
    }
    AppState::instance().pushUndoState();
    EffectMasks::useInAll(clip->effects, mask);
    clip->masks.push_back(std::move(mask));
    refreshActiveEffectsList();
    for (int row = 0; row < customMaskList->count(); ++row) {
        if (customMaskList->item(row)->data(Qt::UserRole).toString() == QString::fromStdString(id)) {
            customMaskList->setCurrentRow(row);
            break;
        }
    }
    if (customMaskEditCheck) customMaskEditCheck->setChecked(true);
    onTimelineScrubbed(currentPlayhead);
    const QString outlineSource = semantic ? "instance silhouette" : (usedComputerVision ? "GrabCut trace" : "shape");
    if (statusBar()) statusBar()->showMessage(QString("Editable %1 mask created with %2 tracking keyframe(s). Refine its points in Preview.")
        .arg(outlineSource).arg(trackKeyCount), 6000);
}

void MainWindow::trackSelectedCustomMaskFromDetection() {
    if (!canEditMasks() || layerScope) {
        statusBar()->showMessage("Select a clip mask on an unlocked video track to track it.", 3500);
        return;
    }
    ProjectClip* clip = currentClip();
    if (!clip || !customMaskList || !customMaskList->currentItem() || !detectionList || !detectionList->currentItem()) {
        if (statusBar()) statusBar()->showMessage("Select a mask and a tracked detection first.", 3500);
        return;
    }
    if (detectionSourceClipId.toStdString() != clip->id) {
        if (statusBar()) statusBar()->showMessage("Select the same clip in Detect and Masks, then scan the clip.", 4000);
        return;
    }

    bool validTrackId = false;
    const int trackId = detectionList->currentItem()->data(Qt::UserRole).toInt(&validTrackId);
    if (!validTrackId || trackId <= 0) {
        if (statusBar()) statusBar()->showMessage("The selected detection has no track ID. Scan the clip first.", 3500);
        return;
    }
    const ScanPages::View scanSamples(clip->detectionScan);
    if (scanSamples.isEmpty()) {
        if (statusBar()) statusBar()->showMessage("No clip-scan track is cached. Use Detect → Scan Entire Clip first.", 4500);
        return;
    }

    const std::string maskId = customMaskList->currentItem()->data(Qt::UserRole).toString().toStdString();
    auto maskIt = std::find_if(clip->masks.begin(), clip->masks.end(), [&maskId](const ClipMask& mask) {
        return mask.id == maskId;
    });
    if (maskIt == clip->masks.end()) return;

    struct TransformSample { double time; double x; double y; double sx; double sy; };
    std::vector<TransformSample> keys;
    for (qsizetype i = 0; i < scanSamples.size(); ++i) {
        const auto sample = decodeSample(scanSamples.at(i));
        const auto boxIt = std::find_if(sample.detections.begin(), sample.detections.end(), [trackId](const DetectionBox& box) {
            return box.trackId == trackId;
        });
        if (boxIt == sample.detections.end()) continue;
        const double localTime = sample.sourceTime - clip->sourceStart;
        if (localTime < 0.0 || localTime > clip->sourceSpan()) continue;
        keys.push_back({localTime, boxIt->x + boxIt->w * 0.5, 1.0 - (boxIt->y + boxIt->h * 0.5),
            std::max(0.01, boxIt->w * 2.0), std::max(0.01, boxIt->h * 2.0)});
    }
    if (keys.empty()) {
        if (statusBar()) statusBar()->showMessage("The selected track has no samples inside this clip.", 3500);
        return;
    }

    // Where the detector lost the object (a gap much longer than the scan
    // interval), hold the last tracked position instead of inventing motion.
    std::sort(keys.begin(), keys.end(), [](const TransformSample& a, const TransformSample& b) { return a.time < b.time; });
    std::vector<double> intervals;
    intervals.reserve(keys.size() - 1);
    for (size_t i = 1; i < keys.size(); ++i) intervals.push_back(keys[i].time - keys[i - 1].time);
    double typicalInterval = 0.0;
    if (!intervals.empty()) {
        std::nth_element(intervals.begin(), intervals.begin() + intervals.size() / 2, intervals.end());
        typicalInterval = intervals[intervals.size() / 2];
    }
    int lostSpans = 0;
    AppState::instance().pushUndoState();
    const double gapThreshold = typicalInterval * 2.5;
    for (auto it = keys.cbegin(); it != keys.cend(); ++it) {
        const auto& key = *it;
        const auto next = it + 1;
        const bool gapFollows = next != keys.cend() && gapThreshold > 0 && next->time - key.time > gapThreshold;
        if (gapFollows) ++lostSpans;
        const InterpolationMode mode = gapFollows ? InterpolationMode::Step : InterpolationMode::Linear;
        maskIt->posXCurve.insertKeyframe(key.time, key.x, mode);
        maskIt->posYCurve.insertKeyframe(key.time, key.y, mode);
        maskIt->scaleXCurve.insertKeyframe(key.time, key.sx, mode);
        maskIt->scaleYCurve.insertKeyframe(key.time, key.sy, mode);
    }
    const double localTime = clipLocalPlayhead(*clip);
    if (glWidget) {
        glWidget->setClipMasks(clip->masks, localTime);
        glWidget->setEditMaskClipTime(localTime);
    }
    if (timelinePanel) timelinePanel->update();
    refreshCustomMaskList();
    QString message = QString("Tracked '%1': %2 keys.").arg(QString::fromStdString(maskIt->name)).arg(keys.size());
    if (lostSpans > 0) {
        message += QString(" Object lost in %1 span(s); the mask holds there — check and correct by hand.").arg(lostSpans);
    }
    if (statusBar()) statusBar()->showMessage(message, 7000);
}

void MainWindow::removeSelectedCustomMask() {
    MaskOwner owner;
    ClipMask* mask = editableMask(&owner);
    if (!mask) return;
    const std::string id = mask->id;
    AppState::instance().pushUndoState();
    owner.masks->erase(std::remove_if(owner.masks->begin(), owner.masks->end(),
        [&id](const ClipMask& m) { return m.id == id; }), owner.masks->end());
    EffectMasks::removeMask(*owner.effects, id);
    if (glWidget) glWidget->setActiveEditMask(nullptr);
    refreshActiveEffectsList();
    onTimelineScrubbed(currentPlayhead);
}

namespace {
// Edits a possibly animated value: with keys, it keys the playhead (auto-key,
// as in the preview); otherwise it changes the static value.
void setAnimatedValue(AnimationCurve& curve, double& base, double value, double localTime) {
    if (curve.getKeyframes().empty()) {
        base = value;
    } else {
        curve.insertKeyframe(localTime, value);
    }
}
} // namespace

void MainWindow::updateSelectedCustomMask() {
    if (syncingCustomMaskControls) return;
    MaskOwner owner;
    ClipMask* it = editableMask(&owner);
    if (!it) return;
    const double localTime = owner.localTime;

    if (customMaskEnabledCheck) it->enabled = customMaskEnabledCheck->isChecked();
    if (customMaskInvertCheck) it->inverted = customMaskInvertCheck->isChecked();
    if (customMaskClosedCheck && it->hasEditablePath()) it->closed = customMaskClosedCheck->isChecked();
    const MaskGenerator::Sample current = MaskGenerator::sample(*it, localTime);
    // Only write values the user changed so untouched animated properties
    // do not gain keys.
    if (customMaskFeatherSlider && customMaskFeatherSlider->value() != static_cast<int>(std::round(current.feather))) {
        setAnimatedValue(it->featherCurve, it->feather, customMaskFeatherSlider->value(), localTime);
    }
    if (customMaskOpacitySlider && customMaskOpacitySlider->value() != static_cast<int>(std::round(current.opacity * 100.0))) {
        setAnimatedValue(it->opacityCurve, it->opacity, customMaskOpacitySlider->value() / 100.0, localTime);
    }
    if (customMaskExpansionSlider && customMaskExpansionSlider->value() != static_cast<int>(std::round(current.expansion))) {
        setAnimatedValue(it->expansionCurve, it->expansion, customMaskExpansionSlider->value(), localTime);
    }
    if (customMaskModeCombo) it->mode = static_cast<MaskMode>(customMaskModeCombo->currentData().toInt());

    // Which effects use the mask lives on the effects (AppliedEffect::maskRefs);
    // these controls edit it from the mask's side.
    const int target = customMaskTargetCombo ? customMaskTargetCombo->currentIndex() : 0;
    const bool wasClipMask = it->maskSourceClip;
    it->maskSourceClip = target >= 2;
    if (it->maskSourceClip) {
        it->excludeRegion = target == 3;
        // A clip mask cuts the clip; it no longer limits effects.
        EffectMasks::removeMask(*owner.effects, it->id);
    } else {
        // 0 effects on inside, 1 effects off inside, 2 mixed (kept per effect).
        int action = customMaskEffectActionCombo ? customMaskEffectActionCombo->currentIndex() : 0;
        if (wasClipMask) action = 0;
        if (action < 2) it->excludeRegion = action == 1;
        const auto outsideFor = [&](const AppliedEffect& effect) {
            const EffectMaskRef* ref = EffectMasks::findRef(effect, it->id);
            return action == 2 && ref ? ref->outside : it->excludeRegion;
        };
        if (target == 0 || wasClipMask) {
            for (auto& effect : *owner.effects) EffectMasks::setRef(effect, it->id, true, outsideFor(effect));
        } else if (customMaskEffectTargets) {
            for (int row = 0; row < customMaskEffectTargets->count(); ++row) {
                const auto* item = customMaskEffectTargets->item(row);
                const std::string instanceId = item->data(Qt::UserRole).toString().toStdString();
                for (auto& effect : *owner.effects) {
                    if (effect.instanceId != instanceId) continue;
                    EffectMasks::setRef(effect, it->id, item->isSelected(), outsideFor(effect));
                }
            }
        }
        if (action < 2) EffectMasks::setPolarity(*owner.effects, it->id, it->excludeRegion);
    }
    if (customMaskEffectActionRow) customMaskEffectActionRow->setVisible(!it->maskSourceClip);
    if (customMaskEffectTargets) {
        const QSignalBlocker blocker(customMaskEffectTargets);
        customMaskEffectTargets->setVisible(!it->maskSourceClip);
        for (int row = 0; row < customMaskEffectTargets->count(); ++row) {
            QListWidgetItem* item = customMaskEffectTargets->item(row);
            const std::string instanceId = item->data(Qt::UserRole).toString().toStdString();
            const auto effect = std::find_if(owner.effects->begin(), owner.effects->end(),
                [&instanceId](const AppliedEffect& e) { return e.instanceId == instanceId; });
            if (effect != owner.effects->end()) item->setSelected(EffectMasks::findRef(*effect, it->id) != nullptr);
        }
        refreshMaskEffectTargetLabels(owner, *it);
        customMaskEffectTargets->setEnabled(it->enabled && target == 1);
    }
    if (customMaskValueLabels[0]) {
        customMaskValueLabels[0]->setText(QString("%1 px").arg(customMaskFeatherSlider->value()));
        customMaskValueLabels[1]->setText(QString("%1%").arg(customMaskOpacitySlider->value()));
        customMaskValueLabels[2]->setText(QString("%1 px").arg(customMaskExpansionSlider->value()));
    }
    if (glWidget) {
        glWidget->setActiveEditMask(customMaskEditCheck && customMaskEditCheck->isChecked() ? it : nullptr);
    }
    syncMaskToPreview(owner);

    // Update this row's label only; rebuilding lists here would re-enter the
    // signal handlers that called us.
    if (customMaskList && customMaskList->currentItem()) {
        QListWidgetItem* item = customMaskList->currentItem();
        item->setText(maskListLabel(*it, customMaskList->currentRow() + 1, owner.effects));
        item->setIcon(LabelUi::swatch(LabelUi::color(it->color, Labels::kDefaultMask), !it->enabled));
        QFont font = item->font();
        font.setItalic(!it->enabled);
        item->setFont(font);
    }
    updateEffectMaskBadges();
}

void MainWindow::keyframeSelectedMaskTransform() {
    MaskOwner owner;
    ClipMask* it = editableMask(&owner);
    if (!it) return;
    AppState::instance().pushUndoState();
    const double localTime = owner.localTime;
    const MaskGenerator::Sample sample = MaskGenerator::sample(*it, localTime);
    it->posXCurve.insertKeyframe(localTime, sample.posX);
    it->posYCurve.insertKeyframe(localTime, sample.posY);
    it->scaleXCurve.insertKeyframe(localTime, sample.scaleX);
    it->scaleYCurve.insertKeyframe(localTime, sample.scaleY);
    it->rotationCurve.insertKeyframe(localTime, sample.rotation);
    it->featherCurve.insertKeyframe(localTime, sample.feather);
    it->opacityCurve.insertKeyframe(localTime, sample.opacity);
    it->expansionCurve.insertKeyframe(localTime, sample.expansion);
    if (it->hasEditablePath()) MaskPath::setKeyframe(it->pathKeyframes, localTime, sample.points);
    syncMaskToPreview(owner);
    refreshCustomMaskList();
    if (statusBar()) statusBar()->showMessage(it->hasEditablePath()
        ? "Mask keyframe set (path, transform, feather, opacity, expansion)."
        : "Mask keyframe set (transform, feather, opacity, expansion).", 2500);
}

void MainWindow::removeMaskKeyframesAtPlayhead() {
    MaskOwner owner;
    ClipMask* it = editableMask(&owner);
    if (!it) return;
    const double localTime = owner.localTime;
    constexpr double tolerance = 0.02;
    std::vector<AnimationCurve*> curves = { &it->posXCurve, &it->posYCurve, &it->scaleXCurve, &it->scaleYCurve,
        &it->rotationCurve, &it->featherCurve, &it->opacityCurve, &it->expansionCurve };
    const bool any = MaskPath::hasKeyframeAt(it->pathKeyframes, localTime, tolerance) ||
        std::any_of(curves.begin(), curves.end(), [=](AnimationCurve* c) { return c->hasKeyframeAt(localTime, tolerance); });
    if (!any) {
        if (statusBar()) statusBar()->showMessage("No mask keyframe at the playhead.", 2500);
        return;
    }
    AppState::instance().pushUndoState();
    // Removing the last key of a property keeps its current value as the
    // static value, so the mask does not jump back to an old setting.
    const MaskGenerator::Sample sample = MaskGenerator::sample(*it, localTime);
    const std::array<double*, 8> bases = { &it->posX, &it->posY, &it->scaleX, &it->scaleY,
        &it->rotation, &it->feather, &it->opacity, &it->expansion };
    const std::array<double, 8> values = { sample.posX, sample.posY, sample.scaleX, sample.scaleY,
        sample.rotation, sample.feather, sample.opacity, sample.expansion };
    for (size_t i = 0; i < curves.size(); ++i) {
        curves[i]->removeKeyframeAt(localTime, tolerance);
        if (curves[i]->getKeyframes().empty()) *bases[i] = values[i];
    }
    MaskPath::removeKeyframe(it->pathKeyframes, localTime, tolerance);
    if (it->pathKeyframes.empty() && it->hasEditablePath()) it->points = sample.points;
    syncMaskToPreview(owner);
    refreshCustomMaskList();
    if (statusBar()) statusBar()->showMessage("Mask keyframe removed.", 2000);
}

void MainWindow::jumpToMaskKeyframe(int direction) {
    MaskOwner owner;
    ClipMask* it = selectedCustomMask(&owner);
    if (!it) return;
    std::vector<double> times;
    for (const AnimationCurve* curve : { &it->posXCurve, &it->posYCurve, &it->scaleXCurve, &it->scaleYCurve,
             &it->rotationCurve, &it->featherCurve, &it->opacityCurve, &it->expansionCurve }) {
        for (const auto& key : curve->getKeyframes()) times.push_back(key.time);
    }
    for (const auto& key : it->pathKeyframes) times.push_back(key.time);
    // Keys are in content time; compare where they sit on the timeline so a
    // retimed or reversed clip still steps left/right in timeline order.
    const auto map = owner.clip ? owner.clip->timeMap() : ClipTimeMap{};
    const double now = currentPlayhead;
    double best = direction > 0 ? std::numeric_limits<double>::max() : -std::numeric_limits<double>::max();
    bool found = false;
    for (double key : times) {
        if (owner.clip && !ClipTime::visibleKey(key, map.sourceSpan(), map.reversed())) continue;
        const double t = owner.clip ? owner.clip->timelineStart + map.localAt(owner.clip->sourceStart + key)
                                    : owner.timelineOffset + key;
        if (direction > 0 && t > now + 1e-3 && t < best) { best = t; found = true; }
        if (direction < 0 && t < now - 1e-3 && t > best) { best = t; found = true; }
    }
    if (!found) {
        if (statusBar()) statusBar()->showMessage(direction > 0 ? "No later mask keyframe." : "No earlier mask keyframe.", 2000);
        return;
    }
    onTimelineScrubbed(best);
    selectCustomMask();
}

void MainWindow::applyMaskPathEdit(const std::vector<MaskPoint>& points, bool closed, bool curved) {
    MaskOwner owner;
    ClipMask* mask = editableMask(&owner);
    if (!mask || !mask->hasEditablePath() || points.size() < 2) return;
    if (curved && mask->shapeType == MaskShapeType::Polygon &&
        std::any_of(points.begin(), points.end(), [](const MaskPoint& p) { return MaskPath::isSmooth(p); })) {
        mask->shapeType = MaskShapeType::Bezier;
    }
    mask->closed = closed;
    if (mask->pathKeyframes.empty()) {
        mask->points = points;
    } else {
        MaskPath::setKeyframe(mask->pathKeyframes, owner.localTime, points);
    }
    syncMaskToPreview(owner);
}

void MainWindow::insertMaskVertex(int segment, float t) {
    MaskOwner owner;
    ClipMask* mask = editableMask(&owner);
    if (!mask || !mask->hasEditablePath()) return;
    // Insert into the base path and every key with the same topology so the
    // path stays interpolable.
    const size_t count = mask->evalPoints(owner.localTime).size();
    if (mask->points.size() == count) MaskPath::insertPoint(mask->points, mask->closed, segment, t);
    for (auto& key : mask->pathKeyframes) {
        if (key.points.size() == count) MaskPath::insertPoint(key.points, mask->closed, segment, t);
    }
    syncMaskToPreview(owner);
}

void MainWindow::removeMaskVertex(int index) {
    MaskOwner owner;
    ClipMask* mask = editableMask(&owner);
    if (!mask || !mask->hasEditablePath()) return;
    const size_t count = mask->evalPoints(owner.localTime).size();
    if (mask->points.size() == count) MaskPath::removePoint(mask->points, index);
    for (auto& key : mask->pathKeyframes) {
        if (key.points.size() == count) MaskPath::removePoint(key.points, index);
    }
    syncMaskToPreview(owner);
}

void MainWindow::setSelectedMaskFeather(double feather) {
    MaskOwner owner;
    ClipMask* mask = editableMask(&owner);
    if (!mask) return;
    setAnimatedValue(mask->featherCurve, mask->feather, std::clamp(feather, 0.0, 400.0), owner.localTime);
    if (customMaskFeatherSlider) {
        const QSignalBlocker blocker(customMaskFeatherSlider);
        customMaskFeatherSlider->setValue(static_cast<int>(std::round(feather)));
        if (customMaskValueLabels[0]) customMaskValueLabels[0]->setText(QString("%1 px").arg(customMaskFeatherSlider->value()));
    }
    syncMaskToPreview(owner);
}

void MainWindow::convertSelectedMaskToPath() {
    MaskOwner owner;
    ClipMask* mask = editableMask(&owner);
    if (!mask || mask->hasEditablePath()) return;
    AppState::instance().pushUndoState();
    MaskGenerator::convertToPath(*mask);
    if (glWidget && customMaskEditCheck && customMaskEditCheck->isChecked()) glWidget->setActiveEditMask(mask);
    syncMaskToPreview(owner);
    refreshCustomMaskList();
    if (statusBar()) statusBar()->showMessage("Converted to an editable path.", 2500);
}

void MainWindow::renameSelectedCustomMask() {
    MaskOwner owner;
    ClipMask* mask = editableMask(&owner);
    if (!mask) return;
    const auto id = mask->id;
    bool ok = false;
    const QString name = QInputDialog::getText(this, "Rename Mask", "Name:", QLineEdit::Normal,
        QString::fromStdString(mask->name), &ok).trimmed();
    mask = editableMask(&owner);
    if (!ok || !mask || mask->id != id || name.isEmpty() || name.toStdString() == mask->name) return;
    AppState::instance().pushUndoState();
    mask->name = name.toStdString();
    refreshCustomMaskList();
}

void MainWindow::duplicateSelectedCustomMask() {
    MaskOwner owner;
    ClipMask* mask = editableMask(&owner);
    if (!mask) return;
    ClipMask copy = *mask;
    copy.id = uniqueMaskId(owner);
    copy.name += " copy";
    const std::string originalId = mask->id;
    addMaskToOwner(owner, std::move(copy), "Mask duplicated.", originalId);
}

void MainWindow::moveSelectedCustomMask(int direction) {
    MaskOwner owner;
    ClipMask* mask = editableMask(&owner);
    if (!mask) return;
    const auto index = static_cast<int>(mask - owner.masks->data());
    const int target = index + direction;
    if (target < 0 || target >= static_cast<int>(owner.masks->size())) return;
    AppState::instance().pushUndoState();
    std::swap((*owner.masks)[static_cast<size_t>(index)], (*owner.masks)[static_cast<size_t>(target)]);
    refreshCustomMaskList();
    syncMaskToPreview(owner);
}

void MainWindow::updateEffectMaskBadges() {
    // Mask names, states and usage changed: refresh each effect's
    // "applies to" dropdown in place (rows and selection stay).
    if (!activeEffectsList) return;
    const MaskOwner owner = currentMaskOwner();
    if (!owner) return;
    for (int row = 0; row < activeEffectsList->count(); ++row) {
        QListWidgetItem* item = activeEffectsList->item(row);
        QWidget* rowWidget = activeEffectsList->itemWidget(item);
        auto* combo = rowWidget ? rowWidget->findChild<QComboBox*>("effectAppliesTo") : nullptr;
        if (!combo) continue;
        const std::string instanceId = item->data(Qt::UserRole + 1).toString().toStdString();
        const auto effect = std::find_if(owner.effects->begin(), owner.effects->end(),
            [&instanceId](const AppliedEffect& e) { return e.instanceId == instanceId; });
        if (effect != owner.effects->end()) populateEffectRegionCombo(combo, *effect, owner);
    }
}
