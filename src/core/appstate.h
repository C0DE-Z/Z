#ifndef APPSTATE_H
#define APPSTATE_H

#include <QObject>
#include <QList>
#include <QJsonObject>
#include <QStringList>
#include "project.h"

// Undo history: snapshots of the whole project, each with the name of the
// edit that followed it (Premiere's History panel lists these names).
class AppState : public QObject {
    Q_OBJECT

public:
    static AppState& instance() {
        static AppState inst;
        return inst;
    }

    // Records the project as it is before an edit. `label` names the edit;
    // when it is only known afterwards, nameLastStep() sets it.
    void pushUndoState(const QString& label = QString());
    // Names the newest step if it has no name yet.
    void nameLastStep(const QString& label);
    bool lastStepNamed() const { return !undoNames.isEmpty() && !undoNames.last().isEmpty(); }
    void notifyStateChanged() { emit stateChanged(); }
    bool undo();
    bool redo();
    void clear();
    // Forgets the undo and redo history, keeping the project as it is.
    void clearHistory();
    int undoStackSize() const { return static_cast<int>(undoStack.size()); }
    int redoStackSize() const { return static_cast<int>(redoStack.size()); }
    // Names of the edits undo would revert, oldest first, and of the edits
    // redo would re-apply, next one first. Unnamed steps are "Edit".
    QStringList undoStepNames() const;
    QStringList redoStepNames() const;
    // True when older steps were dropped (the history keeps the last 50).
    bool historyTrimmed() const { return trimmed; }

    double currentPlayhead() const { return playhead; }
    void setPlayhead(double time) { playhead = time; }

    bool isPlaying() const { return playing; }
    void setPlaying(bool p) { playing = p; }

signals:
    void stateRestored(); // emitted after undo/redo
    void stateChanged();
    // The list of steps or their names changed.
    void historyChanged();
    // pushUndoState recorded a new step (not undo or redo).
    void stepRecorded();

private:
    AppState() = default;

    QList<QJsonObject> undoStack;
    QList<QJsonObject> redoStack;
    QStringList undoNames; // parallel to undoStack: the edit after each state
    QStringList redoNames; // parallel to redoStack
    bool trimmed = false;

    double playhead = 0.0;
    bool playing = false;
};

#endif // APPSTATE_H
