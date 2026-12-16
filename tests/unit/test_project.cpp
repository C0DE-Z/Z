#include "core/project.h"
#include "core/effectmasks.h"
#include "core/labels.h"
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
    mask.posXCurve.insertKeyframe(1.0, 0.4);
    mask.points.push_back({0.2f, 0.3f, -0.02f, 0.0f, 0.03f, 0.01f});
    c1.masks.push_back(mask);
    // The effect runs outside the person; it also references the clip's
    // tracked-subject mask.
    c1.effects.front().maskRefs = {{"mask_person", true}, {"@tracked", false}};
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
    const auto& loadedRefs = proj.getTracks()[0].clips[0].effects[0].maskRefs;
    assert(loadedRefs.size() == 2);
    assert(loadedRefs[0].maskId == "mask_person" && loadedRefs[0].outside);
    assert(loadedRefs[1].maskId == "@tracked" && !loadedRefs[1].outside);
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
    // A legacy plugin-id target becomes a reference on every matching instance.
    for (const auto& effect : loadedLegacyClip.effects) {
        assert(effect.maskRefs.size() == 1 && effect.maskRefs[0].maskId == "legacy_mask" && !effect.maskRefs[0].outside);
    }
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

void testEffectMaskReferences() {
    using namespace EffectMasks;
    ClipMask a;
    a.id = "a";
    ClipMask b;
    b.id = "b";
    b.excludeRegion = true; // "effects off" by default
    ClipMask cut;
    cut.id = "cut";
    cut.maskSourceClip = true;
    const std::vector<ClipMask> masks = {a, b, cut};

    // Without effects, a new effect starts with every effect mask (never a
    // clip cut-out), each with its default.
    std::vector<AppliedEffect> effects;
    auto refs = inheritedRefs(effects, masks);
    assert(refs.size() == 2 && refs[0] == (EffectMaskRef{"a", false}) && refs[1] == (EffectMaskRef{"b", true}));

    // New masks limit every effect; usage and "All effects" follow.
    effects.resize(2);
    effects[0].instanceId = "fx1";
    effects[1].instanceId = "fx2";
    useInAll(effects, a);
    assert(usedByAll(effects, "a") && usage(effects, "a") == Usage::Inside);
    useInAll(effects, cut);
    assert(usage(effects, "cut") == Usage::None);
    setRef(effects[1], "a", true, true);
    assert(usage(effects, "a") == Usage::Mixed);
    // Inherit only what every effect uses; mixed polarity falls back to the default.
    refs = inheritedRefs(effects, masks);
    assert(refs.size() == 1 && refs[0] == (EffectMaskRef{"a", false}));
    setPolarity(effects, "a", true);
    assert(usage(effects, "a") == Usage::Outside);
    assert(inheritedRefs(effects, masks) == (std::vector<EffectMaskRef>{{"a", true}}));

    // Only enabled effect masks that exist are active, in mask order.
    setRef(effects[0], "b", true, false);
    setRef(effects[0], "missing", true, false);
    std::vector<ClipMask> offB = masks;
    offB[1].enabled = false;
    assert(activeRefs(effects[0], masks).size() == 2 && activeRefs(effects[0], offB).size() == 1);

    // Duplicate, rename and remove keep the references consistent.
    copyMask(effects, "a", "a2");
    assert(findRef(effects[0], "a2") && findRef(effects[0], "a2")->outside);
    renameMasks(effects, {{"a", "a_dup"}});
    assert(!findRef(effects[0], "a") && findRef(effects[0], "a_dup"));
    removeMask(effects, "a_dup");
    assert(usage(effects, "a_dup") == Usage::None);

    // The tracked-subject reference: inherited when every shader effect has
    // it, or, without effects, when the clip's subject mask is on.
    std::vector<const AppliedEffect*> none;
    bool outside = true;
    assert(inherits(none, kTrackedSubjects, true, false, &outside) && !outside);
    assert(!inherits(none, kTrackedSubjects, false, false, &outside));
    AppliedEffect tracked;
    setRef(tracked, kTrackedSubjects, true, true);
    AppliedEffect plain;
    assert(inherits({&tracked}, kTrackedSubjects, false, false, &outside) && outside);
    assert(!inherits({&tracked, &plain}, kTrackedSubjects, true, false, &outside));

    // Legacy targets: empty = every effect; ids match instances or plugins.
    std::vector<AppliedEffect> legacy(3);
    legacy[0].instanceId = "i0";
    legacy[0].pluginId = "blur";
    legacy[1].instanceId = "i1";
    legacy[1].pluginId = "glow";
    legacy[2].instanceId = "i2";
    legacy[2].pluginId = "blur";
    migrateLegacyTargets(legacy, b, {});
    assert(findRef(legacy[0], "b") && findRef(legacy[1], "b") && findRef(legacy[2], "b")->outside);
    migrateLegacyTargets(legacy, a, {"blur", "i1"});
    assert(findRef(legacy[0], "a") && findRef(legacy[1], "a") && findRef(legacy[2], "a"));
    migrateLegacyTargets(legacy, a, {"none"});
    migrateLegacyTargets(legacy, cut, {});
    assert(!findRef(legacy[0], "cut"));
    std::cout << "[PASS] testEffectMaskReferences\n";
}

void testLegacyTrackedSubjectMaskMigrates() {
    // Before references, a clip's tracked-subject mask limited every effect
    // whenever it was on. Old files keep that; new files keep what is saved.
    auto& proj = Project::instance();
    QJsonObject effect;
    effect["pluginId"] = "gaussian_blur";
    QJsonObject clip;
    clip["id"] = "scanned";
    clip["effects"] = QJsonArray{effect};
    clip["detectionScan"] = QJsonObject{{"effectMask", QJsonObject{{"enabled", true}}}};
    QJsonObject track;
    track["id"] = 1;
    track["clips"] = QJsonArray{clip};
    QJsonObject root;
    root["tracks"] = QJsonArray{track};
    proj.clear();
    proj.fromJson(root);
    const auto& migrated = proj.getTracks()[0].clips[0].effects[0];
    assert(EffectMasks::findRef(migrated, EffectMasks::kTrackedSubjects));

    proj.getTracks()[0].clips[0].effects[0].maskRefs.clear();
    const QJsonObject saved = proj.toJson();
    assert(saved.value("maskReferences").toInt() == 1);
    proj.clear();
    proj.fromJson(saved);
    assert(proj.getTracks()[0].clips[0].effects[0].maskRefs.empty());
    proj.clear();
    std::cout << "[PASS] testLegacyTrackedSubjectMaskMigrates\n";
}

void testNamesColorsAndMarkers() {
    // Label colours: normalised hex, Premiere's names, cycling mask colours.
    assert(Labels::normalized("#a690e0") == "#A690E0");
    assert(Labels::normalized("a690e0") == "#A690E0");
    assert(Labels::normalized("#12345").empty() && Labels::normalized("#GG0000").empty() && Labels::normalized("").empty());
    assert(Labels::nameFor("#a690e0") == "Violet" && Labels::nameFor("#123456").empty());
    assert(Labels::kPalette.size() == 16);
    std::vector<std::string> used;
    const auto isUsed = [&used](const std::string& hex) { return std::find(used.begin(), used.end(), hex) != used.end(); };
    const std::string first = Labels::nextMaskColor(0, isUsed);
    used.push_back(first);
    const std::string second = Labels::nextMaskColor(1, isUsed);
    assert(first == Labels::kMaskCycle[0] && second != first);
    used = {Labels::kMaskCycle[1]};
    assert(Labels::nextMaskColor(1, isUsed) == Labels::kMaskCycle[2]); // skips a colour already in use

    auto& proj = Project::instance();
    proj.clear();
    TimelineTrack track;
    track.id = 1;
    track.name = "Interview";
    track.color = "#29D698";
    ProjectClip clip;
    clip.id = "c1";
    clip.name = "Take 3";
    clip.label = "#F76FA4";
    clip.sourceDuration = 4.0;
    AppliedEffect effect;
    effect.instanceId = "fx";
    effect.pluginId = "solarize";
    effect.name = "Glow pass";
    clip.effects.push_back(effect);
    ClipMask mask;
    mask.id = "m1";
    mask.name = "Face";
    mask.color = "#E2E264";
    clip.masks.push_back(mask);
    track.clips.push_back(clip);
    proj.getTracks().push_back(track);
    proj.getMarkers() = {
        {"mk2", 3.5, "Chorus", "", "#EDA63B", 2.0},
        {"mk1", 1.25, "Intro", "Start the cold open here", ""},
    };
    proj.sortMarkers();
    assert(proj.getMarkers().front().id == "mk1");

    const QJsonObject json = proj.toJson();
    proj.clear();
    assert(proj.getMarkers().empty());
    proj.fromJson(json);
    const auto& loadedTrack = proj.getTracks().at(0);
    assert(loadedTrack.name == "Interview" && loadedTrack.color == "#29D698");
    const auto& loadedClip = loadedTrack.clips.at(0);
    assert(loadedClip.label == "#F76FA4" && loadedClip.name == "Take 3");
    assert(loadedClip.effects.at(0).name == "Glow pass");
    assert(loadedClip.masks.at(0).color == "#E2E264" && loadedClip.masks.at(0).name == "Face");
    const auto& markers = proj.getMarkers();
    assert(markers.size() == 2);
    assert(markers[0].id == "mk1" && markers[0].time == 1.25 && markers[0].name == "Intro" &&
           markers[0].comment == "Start the cold open here" && markers[0].color.empty());
    assert(markers[1].id == "mk2" && markers[1].color == "#EDA63B" && markers[1].comment.empty());
    // A range marker keeps its duration; a point marker writes none.
    assert(markers[1].duration == 2.0 && markers[0].duration == 0.0);
    for (const QJsonValue& value : json.value("markers").toArray()) {
        const QJsonObject markerObj = value.toObject();
        assert(markerObj.contains("duration") == (markerObj.value("id").toString() == "mk2"));
    }

    // Unset values stay out of the file; bad colours load as the default.
    QJsonObject root = json;
    QJsonArray tracks = root.value("tracks").toArray();
    QJsonObject trackObj = tracks[0].toObject();
    assert(trackObj.value("color").toString() == "#29D698");
    trackObj["color"] = "not a colour";
    tracks[0] = trackObj;
    root["tracks"] = tracks;
    root["markers"] = QJsonArray{QJsonObject{{"time", -4.0}}};
    proj.clear();
    proj.fromJson(root);
    assert(proj.getTracks().at(0).color.empty());
    assert(proj.getMarkers().size() == 1 && proj.getMarkers()[0].time == 0.0 && !proj.getMarkers()[0].id.empty());
    proj.clear();
    std::cout << "[PASS] testNamesColorsAndMarkers\n";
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
    mask.posXCurve.insertKeyframe(12.0, 0.3); // timeline time
    track.layerMasks.push_back(mask);
    track.layerEffects.front().maskRefs = {{"layer-mask", false}};
    proj.getTracks().push_back(track);

    const QJsonObject json = proj.toJson();
    proj.clear();
    proj.fromJson(json);
    const auto& loaded = proj.getTracks().at(0);
    assert(loaded.layerEffects.size() == 1 && loaded.layerEffects[0].instanceId == "layer-fx");
    assert(loaded.layerMasks.size() == 1 && loaded.layerMasks[0].id == "layer-mask");
    assert(loaded.layerEffects[0].maskRefs.size() == 1 && loaded.layerEffects[0].maskRefs[0].maskId == "layer-mask");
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

void testClipTransformModel() {
    ClipTransform t;
    assert(t.isDefault() && t.toJson().isEmpty() && t.sample(0.0).isIdentity());
    t.values[ClipTransform::Scale] = 50.0;
    t.values[ClipTransform::Rotation] = 30.0;
    t.blend = BlendMode::Screen;
    t.setAnimated(ClipTransform::Opacity, true, 0.0); // key at 0 s, 100%
    t.curves[ClipTransform::Opacity].insertKeyframe(2.0, 0.0);
    const ClipTransform::Sample s = t.sample(1.0);
    assert(std::abs(s.opacity - 0.5) < 1e-6 && std::abs(s.scaleX - 0.5) < 1e-9 && std::abs(s.scaleY - 0.5) < 1e-9);
    assert(s.blend == BlendMode::Screen && std::abs(s.rotation - 30.0) < 1e-9 && !s.isIdentity());
    // Non-uniform scale uses Scale Width for x.
    t.uniformScale = false;
    t.values[ClipTransform::ScaleWidth] = 200.0;
    assert(std::abs(t.sample(0.0).scaleX - 2.0) < 1e-9 && std::abs(t.sample(0.0).scaleY - 0.5) < 1e-9);
    // Values are clamped to the property range.
    ClipTransform wild;
    wild.values[ClipTransform::Opacity] = 400.0;
    assert(wild.at(ClipTransform::Opacity, 0.0) == 100.0);

    // JSON keeps only what differs from the defaults.
    const QJsonObject json = t.toJson();
    assert(json.contains("scale") && json.contains("rotation") && json.contains("opacityKeys") && !json.contains("positionX"));
    assert(json.value("blend").toString() == "screen" && json.value("uniformScale").toBool(true) == false);
    const ClipTransform back = ClipTransform::fromJson(json);
    assert(back.values[ClipTransform::Scale] == 50.0 && back.blend == BlendMode::Screen && !back.uniformScale);
    assert(back.curves[ClipTransform::Opacity].getKeyframes().size() == 2 && std::abs(back.at(ClipTransform::Opacity, 1.0) - 50.0) < 1e-6);
    // Unknown blend names load as Normal; non-finite values as defaults.
    QJsonObject odd;
    odd["blend"] = "nonsense";
    odd["scale"] = QJsonValue(std::nan(""));
    const ClipTransform oddBack = ClipTransform::fromJson(odd);
    assert(oddBack.blend == BlendMode::Normal);

    // A split: the right half's content time starts at the cut, so its keys
    // move back (the picture keeps its animation).
    ProjectClip clip;
    clip.id = "c";
    clip.mediaId = "m";
    clip.sourceDuration = 4.0;
    clip.transform = ClipTransform{};
    clip.transform.setAnimated(ClipTransform::Opacity, true, 0.0);
    clip.transform.curves[ClipTransform::Opacity].insertKeyframe(2.0, 0.0);
    TimelineTrack track;
    track.id = 1;
    track.clips.push_back(clip);
    std::vector<TimelineTrack> tracks{track};
    splitClipsAt(tracks, 1.0);
    assert(tracks[0].clips.size() == 2);
    const ProjectClip& left = tracks[0].clips[0];
    const ProjectClip& right = tracks[0].clips[1];
    assert(std::abs(left.transform.at(ClipTransform::Opacity, 0.5) - 75.0) < 1e-6);
    assert(std::abs(right.transform.at(ClipTransform::Opacity, 0.0) - 50.0) < 1e-6);
    assert(std::abs(right.transform.at(ClipTransform::Opacity, 1.0) - 0.0) < 1e-6);

    // Projects keep the transform and the sequence settings.
    Project& proj = Project::instance();
    proj.clear();
    proj.getTracks() = tracks;
    proj.sequence().width = 1080;
    proj.sequence().height = 1920;
    proj.sequence().fps = 29.97;
    const QJsonObject root = proj.toJson();
    proj.clear();
    assert(proj.sequence().isAutomatic());
    proj.fromJson(root);
    assert(proj.sequence().width == 1080 && proj.sequence().height == 1920 && std::abs(proj.sequence().fps - 29.97) < 1e-9);
    assert(proj.getTracks()[0].clips[1].transform.animated(ClipTransform::Opacity));
    proj.clear();
    std::cout << "[PASS] testClipTransformModel\n";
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
    testEffectMaskReferences();
    testLegacyTrackedSubjectMaskMigrates();
    testNamesColorsAndMarkers();
    testClipTransformModel();
    std::cout << "=== All Project Tests Passed ===\n";
    return 0;
}
