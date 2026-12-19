#include "shortcutmanager.h"
#include <QSettings>
#include <QCoreApplication>
#include <algorithm>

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
        {"playback.timecode", "Playback", "Go to Timecode", "Ctrl+J", "Ctrl+J"},
        {"playback.toggle", "Playback", "Play / Pause", "Space", "Space"},
        {"playback.step_fwd", "Playback", "Step Forward 1 Frame", "Right", "Right"},
        {"playback.step_back", "Playback", "Step Backward 1 Frame", "Left", "Left"},
        {"playback.jump_start", "Playback", "Jump to Start", "Home", "Home"},
        {"playback.jump_end", "Playback", "Jump to End", "End", "End"},
        {"playback.mark_in", "Playback", "Set Mark In", "I", "I"},
        {"playback.mark_out", "Playback", "Set Mark Out", "O", "O"},
        {"playback.clear_inout", "Playback", "Clear In/Out Range", "Ctrl+Shift+X", "Ctrl+Shift+X"},
        {"playback.step_fwd5", "Playback", "Step Forward 5 Frames", "Shift+Right", "Shift+Right"},
        {"playback.step_back5", "Playback", "Step Backward 5 Frames", "Shift+Left", "Shift+Left"},
        {"playback.next_edit", "Playback", "Go to Next Edit Point", "Down", "Down"},
        {"playback.prev_edit", "Playback", "Go to Previous Edit Point", "Up", "Up"},
        {"playback.mark_clip", "Playback", "Mark Clip (In/Out around the clip)", "X", "X"},
        {"playback.mark_selection", "Playback", "Mark Selection (In/Out around the selection)", "/", "/"},
        {"playback.goto_in", "Playback", "Go to In", "Shift+I", "Shift+I"},
        {"playback.goto_out", "Playback", "Go to Out", "Shift+O", "Shift+O"},
        {"playback.shuttle_left", "Playback", "Shuttle Left (J)", "J", "J"},
        {"playback.shuttle_stop", "Playback", "Shuttle Stop (K)", "K", "K"},
        {"playback.shuttle_right", "Playback", "Shuttle Right (L)", "L", "L"},

        {"edit.cut_clip", "Edit", "Split at Playhead", "Ctrl+K", "Ctrl+K"},
        {"edit.delete_clip", "Edit", "Delete Selected", "Delete", "Delete"},
        {"edit.cut_selection", "Edit", "Cut Selected Clips", "Ctrl+X", "Ctrl+X"},
        {"edit.copy", "Edit", "Copy Selected Clips", "Ctrl+C", "Ctrl+C"},
        {"edit.paste", "Edit", "Paste Clips at Playhead", "Ctrl+V", "Ctrl+V"},
        {"edit.paste_insert", "Edit", "Paste Insert (later clips move right)", "Ctrl+Shift+V", "Ctrl+Shift+V"},
        {"edit.extend_edit", "Edit", "Extend Edit to Playhead", "E", "E"},
        {"edit.move_up", "Edit", "Move Selection to the Track Above", "Alt+Up", "Alt+Up"},
        {"edit.move_down", "Edit", "Move Selection to the Track Below", "Alt+Down", "Alt+Down"},
        {"edit.duplicate", "Edit", "Duplicate Selected Clips", "Ctrl+D", "Ctrl+D"},
        {"edit.select_at_playhead", "Edit", "Select Clip at Playhead", "D", "D"},
        {"edit.select_all", "Edit", "Select All Clips", "Ctrl+A", "Ctrl+A"},
        {"edit.deselect", "Edit", "Deselect All", "Ctrl+Shift+A", "Ctrl+Shift+A"},
        {"edit.nudge_left", "Edit", "Nudge Selection Left 1 Frame", "Alt+Left", "Alt+Left"},
        {"edit.nudge_right", "Edit", "Nudge Selection Right 1 Frame", "Alt+Right", "Alt+Right"},
        {"edit.ripple_delete", "Edit", "Ripple Delete (delete and close the gap)", "Shift+Del", "Shift+Del"},
        {"edit.enable_clip", "Edit", "Enable / Disable Clip", "Shift+E", "Shift+E"},
        {"edit.add_edit_all", "Edit", "Add Edit to All Tracks", "Ctrl+Shift+K", "Ctrl+Shift+K"},
        {"edit.ripple_trim_prev", "Edit", "Ripple Trim Previous Edit to Playhead", "Q", "Q"},
        {"edit.ripple_trim_next", "Edit", "Ripple Trim Next Edit to Playhead", "W", "W"},
        {"edit.lift", "Edit", "Lift (remove In to Out, leave a gap)", ";", ";"},
        {"edit.extract", "Edit", "Extract (remove In to Out, close the gap)", "'", "'"},
        {"edit.paste_attributes", "Edit", "Paste Attributes", "Ctrl+Alt+V", "Ctrl+Alt+V"},
        {"edit.remove_attributes", "Edit", "Remove Attributes", "", ""},
        {"edit.insert", "Edit", "Insert (Source Monitor In to Out at the playhead)", ",", ","},
        {"edit.overwrite", "Edit", "Overwrite (Source Monitor In to Out at the playhead)", ".", "."},
        {"edit.match_frame", "Edit", "Match Frame (open the clip in the Source Monitor)", "F", "F"},
        {"edit.group", "Edit", "Group Clips", "Ctrl+G", "Ctrl+G"},
        {"edit.ungroup", "Edit", "Ungroup Clips", "Ctrl+Shift+G", "Ctrl+Shift+G"},
        {"edit.frame_hold", "Edit", "Add Frame Hold", "", ""},
        {"edit.insert_frame_hold", "Edit", "Insert Frame Hold Segment", "", ""},
        {"edit.audio_gain", "Edit", "Audio Gain", "G", "G"},
        {"edit.link", "Edit", "Link Clips", "Ctrl+L", "Ctrl+L"},
        {"edit.unlink", "Edit", "Unlink Clips", "Ctrl+Shift+L", "Ctrl+Shift+L"},
        {"edit.speed", "Edit", "Clip Speed / Duration", "Ctrl+R", "Ctrl+R"},
        {"edit.clip_audio", "Edit", "Clip Volume and Fades", "", ""},
        {"edit.undo", "Edit", "Undo", "Ctrl+Z", "Ctrl+Z"},
        {"edit.redo", "Edit", "Redo", "Ctrl+Shift+Z", "Ctrl+Shift+Z"},
        {"edit.preferences", "Edit", "Preferences", "Ctrl+,", "Ctrl+,"},

        {"file.new_project", "File", "New Project", "Ctrl+N", "Ctrl+N"},
        {"file.import", "File", "Import Videos", "Ctrl+I", "Ctrl+I"},
        {"file.open_project", "File", "Open Project", "Ctrl+O", "Ctrl+O"},
        {"file.save_project", "File", "Save Project", "Ctrl+S", "Ctrl+S"},
        {"file.export_video", "File", "Export Video", "Ctrl+E", "Ctrl+E"},
        {"file.export_frame", "File", "Export Frame", "Ctrl+Shift+E", "Ctrl+Shift+E"},
        {"file.new_text", "File", "New Text Layer", "Ctrl+T", "Ctrl+T"},
        {"sequence.prerender", "Sequence", "Pre-render Stacked Clips", "Ctrl+Shift+R", "Ctrl+Shift+R"},
        {"sequence.default_transition", "Sequence", "Apply Default Video Transition", "Shift+D", "Shift+D"},
        {"sequence.default_audio_transition", "Sequence", "Apply Default Audio Transition (Constant Power)", "Ctrl+Shift+D", "Ctrl+Shift+D"},

        {"file.save_as", "File", "Save Project As", "Ctrl+Shift+S", "Ctrl+Shift+S"},
        {"file.adjustment", "File", "Create Adjustment Layer", "Ctrl+Alt+Y", "Ctrl+Alt+Y"},
        {"sequence.video_track", "Sequence", "Add Video Track", "Ctrl+Alt+Up", "Ctrl+Alt+Up"},
        {"sequence.audio_track", "Sequence", "Add Audio Track", "Ctrl+Alt+Down", "Ctrl+Alt+Down"},
        {"help.quick_start", "Help", "Quick Start", "F1", "F1"},
        {"view.shortcuts", "View", "Keyboard Shortcuts", "Ctrl+Alt+K", "Ctrl+Alt+K"},
        {"view.effects", "View", "Browse Effects and Transitions", "F3", "F3"},
        {"view.effect_controls", "View", "Open Effect Controls", "F4", "F4"},
        {"view.inspector", "View", "Open Inspector", "F5", "F5"},
        {"view.timeline", "View", "Focus Timeline", "F6", "F6"},
        {"view.active_effects", "View", "Show Active Effects", "Shift+F3", "Shift+F3"},
        {"view.commands", "View", "Find Commands and Panels", "Ctrl+Shift+P", "Ctrl+Shift+P"},

        {"tool.selection", "Tools", "Selection Tool", "V", "V"},
        {"tool.razor", "Tools", "Razor Tool", "C", "C"},
        {"tool.ripple", "Tools", "Ripple Edit Tool", "B", "B"},
        {"tool.rolling", "Tools", "Rolling Edit Tool", "N", "N"},
        {"tool.slip", "Tools", "Slip Tool", "Y", "Y"},
        {"tool.slide", "Tools", "Slide Tool", "U", "U"},
        {"tool.rate_stretch", "Tools", "Rate Stretch Tool", "R", "R"},
        {"tool.track_select_forward", "Tools", "Track Select Forward Tool", "A", "A"},
        {"tool.track_select_backward", "Tools", "Track Select Backward Tool", "Shift+A", "Shift+A"},
        {"tool.hand", "Tools", "Hand Tool", "H", "H"},
        {"tool.zoom", "Tools", "Zoom Tool", "Z", "Z"},
        {"view.snap", "Tools", "Snap in Timeline", "S", "S"},
        {"view.linked_selection", "Tools", "Linked Selection", "", ""},

        {"marker.add", "Markers", "Add Marker", "M", "M"},
        {"marker.next", "Markers", "Go to Next Marker", "Shift+M", "Shift+M"},
        {"marker.previous", "Markers", "Go to Previous Marker", "Ctrl+Shift+M", "Ctrl+Shift+M"},
        {"marker.clear", "Markers", "Clear All Markers", "Ctrl+Alt+Shift+M", "Ctrl+Alt+Shift+M"},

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
    QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, appSettingsOrg(), appSettingsApp());
    settings.beginGroup("Shortcuts");
    for (auto& def : definitions) {
        def.currentKey = settings.value(def.id, def.defaultKey).toString();
    }
    settings.endGroup();

    // Older profiles used C for Split before Razor existed. Qt dispatches
    // neither action on collision. Never displace a third shortcut or write
    // preferences during startup, even if both Cs were saved explicitly.
    const QKeySequence c(Qt::Key_C);
    if (getShortcut("edit.cut_clip") == c && getShortcut("tool.razor") == c) {
        const QKeySequence fallback(definitions[idToIndex.value("edit.cut_clip")].defaultKey);
        const bool taken = std::any_of(definitions.begin(), definitions.end(), [&](const auto& def) {
            return getShortcut(def.id) == fallback;
        });
        setShortcut("tool.razor", taken ? QKeySequence() : fallback);
    }
    emit shortcutsChanged();
}

void ShortcutManager::saveToSettings() {
    QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, appSettingsOrg(), appSettingsApp());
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
