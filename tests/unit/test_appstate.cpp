#include "core/appstate.h"
#include "core/project.h"
#include "test_checks.h"
#include <iostream>

void testUndoRedoStackBounds() {
    auto& state = AppState::instance();
    state.clear();
    Z_REQUIRE(state.undoStackSize() == 0);

    for (int i = 0; i < 60; ++i) {
        TimelineTrack t;
        t.id = i + 1;
        t.name = "Track " + std::to_string(i + 1);
        Project::instance().getTracks().push_back(t);
        state.pushUndoState();
    }

    Z_REQUIRE(state.undoStackSize() <= 50);

    bool undoOk = state.undo();
    Z_REQUIRE(undoOk);

    bool redoOk = state.redo();
    Z_REQUIRE(redoOk);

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
    Z_REQUIRE(notifications == 2);

    Z_REQUIRE(state.undo());
    Z_REQUIRE(notifications == 3);
    Z_REQUIRE(state.redo());
    Z_REQUIRE(notifications == 4);
    state.clear();
    Z_REQUIRE(notifications == 5);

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
    Z_REQUIRE(splitLinkedClips(proj.getTracks(), "m", 4.0));
    Z_REQUIRE(proj.getTracks()[0].clips.size() == 2 && proj.getTracks()[1].clips.size() == 2);

    Z_REQUIRE(state.undo());
    Z_REQUIRE(proj.getTracks()[0].clips.size() == 1 && proj.getTracks()[1].clips.size() == 1);
    Z_REQUIRE(proj.getTracks()[0].clips[0].linkId == "m_link");
    Z_REQUIRE(proj.getTracks()[1].clips[0].linkId == "m_link");
    Z_REQUIRE(proj.getTracks()[1].clips[0].sourceDuration == 10.0);

    Z_REQUIRE(state.redo());
    Z_REQUIRE(proj.getTracks()[0].clips.size() == 2 && proj.getTracks()[1].clips.size() == 2);
    Z_REQUIRE(proj.getTracks()[0].clips[1].linkId == proj.getTracks()[1].clips[1].linkId);
    Z_REQUIRE(proj.getTracks()[0].clips[1].linkId != "m_link");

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
    Z_REQUIRE(!state.lastStepNamed());
    state.nameLastStep("Add track");
    state.nameLastStep("ignored: the step already has a name");
    Z_REQUIRE(state.lastStepNamed());
    Z_REQUIRE((state.undoStepNames() == QStringList{"Ripple Delete", "Add track"}));
    Z_REQUIRE(state.redoStepNames().isEmpty());

    Z_REQUIRE(state.undo());
    Z_REQUIRE((state.undoStepNames() == QStringList{"Ripple Delete"}));
    Z_REQUIRE((state.redoStepNames() == QStringList{"Add track"}));
    Z_REQUIRE(state.undo());
    Z_REQUIRE((state.redoStepNames() == QStringList{"Ripple Delete", "Add track"})); // next redo first
    Z_REQUIRE(state.redo());
    Z_REQUIRE((state.undoStepNames() == QStringList{"Ripple Delete"}));

    state.pushUndoState(); // a new edit drops the redo steps
    Z_REQUIRE(state.redoStepNames().isEmpty());
    Z_REQUIRE((state.undoStepNames() == QStringList{"Ripple Delete", "Edit"}));

    state.clearHistory();
    Z_REQUIRE(state.undoStackSize() == 0 && state.redoStackSize() == 0 && !state.historyTrimmed());
    for (int i = 0; i < 55; ++i) state.pushUndoState(QString("Step %1").arg(i));
    Z_REQUIRE(state.historyTrimmed() && state.undoStepNames().size() == 50 && state.undoStepNames().first() == "Step 5");
    state.clear();
    proj.clear();
    std::cout << "[PASS] testNamedSteps\n";
}

void testSnapshotIsolation() {
    auto& state = AppState::instance();
    auto& project = Project::instance();
    state.clear();
    project.clear();
    auto& tracks = project.getTracks();
    auto& track = tracks.emplace_back();
    track.id = 12;
    track.targeted = true;
    auto& clip = track.clips.emplace_back();
    clip.id = "front";
    clip.timelineStart = 10;
    clip.sourceStart = 3;
    clip.sourceDuration = 4;
    clip.effects.emplace_back().instanceId = "thermal";
    clip.masks.emplace_back().id = "cutout";
    clip.detectionScan["track"] = 18;
    project.sequence().fps = 30000.0 / 1001;
    const auto before = project.toJson();
    state.pushUndoState("Move");
    clip.timelineStart = 300;
    clip.effects[0].enabled = false;
    clip.masks[0].feather = 25;
    clip.detectionScan["track"] = 19;
    const auto after = project.toJson();
    state.pushUndoState("Delete");
    track.clips.clear();
    for (int cycle = 0; cycle < 3; ++cycle) {
        Z_REQUIRE(state.undo() && project.toJson() == after);
        Z_REQUIRE(tracks[0].clips[0].detectionScan.value("track") == 19);
        Z_REQUIRE(state.undo() && project.toJson() == before);
        Z_REQUIRE(tracks[0].clips[0].detectionScan.value("track") == 18);
        Z_REQUIRE(state.redo() && project.toJson() == after);
        Z_REQUIRE(state.redo() && tracks[0].clips.empty());
    }
    state.clear();
    project.clear();
    std::cout << "[PASS] testSnapshotIsolation\n";
}

int main() {
    std::cout << "=== Running AppState Unit Tests ===\n";
    testUndoRedoStackBounds();
    testStateChangeNotifications();
    testLinkedSplitUndoRedo();
    testSnapshotIsolation();
    testNamedSteps();
    std::cout << "=== All AppState Tests Passed ===\n";
    return 0;
}
