#include "shortcutmanager.h"
#include <QSettings>
#include <QCoreApplication>

namespace {

QString appSettingsOrg() {
    return QCoreApplication::organizationName().isEmpty() ? QStringLiteral("Z-Creative") : QCoreApplication::organizationName();
}
QString appSettingsApp() {
    return QCoreApplication::applicationName().isEmpty() ? QStringLiteral("Z") : QCoreApplication::applicationName();
}
}

ShortcutManager::ShortcutManager() {
    initialize();
    loadFromSettings();
}

void ShortcutManager::initialize() {
    definitions = {
        // Playback
        {"playback.toggle", "Playback", "Play / Pause", "Space", "Space"},
        {"playback.step_fwd", "Playback", "Step Forward 1 Frame", "Right", "Right"},
        {"playback.step_back", "Playback", "Step Backward 1 Frame", "Left", "Left"},
        {"playback.jump_start", "Playback", "Jump to Start", "Home", "Home"},
        {"playback.jump_end", "Playback", "Jump to End", "End", "End"},
        {"playback.mark_in", "Playback", "Set Mark In", "I", "I"},
        {"playback.mark_out", "Playback", "Set Mark Out", "O", "O"},
        {"playback.clear_inout", "Playback", "Clear In/Out Range", "Ctrl+Shift+X", "Ctrl+Shift+X"},

        // Edit
        {"edit.cut_clip", "Edit", "Cut Clip at Playhead", "Ctrl+K", "Ctrl+K"},
        {"edit.delete_clip", "Edit", "Delete Selected", "Delete", "Delete"},
        {"edit.cut_selection", "Edit", "Cut Selected Clips", "Ctrl+X", "Ctrl+X"},
        {"edit.copy", "Edit", "Copy Selected Clips", "Ctrl+C", "Ctrl+C"},
        {"edit.paste", "Edit", "Paste Clips at Playhead", "Ctrl+V", "Ctrl+V"},
        {"edit.duplicate", "Edit", "Duplicate Selected Clips", "Ctrl+D", "Ctrl+D"},
        {"edit.select_all", "Edit", "Select All Clips", "Ctrl+A", "Ctrl+A"},
        {"edit.deselect", "Edit", "Deselect All", "Ctrl+Shift+A", "Ctrl+Shift+A"},
        {"edit.nudge_left", "Edit", "Nudge Selection Left 1 Frame", "Alt+Left", "Alt+Left"},
        {"edit.nudge_right", "Edit", "Nudge Selection Right 1 Frame", "Alt+Right", "Alt+Right"},
        {"edit.link", "Edit", "Link Clips", "Ctrl+L", "Ctrl+L"},
        {"edit.unlink", "Edit", "Unlink Clips", "Ctrl+Shift+L", "Ctrl+Shift+L"},
        {"edit.undo", "Edit", "Undo", "Ctrl+Z", "Ctrl+Z"},
        {"edit.redo", "Edit", "Redo", "Ctrl+Shift+Z", "Ctrl+Shift+Z"},
        {"edit.preferences", "Edit", "Preferences", "Ctrl+,", "Ctrl+,"},

        // File
        {"file.import", "File", "Import Media Clip", "Ctrl+I", "Ctrl+I"},
        {"file.open_project", "File", "Open Project", "Ctrl+O", "Ctrl+O"},
        {"file.save_project", "File", "Save Project", "Ctrl+S", "Ctrl+S"},
        {"file.export_video", "File", "Export Video", "Ctrl+E", "Ctrl+E"},

        // View & Navigation
        {"view.zoom_in", "View", "Zoom In Timeline", "+", "+"},
        {"view.zoom_out", "View", "Zoom Out Timeline", "-", "-"},
        {"view.zoom_fit", "View", "Fit Timeline to Window", "Ctrl+0", "Ctrl+0"},
    };

    idToIndex.clear();
    for (size_t i = 0; i < definitions.size(); ++i) {
        idToIndex[definitions[i].id] = i;
    }
}

void ShortcutManager::loadFromSettings() {
    QSettings settings(appSettingsOrg(), appSettingsApp());
    settings.beginGroup("Shortcuts");
    for (auto& def : definitions) {
        if (settings.contains(def.id)) {
            def.currentKey = settings.value(def.id).toString();
        }
    }
    settings.endGroup();
}

void ShortcutManager::saveToSettings() {
    QSettings settings(appSettingsOrg(), appSettingsApp());
    settings.beginGroup("Shortcuts");
    for (const auto& def : definitions) {
        settings.setValue(def.id, def.currentKey);
    }
    settings.endGroup();
    emit shortcutsChanged();
}

void ShortcutManager::resetToDefaults() {
    for (auto& def : definitions) {
        def.currentKey = def.defaultKey;
    }
    saveToSettings();
}

QKeySequence ShortcutManager::getShortcut(const QString& id) const {
    auto it = idToIndex.find(id);
    if (it != idToIndex.end()) {
        const QString& keyStr = definitions[it.value()].currentKey;
        if (!keyStr.isEmpty()) {
            return QKeySequence(keyStr, QKeySequence::PortableText);
        }
    }
    return QKeySequence();
}

void ShortcutManager::setShortcut(const QString& id, const QKeySequence& sequence) {
    auto it = idToIndex.find(id);
    if (it != idToIndex.end()) {
        definitions[it.value()].currentKey = sequence.toString(QKeySequence::PortableText);
    }
}

QString ShortcutManager::displayText(const QString& id) const {
    return getShortcut(id).toString(QKeySequence::NativeText);
}

QString ShortcutManager::withShortcut(const QString& text, const QString& id) const {
    const QString key = displayText(id);
    return key.isEmpty() ? text : QString("%1 (%2)").arg(text, key);
}

QStringList ShortcutManager::conflicts() const {
    QStringList result;
    for (size_t i = 0; i < definitions.size(); ++i) {
        const QKeySequence a = getShortcut(definitions[i].id);
        if (a.isEmpty()) continue;
        for (size_t j = i + 1; j < definitions.size(); ++j) {
            if (getShortcut(definitions[j].id) == a) {
                result << QString("%1 and %2 (%3)").arg(definitions[i].name, definitions[j].name, a.toString(QKeySequence::NativeText));
            }
        }
    }
    return result;
}
