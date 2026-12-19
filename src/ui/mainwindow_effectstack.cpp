#include "mainwindow.h"
#include "core/appstate.h"
#include "engine/builtineffects.h"

#include <QAbstractItemModel>
#include <QFileInfo>
#include <QFileDialog>
#include <QJsonDocument>
#include <QSaveFile>
#include <QListWidget>
#include <QMenu>
#include <QStatusBar>
#include <QUuid>

#include <algorithm>
#include <map>

void MainWindow::enableEffectReordering() {
    auto* list = activeEffectsList;
    list->setDragDropMode(QAbstractItemView::InternalMove);
    list->setDefaultDropAction(Qt::MoveAction);
    list->setDropIndicatorShown(true);
    list->setDragDropOverwriteMode(false);
    list->setSelectionMode(QAbstractItemView::SingleSelection);
    connect(list->model(), &QAbstractItemModel::rowsMoved, this,
            [this, list](const QModelIndex&, int first, int last, const QModelIndex&, int destination) {
        const int row = destination > first ? destination - 1 : destination;
        const auto* layer = currentLayer();
        auto* stack = activeEffects();
        if (!layer || layer->locked || !stack || first != last || !list->item(row)) {
            QTimer::singleShot(0, this, &MainWindow::refreshActiveEffectsList);
            return;
        }
        std::map<std::string, int> order;
        for (int i = 0; i < list->count(); ++i) {
            order.emplace(list->item(i)->data(Qt::UserRole + 1).toString().toStdString(), i);
        }
        // Keep legacy entries not shown by the list in their original slots.
        std::vector<size_t> visible;
        std::vector<size_t> indices(order.size(), stack->size());
        for (size_t i = 0; i < stack->size(); ++i) {
            const auto found = order.find((*stack)[i].instanceId);
            if (found == order.end() || size_t(found->second) >= indices.size()) continue;
            indices[found->second] = i;
            visible.push_back(i);
        }
        if (order.size() != size_t(list->count()) || visible.size() != indices.size() ||
            std::find(indices.begin(), indices.end(), stack->size()) != indices.end()) {
            QTimer::singleShot(0, this, &MainWindow::refreshActiveEffectsList);
            return;
        }
        if (visible == indices) return;
        const auto moved = list->item(row)->data(Qt::UserRole + 1).toString();
        auto reordered = *stack;
        for (size_t i = 0; i < visible.size(); ++i) reordered[visible[i]] = (*stack)[indices[i]];
        AppState::instance().pushUndoState("Reorder effects");
        *stack = std::move(reordered);
        // Rebuilding item widgets during Qt's drop would destroy the drag source.
        QTimer::singleShot(0, this, [this, moved, owner = currentMaskOwner().idBase] {
            if (currentMaskOwner().idBase == owner) refreshStackEdit(moved);
            else onTimelineScrubbed(currentPlayhead);
        });
    });
}

void MainWindow::refreshStackEdit(const QString& instanceId) {
    lastParameterUndoKey.clear();
    refreshActiveEffectsList();
    selectActiveEffectRow(instanceId);
    timelinePanel->update();
    onTimelineScrubbed(currentPlayhead);
}

void MainWindow::changeStackEffect(const QString& instanceId, StackCommand command) {
    const auto* layer = currentLayer();
    auto* effects = activeEffects();
    auto* effect = effectForEdit(instanceId);
    if (!layer || layer->locked || !effects || !effect || effect->instanceId != instanceId.toStdString()) {
        refreshActiveEffectsList();
        return;
    }
    const auto name = effectLabel(*effect);
    auto selected = instanceId;
    switch (command) {
    case StackCommand::Duplicate: {
        if (BuiltinEffects::isDecoderEffect(effect->pluginId)) return;
        auto copy = *effect;
        selected = QUuid::createUuid().toString(QUuid::WithoutBraces);
        copy.instanceId = selected.toStdString();
        copy.name = (name + " copy").toStdString();
        const auto index = effect - effects->data();
        AppState::instance().pushUndoState("Duplicate " + name);
        effects->insert(effects->begin() + index + 1, std::move(copy));
        break;
    }
    case StackCommand::Reset:
        if (std::none_of(effect->parameters.begin(), effect->parameters.end(), [](const ShaderParameter& p) {
            return !p.curve.getKeyframes().empty() || p.currentVal != p.defaultVal;
        })) return;
        AppState::instance().pushUndoState("Reset " + name);
        for (auto& p : effect->parameters) {
            p.currentVal = p.defaultVal;
            p.curve = AnimationCurve(p.defaultVal);
        }
        break;
    case StackCommand::ResetName:
        if (effect->name.empty()) return;
        AppState::instance().pushUndoState("Reset effect name");
        effect->name.clear();
        break;
    case StackCommand::Enable:
    case StackCommand::Bypass: {
        const bool enable = command == StackCommand::Enable;
        if (effect->enabled == enable) return;
        AppState::instance().pushUndoState((enable ? "Enable " : "Bypass ") + name);
        effect->enabled = enable;
        break;
    }
    }
    refreshStackEdit(selected);
}

void MainWindow::showActiveEffectMenu(const QPoint& pos) {
    auto* list = activeEffectsList;
    auto* item = list ? list->itemAt(pos) : nullptr;
    if (!item) return;
    list->setCurrentItem(item);
    const auto instance = item->data(Qt::UserRole + 1).toString();
    const auto* layer = currentLayer();
    const auto* fx = effectForEdit(instance);
    if (!layer || !fx) return;
    if (layer->locked) {
        statusBar()->showMessage("Unlock the track to edit its effects.", 3000);
        return;
    }
    const auto scope = currentMaskOwner().idBase;
    const int row = list->row(item);
    const bool wasEnabled = fx->enabled;
    QMenu menu(this);
    menu.setObjectName("effectStackMenu");
    auto* bypass = menu.addAction(wasEnabled ? "Bypass Effect" : "Enable Effect");
    auto* duplicate = menu.addAction("Duplicate Effect");
    duplicate->setEnabled(!BuiltinEffects::isDecoderEffect(fx->pluginId));
    auto* up = menu.addAction("Move Up");
    auto* down = menu.addAction("Move Down");
    up->setEnabled(row > 0);
    down->setEnabled(row + 1 < list->count());
    menu.addSeparator();
    auto* reset = menu.addAction("Reset Parameters and Keyframes");
    reset->setEnabled(!fx->parameters.empty());
    auto* rename = menu.addAction("Rename…");
    auto* resetName = fx->name.empty() ? nullptr : menu.addAction("Reset Name");
    QAction* lutFile = nullptr;
    if (const auto* plugin = PluginManager::instance().findPlugin(fx->pluginId); plugin && plugin->usesLut) {
        lutFile = menu.addAction(fx->resource.empty() ? QString("Choose LUT File…")
            : QString("Choose LUT File… (%1)").arg(QFileInfo(QString::fromStdString(fx->resource)).fileName()));
    }
    menu.addSeparator();
    auto* remove = menu.addAction("Remove Effect");
    const auto* chosen = menu.exec(list->viewport()->mapToGlobal(pos));
    layer = currentLayer();
    if (!chosen || !layer || layer->locked || currentMaskOwner().idBase != scope || !list->item(row) ||
        list->item(row)->data(Qt::UserRole + 1).toString() != instance) return;
    if (chosen == up || chosen == down) list->model()->moveRow({}, row, {}, chosen == up ? row - 1 : row + 2);
    else if (chosen == bypass) changeStackEffect(instance, wasEnabled ? StackCommand::Bypass : StackCommand::Enable);
    else if (chosen == duplicate) changeStackEffect(instance, StackCommand::Duplicate);
    else if (chosen == reset) changeStackEffect(instance, StackCommand::Reset);
    else if (chosen == resetName) changeStackEffect(instance, StackCommand::ResetName);
    else if (chosen == rename) renameEffect(instance);
    else if (chosen == lutFile) chooseLutFile(instance.toStdString());
    else if (chosen == remove) removeEffectByKey(instance);
}

void MainWindow::chooseStackPreset(bool save) {
    const auto scope = currentMaskOwner().idBase;
    if (scope.empty() || (!layerScope && selectedClipId.isEmpty())) {
        statusBar()->showMessage("Select a video clip or layer in Active Effects first.", 4000);
        return;
    }
    QFileDialog file(this, save ? "Save Effect Stack Preset" : "Apply Effect Stack Preset");
    file.setAcceptMode(save ? QFileDialog::AcceptSave : QFileDialog::AcceptOpen);
    file.setNameFilter("Z Effect Stacks (*.zfx)");
    file.setDefaultSuffix("zfx");
    file.setFileMode(save ? QFileDialog::AnyFile : QFileDialog::ExistingFile);
    if (file.exec() != QDialog::Accepted || file.selectedFiles().isEmpty()) return;
    if (currentMaskOwner().idBase != scope) {
        statusBar()->showMessage("Selection changed. Choose the target again.", 4000);
        return;
    }
    const auto error = stackPresetFile(file.selectedFiles().first(), save);
    if (!error.isEmpty()) statusBar()->showMessage(error, 6500);
    else {
        if (!save) revealPanel("panelActiveEffects");
        statusBar()->showMessage(save ? "Saved the effect stack." : "Appended effects and their masks. Undo removes them together.", 3500);
    }
}

QString MainWindow::stackPresetFile(const QString& path, bool save) {
    if (!path.endsWith(".zfx", Qt::CaseInsensitive)) return "Use the .zfx file extension for effect presets.";
    auto owner = currentMaskOwner();
    const auto* layer = currentLayer();
    if (!owner || !owner.effects || !layer || layer->type != TimelineTrackType::Video ||
        (!owner.layer && selectedClipId.isEmpty())) return "Select a video clip or layer first.";
    if (!save && layer->locked) return "Unlock the destination track first.";
    QJsonObject data;
    if (save) {
        if (owner.effects->empty()) return "This stack has no effects to save.";
        data = EffectPreset{owner.layer, owner.timelineOffset, *owner.effects, *owner.masks}.toJson();
    } else {
        QFile input(path);
        if (!input.open(QIODevice::ReadOnly)) return input.errorString();
        data = QJsonDocument::fromJson(input.readAll()).object();
    }
    EffectPreset preset;
    if (auto error = EffectPreset::read(data, preset); !error.isEmpty()) return error;
    if (preset.layer != owner.layer) {
        return preset.layer ? "Switch Active Effects to Layer to use this preset." : "Switch Active Effects to Clip to use this preset.";
    }
    for (const auto& fx : preset.effects) {
        const auto* plugin = PluginManager::instance().findPlugin(fx.pluginId);
        if ((!plugin && !BuiltinEffects::find(fx.pluginId)) || fx.pluginId == "object_mask" ||
            (plugin && QString::fromStdString(plugin->category).startsWith("Transitions", Qt::CaseInsensitive))) {
            return "Unavailable effect in preset: " + QString::fromStdString(fx.pluginId);
        }
        if (!fx.resource.empty()) {
            const QFileInfo lut(QString::fromStdString(fx.resource));
            if (!plugin || !plugin->usesLut || lut.suffix().compare("cube", Qt::CaseInsensitive) || !lut.isFile()) {
                return "The preset needs a valid local LUT file.";
            }
        }
    }
    if (save) {
        QSaveFile output(path);
        if (!output.open(QIODevice::WriteOnly)) return output.errorString();
        const auto bytes = QJsonDocument(data).toJson(QJsonDocument::Compact);
        if (output.write(bytes) != bytes.size() || !output.commit()) return output.errorString();
        return {};
    }
    auto effects = *owner.effects;
    auto masks = *owner.masks;
    TimelineEdit::appendEffectStack(effects, masks, preset.effects, preset.masks, owner.timelineOffset - preset.origin, false);
    const auto first = QString::fromStdString(effects[owner.effects->size()].instanceId);
    AppState::instance().pushUndoState("Apply effect stack preset");
    if (!owner.layer) currentClip()->useClipEffects = true;
    *owner.effects = std::move(effects);
    *owner.masks = std::move(masks);
    refreshStackEdit(first);
    return {};
}
