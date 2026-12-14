#include "core/project.h"
#include "engine/pluginmanager.h"
#include <cassert>
#include <cmath>
#include <iostream>
#include <QFile>
#include <QDir>
#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

void testProjectSaveFailure() {
    QTemporaryDir tempDir;
    assert(tempDir.isValid());
    const QString path = tempDir.filePath("missing/project.json");
    assert(!Project::instance().save(path.toStdString()));
    std::cout << "[PASS] testProjectSaveFailure\n";
}

void testDefaultPluginsPreserveEdits() {
    QTemporaryDir tempDir;
    assert(tempDir.isValid());
    auto& pm = PluginManager::instance();
    pm.createDefaultPlugins(tempDir.path().toStdString());

    // Transitions are no longer generated (they ship in plugins/Transitions);
    // use any generated default shader.
    QString generated;
    QDirIterator it(tempDir.path(), {"*.frag"}, QDir::Files, QDirIterator::Subdirectories);
    if (it.hasNext()) generated = it.next();
    assert(!generated.isEmpty());
    assert(!generated.contains("/Transitions/"));
    QFile plugin(generated);
    bool opened = plugin.open(QIODevice::WriteOnly | QIODevice::Truncate);
    assert(opened);
    plugin.write("// customized shader\n");
    plugin.close();

    pm.createDefaultPlugins(tempDir.path().toStdString());
    opened = plugin.open(QIODevice::ReadOnly);
    assert(opened);
    assert(plugin.readAll() == QByteArray("// customized shader\n"));
    std::cout << "[PASS] testDefaultPluginsPreserveEdits\n";
}

void testProjectSerialization() {
    auto& proj = Project::instance();
    proj.clear();

    TimelineTrack t1;
    t1.id = 1;
    t1.name = "Video 1";

    ProjectClip c1;
    c1.id = "clip_01";
    c1.mediaId = "source_01";
    c1.name = "Intro";
    c1.datamoshProxyPath = "C:/cache/intro_datamosh.mp4";
    c1.timelineStart = 0.0;
    c1.sourceDuration = 15.0;
    AppliedEffect effect;
    effect.instanceId = "effect_pixel_sorter_1";
    effect.pluginId = "pixel_sorter";
    effect.startOffset = 3.5;
    c1.effects.push_back(effect);
    ClipMask mask;
    mask.id = "mask_person";
    mask.name = "Person outline";
    mask.shapeType = MaskShapeType::Bezier;
    mask.mode = MaskMode::Difference;
    mask.inverted = true;
    mask.feather = 12.0;
    mask.targetEffectIds.push_back(effect.instanceId);
    mask.posXCurve.insertKeyframe(1.0, 0.4);
    mask.points.push_back({0.2f, 0.3f, -0.02f, 0.0f, 0.03f, 0.01f});
    c1.masks.push_back(mask);
    t1.clips.push_back(c1);

    ProjectTransition tr;
    tr.id = "trans_01";
    tr.pluginId = "cross_dissolve";
    tr.cutTime = 5.0;
    tr.duration = 1.0;
    t1.transitions.push_back(tr);

    proj.getTracks().push_back(t1);

    const std::string tmpPath = "test_project_temp.json";
    bool saveOk = proj.save(tmpPath);
    assert(saveOk);

    // Clear and reload
    proj.clear();
    assert(proj.getTracks().empty());

    bool loadOk = proj.load(tmpPath);
    assert(loadOk);
    assert(proj.getTracks().size() == 1);
    assert(proj.getTracks()[0].clips.size() == 1);
    assert(proj.getTracks()[0].clips[0].id == "clip_01");
    assert(proj.getTracks()[0].clips[0].mediaId == "source_01");
    assert(proj.getTracks()[0].clips[0].datamoshProxyPath == "C:/cache/intro_datamosh.mp4");
    assert(proj.getTracks()[0].clips[0].effects[0].startOffset == 3.5);
    assert(proj.getTracks()[0].clips[0].effects[0].instanceId == "effect_pixel_sorter_1");
    assert(proj.getTracks()[0].clips[0].masks.size() == 1);
    assert(proj.getTracks()[0].clips[0].masks[0].id == "mask_person");
    assert(proj.getTracks()[0].clips[0].masks[0].shapeType == MaskShapeType::Bezier);
    assert(proj.getTracks()[0].clips[0].masks[0].mode == MaskMode::Difference);
    assert(proj.getTracks()[0].clips[0].masks[0].inverted);
    assert(proj.getTracks()[0].clips[0].masks[0].targetEffectIds[0] == "effect_pixel_sorter_1");
    assert(proj.getTracks()[0].clips[0].masks[0].posXCurve.evaluate(1.0) == 0.4);
    assert(proj.getTracks()[0].clips[0].masks[0].points[0].outHandleX == 0.03f);
    assert(proj.getTracks()[0].type == TimelineTrackType::Video);
    assert(proj.getTracks()[0].transitions.size() == 1);
    assert(proj.getTracks()[0].transitions[0].pluginId == "cross_dissolve");

    QFile::remove(QString::fromStdString(tmpPath));
    std::cout << "[PASS] testProjectSerialization\n";
}

void testAudioTrackAndLegacyCompatibility() {
    auto& proj = Project::instance();
    proj.clear();

    TimelineTrack audioTrack;
    audioTrack.id = 2;
    audioTrack.name = "Audio 1";
    audioTrack.type = TimelineTrackType::Audio;
    ProjectClip audioClip;
    audioClip.id = "clip_01_audio";
    audioClip.mediaId = "source_01";
    audioClip.sourceDuration = 5.0;
    audioTrack.clips.push_back(audioClip);
    proj.getTracks().push_back(audioTrack);

    const std::string typedPath = "test_project_audio_temp.json";
    assert(proj.save(typedPath));
    proj.clear();
    assert(proj.load(typedPath));
    assert(proj.getTracks().size() == 1);
    assert(proj.getTracks()[0].type == TimelineTrackType::Audio);
    assert(proj.getTracks()[0].clips[0].mediaId == "source_01");
    QFile::remove(QString::fromStdString(typedPath));

    QJsonObject legacyEffect;
    legacyEffect["pluginId"] = "gaussian_blur";
    QJsonObject legacyClip;
    legacyClip["id"] = "clip_old";
    legacyClip["name"] = "Legacy clip";
    legacyClip["effects"] = QJsonArray { legacyEffect, legacyEffect };
    QJsonObject legacyMask;
    legacyMask["id"] = "legacy_mask";
    legacyMask["targetEffectIds"] = QJsonArray { "gaussian_blur" };
    legacyClip["masks"] = QJsonArray { legacyMask };
    QJsonObject legacyTrack;
    legacyTrack["id"] = 1;
    legacyTrack["name"] = "Old Track";
    legacyTrack["clips"] = QJsonArray { legacyClip };
    legacyTrack["effects"] = QJsonArray();
    legacyTrack["transitions"] = QJsonArray();
    QJsonObject root;
    root["tracks"] = QJsonArray { legacyTrack };
    const std::string legacyPath = "test_project_legacy_temp.json";
    QFile legacyFile(QString::fromStdString(legacyPath));
    assert(legacyFile.open(QIODevice::WriteOnly));
    legacyFile.write(QJsonDocument(root).toJson());
    legacyFile.close();

    proj.clear();
    assert(proj.load(legacyPath));
    assert(proj.getTracks().size() == 1);
    assert(proj.getTracks()[0].type == TimelineTrackType::Video);
    const auto& loadedLegacyClip = proj.getTracks()[0].clips[0];
    assert(loadedLegacyClip.effects.size() == 2);
    assert(loadedLegacyClip.useClipEffects);
    assert(loadedLegacyClip.effects[0].instanceId == "clip_old_effect_0");
    assert(loadedLegacyClip.effects[1].instanceId == "clip_old_effect_1");
    assert(loadedLegacyClip.masks[0].targetEffectIds.size() == 2);
    assert(loadedLegacyClip.masks[0].targetEffectIds[0] == "clip_old_effect_0");
    assert(loadedLegacyClip.masks[0].targetEffectIds[1] == "clip_old_effect_1");
    QFile::remove(QString::fromStdString(legacyPath));
    std::cout << "[PASS] testAudioTrackAndLegacyCompatibility\n";
}

void testCutPrecisionMath() {
    // Test 30 FPS cutting: playhead pausing anywhere inside frame 60 [2.000s, 2.0333s)
    const double fps = 30.0;
    const double clipTimelineStart = 0.0;
    const double clipSourceStart = 0.0;
    const double clipSourceDuration = 10.0;

    auto simulateCut = [](double currentPlayhead, double timelineStart, double sourceStart, double sourceDuration, double fps) {
        const double relTime = std::max(0.0, currentPlayhead - timelineStart);
        const int totalFrames = std::max(2, static_cast<int>(std::round(sourceDuration * fps)));
        int cutFrame = static_cast<int>(std::floor((relTime + 1e-5) * fps));
        cutFrame = std::clamp(cutFrame, 1, totalFrames - 1);

        const double leftDuration = static_cast<double>(cutFrame) / fps;
        const double cutTime = timelineStart + leftDuration;
        const double rightDuration = sourceDuration - leftDuration;
        const double rightSourceStart = sourceStart + leftDuration;

        return std::make_tuple(cutFrame, cutTime, leftDuration, rightSourceStart, rightDuration);
    };

    // Paused at beginning of frame 60 (2.000s)
    {
        auto [frame, cutTime, leftDur, rightSrc, rightDur] = simulateCut(2.000, clipTimelineStart, clipSourceStart, clipSourceDuration, fps);
        assert(frame == 60);
        assert(std::abs(cutTime - 2.000) < 1e-5);
        assert(std::abs(leftDur - 2.000) < 1e-5);
        assert(std::abs(rightSrc - 2.000) < 1e-5);
        assert(std::abs(rightDur - 8.000) < 1e-5);
    }

    // Paused in the middle of frame 60 (2.015s) - must still cut exactly at frame 60 (2.000s) without advancing to frame 61!
    {
        auto [frame, cutTime, leftDur, rightSrc, rightDur] = simulateCut(2.015, clipTimelineStart, clipSourceStart, clipSourceDuration, fps);
        assert(frame == 60);
        assert(std::abs(cutTime - 2.000) < 1e-5);
        assert(std::abs(leftDur - 2.000) < 1e-5);
        assert(std::abs(rightSrc - 2.000) < 1e-5);
        assert(std::abs(rightDur - 8.000) < 1e-5);
    }

    // Paused near the end of frame 60 (2.030s) - must still cut exactly at frame 60 (2.000s)
    {
        auto [frame, cutTime, leftDur, rightSrc, rightDur] = simulateCut(2.030, clipTimelineStart, clipSourceStart, clipSourceDuration, fps);
        assert(frame == 60);
        assert(std::abs(cutTime - 2.000) < 1e-5);
        assert(std::abs(leftDur - 2.000) < 1e-5);
        assert(std::abs(rightSrc - 2.000) < 1e-5);
    }

    // Stepped forward to frame 61 (2.0334s) - now cuts at frame 61
    {
        auto [frame, cutTime, leftDur, rightSrc, rightDur] = simulateCut(2.0334, clipTimelineStart, clipSourceStart, clipSourceDuration, fps);
        assert(frame == 61);
        assert(std::abs(cutTime - (61.0 / 30.0)) < 1e-5);
        assert(std::abs(rightSrc - (61.0 / 30.0)) < 1e-5);
    }

    // Second cut on an already cut clip with sourceStart > 0
    {
        const double cut1RightSrc = 2.000;
        const double cut1TimelineStart = 2.000;
        const double cut1SourceDuration = 8.000;

        // Cut at 5.000s on timeline (frame 90 relative to source start 2.000s = 3.0s rel)
        auto [frame, cutTime, leftDur, rightSrc, rightDur] = simulateCut(5.000, cut1TimelineStart, cut1RightSrc, cut1SourceDuration, fps);
        assert(frame == 90);
        assert(std::abs(cutTime - 5.000) < 1e-5);
        assert(std::abs(leftDur - 3.000) < 1e-5);
        assert(std::abs(rightSrc - 5.000) < 1e-5);
        assert(std::abs(rightDur - 5.000) < 1e-5);
    }

    std::cout << "[PASS] testCutPrecisionMath\n";
}

void testAnalogShaderPlugins() {
    const std::string testDir = "test_analog_plugins";
    QDir(QString::fromStdString(testDir)).removeRecursively();

    auto& pm = PluginManager::instance();
    pm.createDefaultPlugins(testDir);
    pm.createDefaultPlugins("plugins");
    pm.scanPluginsDir(testDir);

    const std::vector<std::string> expectedPluginIds = {
        "fpv_osd",
        "fpv_analog_feed",
        "tape_dropout",
        "signal_loss",
        "analog_reception",
        "ntsc_composite",
        "rf_interference"
    };

    for (const auto& id : expectedPluginIds) {
        ShaderPlugin* plugin = pm.findPlugin(id);
        assert(plugin != nullptr && "Plugin must be found");
        assert(!plugin->name.empty() && "Plugin must have a display name");
        assert(plugin->category == "Analog & FPV" && "Plugin category must be Analog & FPV");
        assert(!plugin->parameters.empty() && "Plugin must expose parameters");
    }

    // Verify FPV OSD parameters
    ShaderPlugin* osd = pm.findPlugin("fpv_osd");
    assert(osd != nullptr);
    bool hasVolt = false, hasRssi = false, hasThrottle = false, hasHorizon = false;
    for (const auto& param : osd->parameters) {
        if (param.name == "batteryVoltage") hasVolt = true;
        if (param.name == "rssi") hasRssi = true;
        if (param.name == "throttle") hasThrottle = true;
        if (param.name == "horizonTilt") hasHorizon = true;
    }
    assert(hasVolt && hasRssi && hasThrottle && hasHorizon);

    // Verify FPV Analog Feed latency parameter
    ShaderPlugin* feed = pm.findPlugin("fpv_analog_feed");
    assert(feed != nullptr);
    bool hasLatency = false;
    for (const auto& param : feed->parameters) {
        if (param.name == "analogLatency") hasLatency = true;
    }
    assert(hasLatency);

    QDir(QString::fromStdString(testDir)).removeRecursively();
    std::cout << "[PASS] testAnalogShaderPlugins\n";
}

void testLinkedClipSplitAndPersistence() {
    auto& proj = Project::instance();
    proj.clear();

    TimelineTrack video; video.id = 1; video.type = TimelineTrackType::Video;
    TimelineTrack audio; audio.id = 2; audio.type = TimelineTrackType::Audio;
    ProjectClip v;
    v.id = "m"; v.mediaId = "m"; v.linkId = "m_link";
    v.sourceStart = 1.0; v.sourceDuration = 10.0; v.timelineStart = 5.0;
    ProjectClip a = v;
    a.id = "m_audio";
    // Audio component trimmed differently: same timeline span, different source offset.
    a.sourceStart = 3.0;
    ProjectClip other;
    other.id = "other"; other.sourceDuration = 10.0; other.timelineStart = 5.0;
    video.clips.push_back(v);
    audio.clips.push_back(a);
    audio.clips.push_back(other);
    std::vector<TimelineTrack> tracks = { video, audio };

    assert(!splitLinkedClips(tracks, "m", 5.0));
    assert(!splitLinkedClips(tracks, "missing", 8.0));
    assert(splitLinkedClips(tracks, "m_audio", 8.0));

    const auto& vc = tracks[0].clips;
    const auto& ac = tracks[1].clips;
    assert(vc.size() == 2 && ac.size() == 3);
    assert(vc[0].id == "m" && vc[1].id != "m");
    assert(vc[0].sourceDuration == 3.0 && vc[0].sourceStart == 1.0);
    assert(vc[1].timelineStart == 8.0 && vc[1].sourceStart == 4.0 && vc[1].sourceDuration == 7.0);
    // Audio (sorted by start, id): m_audio, m_audio_cut, other share/shift correctly.
    const ProjectClip* aLeft = nullptr; const ProjectClip* aRight = nullptr; const ProjectClip* unlinked = nullptr;
    for (const auto& c : ac) {
        if (c.id == "m_audio") aLeft = &c;
        else if (c.id == "other") unlinked = &c;
        else aRight = &c;
    }
    assert(aLeft && aRight && unlinked);
    assert(aLeft->sourceStart == 3.0 && aLeft->sourceDuration == 3.0);
    assert(aRight->timelineStart == 8.0 && aRight->sourceStart == 6.0 && aRight->sourceDuration == 7.0);
    assert(unlinked->sourceDuration == 10.0);

    // Left pair keeps the original link; right pair gets a distinct shared link.
    assert(vc[0].linkId == "m_link" && aLeft->linkId == "m_link");
    assert(!vc[1].linkId.empty() && vc[1].linkId != "m_link" && vc[1].linkId == aRight->linkId);
    assert(vc[1].id != aRight->id);

    // Persistence round trip, and legacy projects default to no link.
    proj.getTracks() = tracks;
    const QJsonObject json = proj.toJson();
    proj.clear();
    proj.fromJson(json);
    assert(proj.getTracks()[0].clips[0].linkId == "m_link");
    assert(proj.getTracks()[0].clips[1].linkId == vc[1].linkId);

    QJsonObject legacyClip; legacyClip["id"] = "old";
    QJsonObject legacyTrack; legacyTrack["id"] = 1; legacyTrack["clips"] = QJsonArray { legacyClip };
    QJsonObject root; root["tracks"] = QJsonArray { legacyTrack };
    proj.clear();
    proj.fromJson(root);
    assert(proj.getTracks()[0].clips[0].linkId.empty());

    proj.clear();
    std::cout << "[PASS] testLinkedClipSplitAndPersistence\n";
}

void testMaskAndTrackPersistence() {
    auto& proj = Project::instance();
    proj.clear();
    TimelineTrack track;
    track.id = 1;
    track.name = "V1";
    track.hidden = true;
    track.locked = true;
    ProjectClip clip;
    clip.id = "c1";
    clip.sourceStart = 0.0;
    clip.sourceDuration = 10.0;
    clip.timelineStart = 0.0;
    ClipMask mask;
    mask.id = "m1";
    mask.name = "Pen 1";
    mask.shapeType = MaskShapeType::Bezier;
    mask.mode = MaskMode::Difference;
    mask.closed = false;
    mask.points = MaskPath::ellipsePoints();
    auto moved = MaskPath::ellipsePoints();
    for (auto& p : moved) p.y += 0.1f;
    MaskPath::setKeyframe(mask.pathKeyframes, 1.0, mask.points);
    MaskPath::setKeyframe(mask.pathKeyframes, 3.0, moved, InterpolationMode::Bezier);
    mask.featherCurve.insertKeyframe(2.0, 12.0);
    mask.targetEffectIds = {"fx-1"};
    mask.excludeRegion = true;
    clip.masks.push_back(mask);
    track.clips.push_back(clip);
    proj.getTracks().push_back(track);

    const QJsonObject json = proj.toJson();
    proj.clear();
    proj.fromJson(json);
    const auto& loadedTrack = proj.getTracks().at(0);
    assert(loadedTrack.hidden && loadedTrack.locked);
    const ClipMask& loaded = loadedTrack.clips.at(0).masks.at(0);
    assert(loaded.shapeType == MaskShapeType::Bezier && loaded.mode == MaskMode::Difference && !loaded.closed);
    assert(loaded.points.size() == 4 && loaded.pathKeyframes.size() == 2);
    assert(loaded.pathKeyframes[1].mode == InterpolationMode::Bezier);
    assert(std::abs(loaded.pathKeyframes[1].points[0].y - moved[0].y) < 1e-6);
    assert(loaded.featherCurve.getKeyframes().size() == 1);
    assert(loaded.excludeRegion);

    // Old projects have no flags or path keys; corrupt enums fall back safely.
    QJsonObject legacyMask;
    legacyMask["id"] = "legacy";
    legacyMask["shapeType"] = 42;
    legacyMask["mode"] = -3;
    QJsonObject legacyClip;
    legacyClip["id"] = "old";
    legacyClip["masks"] = QJsonArray { legacyMask };
    QJsonObject legacyTrack;
    legacyTrack["id"] = 1;
    legacyTrack["clips"] = QJsonArray { legacyClip };
    QJsonObject root;
    root["tracks"] = QJsonArray { legacyTrack };
    proj.clear();
    proj.fromJson(root);
    const auto& legacy = proj.getTracks()[0];
    assert(!legacy.hidden && !legacy.locked);
    assert(legacy.clips[0].masks[0].shapeType == MaskShapeType::Polygon);
    assert(legacy.clips[0].masks[0].mode == MaskMode::Add);
    assert(legacy.clips[0].masks[0].pathKeyframes.empty());
    assert(!legacy.clips[0].masks[0].excludeRegion);
    proj.clear();
    std::cout << "[PASS] testMaskAndTrackPersistence\n";
}

void testCutRetimesMaskAnimation() {
    std::vector<TimelineTrack> tracks(1);
    tracks[0].id = 1;
    ProjectClip clip;
    clip.id = "clip";
    clip.sourceStart = 0.0;
    clip.sourceDuration = 10.0;
    clip.timelineStart = 2.0;
    ClipMask mask;
    mask.id = "mask";
    mask.shapeType = MaskShapeType::Polygon;
    mask.points = MaskPath::rectanglePoints();
    mask.posXCurve.insertKeyframe(0.0, 0.2);
    mask.posXCurve.insertKeyframe(10.0, 0.8);
    auto shifted = MaskPath::rectanglePoints();
    for (auto& p : shifted) p.x += 0.2f;
    MaskPath::setKeyframe(mask.pathKeyframes, 0.0, mask.points);
    MaskPath::setKeyframe(mask.pathKeyframes, 10.0, shifted);
    clip.masks.push_back(mask);
    tracks[0].clips.push_back(clip);

    const double timelineSample = 8.0; // clip-local 6.0
    const double expectedPos = tracks[0].clips[0].masks[0].posXCurve.evaluate(timelineSample - 2.0);
    const float expectedPathX = tracks[0].clips[0].masks[0].evalPoints(timelineSample - 2.0)[0].x;

    assert(splitLinkedClips(tracks, "clip", 5.0)); // clip-local cut at 3.0
    const ProjectClip& right = tracks[0].clips[1];
    assert(right.timelineStart == 5.0);
    const ClipMask& rightMask = right.masks[0];
    const double localOnRight = timelineSample - right.timelineStart;
    assert(std::abs(rightMask.posXCurve.evaluate(localOnRight) - expectedPos) < 1e-9);
    assert(std::abs(rightMask.evalPoints(localOnRight)[0].x - expectedPathX) < 1e-5);
    // The left half keeps its original timing.
    assert(std::abs(tracks[0].clips[0].masks[0].posXCurve.evaluate(1.0) - (0.2 + 0.06)) < 1e-9);
    std::cout << "[PASS] testCutRetimesMaskAnimation\n";
}

void testLayerEffectsAndMasksPersist() {
    auto& proj = Project::instance();
    proj.clear();
    TimelineTrack track;
    track.id = 3;
    track.name = "V1";
    AppliedEffect effect;
    effect.instanceId = "layer-fx";
    effect.pluginId = "some_effect";
    track.layerEffects.push_back(effect);
    ClipMask mask;
    mask.id = "layer-mask";
    mask.shapeType = MaskShapeType::Ellipse;
    mask.targetEffectIds = {"layer-fx"};
    mask.posXCurve.insertKeyframe(12.0, 0.3); // timeline time
    track.layerMasks.push_back(mask);
    proj.getTracks().push_back(track);

    const QJsonObject json = proj.toJson();
    proj.clear();
    proj.fromJson(json);
    const auto& loaded = proj.getTracks().at(0);
    assert(loaded.layerEffects.size() == 1 && loaded.layerEffects[0].instanceId == "layer-fx");
    assert(loaded.layerMasks.size() == 1 && loaded.layerMasks[0].targetEffectIds.front() == "layer-fx");
    assert(loaded.layerMasks[0].posXCurve.getKeyframes().front().time == 12.0);
    assert(loaded.effects.empty()); // legacy template list stays separate

    // Projects without layer data load with empty layers.
    QJsonObject legacyTrack;
    legacyTrack["id"] = 1;
    QJsonObject root;
    root["tracks"] = QJsonArray { legacyTrack };
    proj.clear();
    proj.fromJson(root);
    assert(proj.getTracks()[0].layerEffects.empty() && proj.getTracks()[0].layerMasks.empty());
    proj.clear();
    std::cout << "[PASS] testLayerEffectsAndMasksPersist\n";
}

void testRetiredDatamoshTransitionMigrates() {
    QJsonObject transition{{"id", "t1"}, {"pluginId", "datamosh_transition"}, {"leftClipId", "a"}, {"rightClipId", "b"},
                           {"duration", 1.5}, {"cutTime", 4.0},
                           {"parameters", QJsonArray{QJsonObject{{"name", "progress"}, {"value", 0.5}}}}};
    QJsonObject track{{"id", 1}, {"name", "V1"}, {"type", "video"}, {"clips", QJsonArray{}}, {"transitions", QJsonArray{transition}}};
    Project::instance().fromJson(QJsonObject{{"tracks", QJsonArray{track}}});
    const auto& t = Project::instance().getTracks().at(0).transitions.at(0);
    assert(t.pluginId == "datamosh_melt");
    assert(t.parameters.empty()); // old shader parameters don't apply to the codec transition
    assert(std::abs(t.duration - 1.5) < 1e-9);
    Project::instance().clear();
    std::cout << "[PASS] testRetiredDatamoshTransitionMigrates\n";
}

int main() {
    std::cout << "=== Running Project Serialization and Cut Precision Unit Tests ===\n";
    testProjectSaveFailure();
    testRetiredDatamoshTransitionMigrates();
    testDefaultPluginsPreserveEdits();
    testProjectSerialization();
    testAudioTrackAndLegacyCompatibility();
    testCutPrecisionMath();
    testLinkedClipSplitAndPersistence();
    testAnalogShaderPlugins();
    testMaskAndTrackPersistence();
    testCutRetimesMaskAnimation();
    testLayerEffectsAndMasksPersist();
    std::cout << "=== All Project Tests Passed ===\n";
    return 0;
}
