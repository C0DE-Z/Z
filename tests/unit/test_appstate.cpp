#include "core/appstate.h"
#include "core/project.h"
#include <cassert>
#include <iostream>

void testUndoRedoStackBounds() {
    auto& state = AppState::instance();
    state.clear();
    assert(state.undoStackSize() == 0);

    // Push 60 states
    for (int i = 0; i < 60; ++i) {
        TimelineTrack t;
        t.id = i + 1;
        t.name = "Track " + std::to_string(i + 1);
        Project::instance().getTracks().push_back(t);
        state.pushUndoState();
    }

    // Must be capped at max 50
    assert(state.undoStackSize() <= 50);

    // Test undo
    bool undoOk = state.undo();
    assert(undoOk);

    // Test redo
    bool redoOk = state.redo();
    assert(redoOk);

    state.clear();
    std::cout << "[PASS] testUndoRedoStackBounds\n";
}

void testStateChangeNotifications() {
    auto& state = AppState::instance();
    auto& project = Project::instance();
    state.clear();
    project.clear();

    int notifications = 0;
    const auto connection = QObject::connect(&state, &AppState::stateChanged, &state, [&notifications] {
        ++notifications;
    });

    state.pushUndoState();
    TimelineTrack track;
    track.id = 1;
    project.getTracks().push_back(track);
    state.notifyStateChanged();
    assert(notifications == 2);

    assert(state.undo());
    assert(notifications == 3);
    assert(state.redo());
    assert(notifications == 4);
    state.clear();
    assert(notifications == 5);

    QObject::disconnect(connection);
    project.clear();
    std::cout << "[PASS] testStateChangeNotifications\n";
}

void testLinkedSplitUndoRedo() {
    auto& state = AppState::instance();
    auto& proj = Project::instance();
    state.clear();
    proj.clear();

    TimelineTrack video; video.id = 1; video.type = TimelineTrackType::Video;
    TimelineTrack audio; audio.id = 2; audio.type = TimelineTrackType::Audio;
    ProjectClip v; v.id = "m"; v.mediaId = "m"; v.linkId = "m_link";
    v.sourceStart = 0.0; v.sourceDuration = 10.0; v.timelineStart = 0.0;
    ProjectClip a = v; a.id = "m_audio";
    video.clips.push_back(v);
    audio.clips.push_back(a);
    proj.getTracks() = { video, audio };

    state.pushUndoState();
    assert(splitLinkedClips(proj.getTracks(), "m", 4.0));
    assert(proj.getTracks()[0].clips.size() == 2 && proj.getTracks()[1].clips.size() == 2);

    assert(state.undo());
    assert(proj.getTracks()[0].clips.size() == 1 && proj.getTracks()[1].clips.size() == 1);
    assert(proj.getTracks()[0].clips[0].linkId == "m_link");
    assert(proj.getTracks()[1].clips[0].linkId == "m_link");
    assert(proj.getTracks()[1].clips[0].sourceDuration == 10.0);

    assert(state.redo());
    assert(proj.getTracks()[0].clips.size() == 2 && proj.getTracks()[1].clips.size() == 2);
    assert(proj.getTracks()[0].clips[1].linkId == proj.getTracks()[1].clips[1].linkId);
    assert(proj.getTracks()[0].clips[1].linkId != "m_link");

    state.clear();
    proj.clear();
    std::cout << "[PASS] testLinkedSplitUndoRedo\n";
}

// History panel: every step keeps the name of its edit through undo and redo.
void testNamedSteps() {
    auto& state = AppState::instance();
    auto& proj = Project::instance();
    state.clear();
    proj.clear();
    state.pushUndoState("Ripple Delete");
    TimelineTrack track;
    track.id = 1;
    proj.getTracks().push_back(track);
    state.pushUndoState();
    assert(!state.lastStepNamed());
    state.nameLastStep("Add track");
    state.nameLastStep("ignored: the step already has a name");
    assert(state.lastStepNamed());
    assert((state.undoStepNames() == QStringList{"Ripple Delete", "Add track"}));
    assert(state.redoStepNames().isEmpty());

    assert(state.undo());
    assert((state.undoStepNames() == QStringList{"Ripple Delete"}));
    assert((state.redoStepNames() == QStringList{"Add track"}));
    assert(state.undo());
    assert((state.redoStepNames() == QStringList{"Ripple Delete", "Add track"})); // next redo first
    assert(state.redo());
    assert((state.undoStepNames() == QStringList{"Ripple Delete"}));

    state.pushUndoState(); // a new edit drops the redo steps
    assert(state.redoStepNames().isEmpty());
    assert((state.undoStepNames() == QStringList{"Ripple Delete", "Edit"}));

    state.clearHistory();
    assert(state.undoStackSize() == 0 && state.redoStackSize() == 0 && !state.historyTrimmed());
    for (int i = 0; i < 55; ++i) state.pushUndoState(QString("Step %1").arg(i));
    assert(state.historyTrimmed() && state.undoStepNames().size() == 50 && state.undoStepNames().first() == "Step 5");
    state.clear();
    proj.clear();
    std::cout << "[PASS] testNamedSteps\n";
}

int main() {
    std::cout << "=== Running AppState Unit Tests ===\n";
    testUndoRedoStackBounds();
    testStateChangeNotifications();
    testLinkedSplitUndoRedo();
    testNamedSteps();
    std::cout << "=== All AppState Tests Passed ===\n";
    return 0;
}
