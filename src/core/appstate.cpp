#include "appstate.h"

#include <utility>

namespace {
constexpr int MAX_UNDO_STATES = 50;

QString displayName(const QString& name) {
    return name.isEmpty() ? QStringLiteral("Edit") : name;
}
}

void AppState::pushUndoState(const QString& label) {
    undoStack.push_back(Project::instance());
    undoNames.push_back(label);
    while (undoStack.size() > MAX_UNDO_STATES) {
        undoStack.pop_front();
        undoNames.removeFirst();
        trimmed = true;
    }
    redoStack.clear();
    redoNames.clear();
    emit stepRecorded();
    emit stateChanged();
    emit historyChanged();
}

void AppState::nameLastStep(const QString& label) {
    if (undoNames.isEmpty() || !undoNames.last().isEmpty() || label.trimmed().isEmpty()) return;
    undoNames.last() = label.trimmed();
    emit historyChanged();
}

bool AppState::undo() {
    if (undoStack.empty()) return false;
    redoStack.push_back(std::move(Project::instance()));
    redoNames.push_back(undoNames.takeLast());
    while (redoStack.size() > MAX_UNDO_STATES) {
        redoStack.pop_front();
        redoNames.removeFirst();
    }
    Project::instance() = std::move(undoStack.back());
    undoStack.pop_back();
    emit stateRestored();
    emit stateChanged();
    emit historyChanged();
    return true;
}

bool AppState::redo() {
    if (redoStack.empty()) return false;
    undoStack.push_back(std::move(Project::instance()));
    undoNames.push_back(redoNames.takeLast());
    while (undoStack.size() > MAX_UNDO_STATES) {
        undoStack.pop_front();
        undoNames.removeFirst();
        trimmed = true;
    }
    Project::instance() = std::move(redoStack.back());
    redoStack.pop_back();
    emit stateRestored();
    emit stateChanged();
    emit historyChanged();
    return true;
}

void AppState::clear() {
    clearHistory();
    playhead = 0.0;
    playing = false;
    emit stateChanged();
}

void AppState::clearHistory() {
    undoStack.clear();
    redoStack.clear();
    undoNames.clear();
    redoNames.clear();
    trimmed = false;
    emit historyChanged();
}

QStringList AppState::undoStepNames() const {
    QStringList names;
    for (const QString& name : undoNames) names << displayName(name);
    return names;
}

QStringList AppState::redoStepNames() const {
    QStringList names;
    for (auto it = redoNames.crbegin(); it != redoNames.crend(); ++it) names << displayName(*it);
    return names;
}
