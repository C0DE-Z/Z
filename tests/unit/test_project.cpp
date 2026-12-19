#include "core/project.h"
#include "core/effectmasks.h"
#include "core/labels.h"
#include "engine/pluginmanager.h"
#include "test_checks.h"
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
    Z_REQUIRE(tempDir.isValid());
    const QString path = tempDir.filePath("missing/project.json");
    Z_REQUIRE(!Project::instance().save(path.toStdString()));
    std::cout << "[PASS] testProjectSaveFailure\n";
}

void testUnknownPluginParameters() {
    const QJsonArray keys{QJsonObject{{"time", 0.25}, {"value", 1.0}}};
    const QJsonObject toggle{{"name", "direction"}, {"isBool", true}, {"min", 1.0}, {"max", 0.0},
                             {"default", 1.0}, {"value", 0.0}, {"keyframes", keys}};
    const QJsonObject entry{{"pluginId", "offline_example"}, {"parameters", QJsonArray{toggle}}};
    const QJsonObject row{{"id", 1}, {"transitions", QJsonArray{entry}}, {"effects", QJsonArray{entry}}};
    auto& project = Project::instance();
    project.clear();
    project.fromJson({{"tracks", QJsonArray{row}}});
    const auto roundTrip = project.toJson();
    project.clear();
    project.fromJson(roundTrip);
    const auto& loaded = project.getTracks().at(0);
    const auto& transition = loaded.transitions.at(0).parameters.at(0);
    const auto& effect = loaded.effects.at(0).parameters.at(0);
    Z_REQUIRE(transition.isBool && effect.isBool);
    for (const auto* p : {&effect, &transition}) {
        Z_REQUIRE(p->minVal == 0.0 && p->maxVal == 1.0 && p->defaultVal == 1.0 && p->currentVal == 0.0);
        Z_REQUIRE(p->curve.getKeyframes().size() == 1 && p->curve.getKeyframes()[0].time == 0.25);
    }
    project.clear();
    std::cout << "[PASS] testUnknownPluginParameters\n";
}

void testDefaultPluginsPreserveEdits() {
    QTemporaryDir tempDir;
    Z_REQUIRE(tempDir.isValid());
    auto& pm = PluginManager::instance();
    pm.createDefaultPlugins(tempDir.path().toStdString());

    // Transitions are no longer generated (they ship in plugins/Transitions);
    // use any generated default shader.
    QString generated;
    QDirIterator it(tempDir.path(), {"*.frag"}, QDir::Files, QDirIterator::Subdirectories);
    if (it.hasNext()) generated = it.next();
    Z_REQUIRE(!generated.isEmpty());
    Z_REQUIRE(!generated.contains("/Transitions/"));
    QFile plugin(generated);
    bool opened = plugin.open(QIODevice::WriteOnly | QIODevice::Truncate);
    Z_REQUIRE(opened);
    plugin.write("// customized shader\n");
    plugin.close();

    pm.createDefaultPlugins(tempDir.path().toStdString());
    opened = plugin.open(QIODevice::ReadOnly);
    Z_REQUIRE(opened);
    Z_REQUIRE(plugin.readAll() == QByteArray("// customized shader\n"));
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
    Z_REQUIRE(saveOk);

    proj.clear();
    Z_REQUIRE(proj.getTracks().empty());

    bool loadOk = proj.load(tmpPath);
    Z_REQUIRE(loadOk);
    Z_REQUIRE(proj.getTracks().size() == 1);
    Z_REQUIRE(proj.getTracks()[0].clips.size() == 1);
    Z_REQUIRE(proj.getTracks()[0].clips[0].id == "clip_01");
    Z_REQUIRE(proj.getTracks()[0].clips[0].mediaId == "source_01");
    Z_REQUIRE(proj.getTracks()[0].clips[0].datamoshProxyPath == "C:/cache/intro_datamosh.mp4");
    Z_REQUIRE(proj.getTracks()[0].clips[0].effects[0].startOffset == 3.5);
    Z_REQUIRE(proj.getTracks()[0].clips[0].effects[0].instanceId == "effect_pixel_sorter_1");
    Z_REQUIRE(proj.getTracks()[0].clips[0].masks.size() == 1);
    Z_REQUIRE(proj.getTracks()[0].clips[0].masks[0].id == "mask_person");
    Z_REQUIRE(proj.getTracks()[0].clips[0].masks[0].shapeType == MaskShapeType::Bezier);
    Z_REQUIRE(proj.getTracks()[0].clips[0].masks[0].mode == MaskMode::Difference);
    Z_REQUIRE(proj.getTracks()[0].clips[0].masks[0].inverted);
    const auto& loadedRefs = proj.getTracks()[0].clips[0].effects[0].maskRefs;
    Z_REQUIRE(loadedRefs.size() == 2);
    Z_REQUIRE(loadedRefs[0].maskId == "mask_person" && loadedRefs[0].outside);
    Z_REQUIRE(loadedRefs[1].maskId == "@tracked" && !loadedRefs[1].outside);
    Z_REQUIRE(proj.getTracks()[0].clips[0].masks[0].posXCurve.evaluate(1.0) == 0.4);
    Z_REQUIRE(proj.getTracks()[0].clips[0].masks[0].points[0].outHandleX == 0.03f);
    Z_REQUIRE(proj.getTracks()[0].type == TimelineTrackType::Video);
    Z_REQUIRE(proj.getTracks()[0].transitions.size() == 1);
    Z_REQUIRE(proj.getTracks()[0].transitions[0].pluginId == "cross_dissolve");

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
    Z_REQUIRE(proj.save(typedPath));
    proj.clear();
    Z_REQUIRE(proj.load(typedPath));
    Z_REQUIRE(proj.getTracks().size() == 1);
    Z_REQUIRE(proj.getTracks()[0].type == TimelineTrackType::Audio);
    Z_REQUIRE(proj.getTracks()[0].clips[0].mediaId == "source_01");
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
    Z_REQUIRE(legacyFile.open(QIODevice::WriteOnly));
    legacyFile.write(QJsonDocument(root).toJson());
    legacyFile.close();

    proj.clear();
    Z_REQUIRE(proj.load(legacyPath));
    Z_REQUIRE(proj.getTracks().size() == 1);
    Z_REQUIRE(proj.getTracks()[0].type == TimelineTrackType::Video);
    const auto& loadedLegacyClip = proj.getTracks()[0].clips[0];
    Z_REQUIRE(loadedLegacyClip.effects.size() == 2);
    Z_REQUIRE(loadedLegacyClip.useClipEffects);
    Z_REQUIRE(loadedLegacyClip.effects[0].instanceId == "clip_old_effect_0");
    Z_REQUIRE(loadedLegacyClip.effects[1].instanceId == "clip_old_effect_1");
    // A legacy plugin-id target becomes a reference on every matching instance.
    for (const auto& effect : loadedLegacyClip.effects) {
        Z_REQUIRE(effect.maskRefs.size() == 1 && effect.maskRefs[0].maskId == "legacy_mask" && !effect.maskRefs[0].outside);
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
        Z_REQUIRE(frame == 60);
        Z_REQUIRE(std::abs(cutTime - 2.000) < 1e-5);
        Z_REQUIRE(std::abs(leftDur - 2.000) < 1e-5);
        Z_REQUIRE(std::abs(rightSrc - 2.000) < 1e-5);
        Z_REQUIRE(std::abs(rightDur - 8.000) < 1e-5);
    }

    // Paused in the middle of frame 60 (2.015s) - must still cut exactly at frame 60 (2.000s) without advancing to frame 61!
    {
        auto [frame, cutTime, leftDur, rightSrc, rightDur] = simulateCut(2.015, clipTimelineStart, clipSourceStart, clipSourceDuration, fps);
        Z_REQUIRE(frame == 60);
        Z_REQUIRE(std::abs(cutTime - 2.000) < 1e-5);
        Z_REQUIRE(std::abs(leftDur - 2.000) < 1e-5);
        Z_REQUIRE(std::abs(rightSrc - 2.000) < 1e-5);
        Z_REQUIRE(std::abs(rightDur - 8.000) < 1e-5);
    }

    // Paused near the end of frame 60 (2.030s) - must still cut exactly at frame 60 (2.000s)
    {
        auto [frame, cutTime, leftDur, rightSrc, rightDur] = simulateCut(2.030, clipTimelineStart, clipSourceStart, clipSourceDuration, fps);
        Z_REQUIRE(frame == 60);
        Z_REQUIRE(std::abs(cutTime - 2.000) < 1e-5);
        Z_REQUIRE(std::abs(leftDur - 2.000) < 1e-5);
        Z_REQUIRE(std::abs(rightSrc - 2.000) < 1e-5);
    }

    // Stepped forward to frame 61 (2.0334s) - now cuts at frame 61
    {
        auto [frame, cutTime, leftDur, rightSrc, rightDur] = simulateCut(2.0334, clipTimelineStart, clipSourceStart, clipSourceDuration, fps);
        Z_REQUIRE(frame == 61);
        Z_REQUIRE(std::abs(cutTime - (61.0 / 30.0)) < 1e-5);
        Z_REQUIRE(std::abs(rightSrc - (61.0 / 30.0)) < 1e-5);
    }

    // Second cut on an already cut clip with sourceStart > 0
    {
        const double cut1RightSrc = 2.000;
        const double cut1TimelineStart = 2.000;
        const double cut1SourceDuration = 8.000;

        // Cut at 5.000s on timeline (frame 90 relative to source start 2.000s = 3.0s rel)
        auto [frame, cutTime, leftDur, rightSrc, rightDur] = simulateCut(5.000, cut1TimelineStart, cut1RightSrc, cut1SourceDuration, fps);
        Z_REQUIRE(frame == 90);
        Z_REQUIRE(std::abs(cutTime - 5.000) < 1e-5);
        Z_REQUIRE(std::abs(leftDur - 3.000) < 1e-5);
        Z_REQUIRE(std::abs(rightSrc - 5.000) < 1e-5);
        Z_REQUIRE(std::abs(rightDur - 5.000) < 1e-5);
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
        Z_REQUIRE(plugin != nullptr && "Plugin must be found");
        Z_REQUIRE(!plugin->name.empty() && "Plugin must have a display name");
        Z_REQUIRE(plugin->category == "Analog & FPV" && "Plugin category must be Analog & FPV");
        Z_REQUIRE(!plugin->parameters.empty() && "Plugin must expose parameters");
    }

    ShaderPlugin* osd = pm.findPlugin("fpv_osd");
    Z_REQUIRE(osd != nullptr);
    bool hasVolt = false, hasRssi = false, hasThrottle = false, hasHorizon = false;
    for (const auto& param : osd->parameters) {
        if (param.name == "batteryVoltage") hasVolt = true;
        if (param.name == "rssi") hasRssi = true;
        if (param.name == "throttle") hasThrottle = true;
        if (param.name == "horizonTilt") hasHorizon = true;
    }
    Z_REQUIRE(hasVolt && hasRssi && hasThrottle && hasHorizon);

    ShaderPlugin* feed = pm.findPlugin("fpv_analog_feed");
    Z_REQUIRE(feed != nullptr);
    bool hasLatency = false;
    for (const auto& param : feed->parameters) {
        if (param.name == "analogLatency") hasLatency = true;
    }
    Z_REQUIRE(hasLatency);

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

    Z_REQUIRE(!splitLinkedClips(tracks, "m", 5.0));
    Z_REQUIRE(!splitLinkedClips(tracks, "missing", 8.0));
    Z_REQUIRE(splitLinkedClips(tracks, "m_audio", 8.0));

    const auto& vc = tracks[0].clips;
    const auto& ac = tracks[1].clips;
    Z_REQUIRE(vc.size() == 2 && ac.size() == 3);
    Z_REQUIRE(vc[0].id == "m" && vc[1].id != "m");
    Z_REQUIRE(vc[0].sourceDuration == 3.0 && vc[0].sourceStart == 1.0);
    Z_REQUIRE(vc[1].timelineStart == 8.0 && vc[1].sourceStart == 4.0 && vc[1].sourceDuration == 7.0);
    // Audio (sorted by start, id): m_audio, m_audio_cut, other share/shift correctly.
    const ProjectClip* aLeft = nullptr; const ProjectClip* aRight = nullptr; const ProjectClip* unlinked = nullptr;
    for (const auto& c : ac) {
        if (c.id == "m_audio") aLeft = &c;
        else if (c.id == "other") unlinked = &c;
        else aRight = &c;
    }
    Z_REQUIRE(aLeft && aRight && unlinked);
    Z_REQUIRE(aLeft->sourceStart == 3.0 && aLeft->sourceDuration == 3.0);
    Z_REQUIRE(aRight->timelineStart == 8.0 && aRight->sourceStart == 6.0 && aRight->sourceDuration == 7.0);
    Z_REQUIRE(unlinked->sourceDuration == 10.0);

    // Left pair keeps the original link; right pair gets a distinct shared link.
    Z_REQUIRE(vc[0].linkId == "m_link" && aLeft->linkId == "m_link");
    Z_REQUIRE(!vc[1].linkId.empty() && vc[1].linkId != "m_link" && vc[1].linkId == aRight->linkId);
    Z_REQUIRE(vc[1].id != aRight->id);

    // Persistence round trip, and legacy projects default to no link.
    proj.getTracks() = tracks;
    const QJsonObject json = proj.toJson();
    proj.clear();
    proj.fromJson(json);
    Z_REQUIRE(proj.getTracks()[0].clips[0].linkId == "m_link");
    Z_REQUIRE(proj.getTracks()[0].clips[1].linkId == vc[1].linkId);

    QJsonObject legacyClip; legacyClip["id"] = "old";
    QJsonObject legacyTrack; legacyTrack["id"] = 1; legacyTrack["clips"] = QJsonArray { legacyClip };
    QJsonObject root; root["tracks"] = QJsonArray { legacyTrack };
    proj.clear();
    proj.fromJson(root);
    Z_REQUIRE(proj.getTracks()[0].clips[0].linkId.empty());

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
    Z_REQUIRE(loadedTrack.hidden && loadedTrack.locked);
    const ClipMask& loaded = loadedTrack.clips.at(0).masks.at(0);
    Z_REQUIRE(loaded.shapeType == MaskShapeType::Bezier && loaded.mode == MaskMode::Difference && !loaded.closed);
    Z_REQUIRE(loaded.points.size() == 4 && loaded.pathKeyframes.size() == 2);
    Z_REQUIRE(loaded.pathKeyframes[1].mode == InterpolationMode::Bezier);
    Z_REQUIRE(std::abs(loaded.pathKeyframes[1].points[0].y - moved[0].y) < 1e-6);
    Z_REQUIRE(loaded.featherCurve.getKeyframes().size() == 1);
    Z_REQUIRE(loaded.excludeRegion);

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
    Z_REQUIRE(!legacy.hidden && !legacy.locked);
    Z_REQUIRE(legacy.clips[0].masks[0].shapeType == MaskShapeType::Polygon);
    Z_REQUIRE(legacy.clips[0].masks[0].mode == MaskMode::Add);
    Z_REQUIRE(legacy.clips[0].masks[0].pathKeyframes.empty());
    Z_REQUIRE(!legacy.clips[0].masks[0].excludeRegion);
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
    Z_REQUIRE(refs.size() == 2 && refs[0] == (EffectMaskRef{"a", false}) && refs[1] == (EffectMaskRef{"b", true}));

    // New masks limit every effect; usage and "All effects" follow.
    effects.resize(2);
    effects[0].instanceId = "fx1";
    effects[1].instanceId = "fx2";
    useInAll(effects, a);
    Z_REQUIRE(usedByAll(effects, "a") && usage(effects, "a") == Usage::Inside);
    useInAll(effects, cut);
    Z_REQUIRE(usage(effects, "cut") == Usage::None);
    setRef(effects[1], "a", true, true);
    Z_REQUIRE(usage(effects, "a") == Usage::Mixed);
    // Inherit only what every effect uses; mixed polarity falls back to the default.
    refs = inheritedRefs(effects, masks);
    Z_REQUIRE(refs.size() == 1 && refs[0] == (EffectMaskRef{"a", false}));
    setPolarity(effects, "a", true);
    Z_REQUIRE(usage(effects, "a") == Usage::Outside);
    Z_REQUIRE(inheritedRefs(effects, masks) == (std::vector<EffectMaskRef>{{"a", true}}));

    // Only enabled effect masks that exist are active, in mask order.
    setRef(effects[0], "b", true, false);
    setRef(effects[0], "missing", true, false);
    std::vector<ClipMask> offB = masks;
    offB[1].enabled = false;
    Z_REQUIRE(activeRefs(effects[0], masks).size() == 2 && activeRefs(effects[0], offB).size() == 1);

    // Duplicate, rename and remove keep the references consistent.
    copyMask(effects, "a", "a2");
    Z_REQUIRE(findRef(effects[0], "a2") && findRef(effects[0], "a2")->outside);
    renameMasks(effects, {{"a", "a_dup"}});
    Z_REQUIRE(!findRef(effects[0], "a") && findRef(effects[0], "a_dup"));
    removeMask(effects, "a_dup");
    Z_REQUIRE(usage(effects, "a_dup") == Usage::None);

    // The tracked-subject reference: inherited when every shader effect has
    // it, or, without effects, when the clip's subject mask is on.
    std::vector<const AppliedEffect*> none;
    bool outside = true;
    Z_REQUIRE(inherits(none, kTrackedSubjects, true, false, &outside) && !outside);
    Z_REQUIRE(!inherits(none, kTrackedSubjects, false, false, &outside));
    AppliedEffect tracked;
    setRef(tracked, kTrackedSubjects, true, true);
    AppliedEffect plain;
    Z_REQUIRE(inherits({&tracked}, kTrackedSubjects, false, false, &outside) && outside);
    Z_REQUIRE(!inherits({&tracked, &plain}, kTrackedSubjects, true, false, &outside));

    // Legacy targets: empty = every effect; ids match instances or plugins.
    std::vector<AppliedEffect> legacy(3);
    legacy[0].instanceId = "i0";
    legacy[0].pluginId = "blur";
    legacy[1].instanceId = "i1";
    legacy[1].pluginId = "glow";
    legacy[2].instanceId = "i2";
    legacy[2].pluginId = "blur";
    migrateLegacyTargets(legacy, b, {});
    Z_REQUIRE(findRef(legacy[0], "b") && findRef(legacy[1], "b") && findRef(legacy[2], "b")->outside);
    migrateLegacyTargets(legacy, a, {"blur", "i1"});
    Z_REQUIRE(findRef(legacy[0], "a") && findRef(legacy[1], "a") && findRef(legacy[2], "a"));
    migrateLegacyTargets(legacy, a, {"none"});
    migrateLegacyTargets(legacy, cut, {});
    Z_REQUIRE(!findRef(legacy[0], "cut"));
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
    Z_REQUIRE(EffectMasks::findRef(migrated, EffectMasks::kTrackedSubjects));

    proj.getTracks()[0].clips[0].effects[0].maskRefs.clear();
    const QJsonObject saved = proj.toJson();
    Z_REQUIRE(saved.value("maskReferences").toInt() == 1);
    proj.clear();
    proj.fromJson(saved);
    Z_REQUIRE(proj.getTracks()[0].clips[0].effects[0].maskRefs.empty());
    proj.clear();
    std::cout << "[PASS] testLegacyTrackedSubjectMaskMigrates\n";
}

void testNamesColorsAndMarkers() {
    // Label colours: normalised hex, names, cycling mask colours.
    Z_REQUIRE(Labels::normalized("#a690e0") == "#A690E0");
    Z_REQUIRE(Labels::normalized("a690e0") == "#A690E0");
    Z_REQUIRE(Labels::normalized("#12345").empty() && Labels::normalized("#GG0000").empty() && Labels::normalized("").empty());
    Z_REQUIRE(Labels::nameFor("#a690e0") == "Violet" && Labels::nameFor("#123456").empty());
    Z_REQUIRE(Labels::kPalette.size() == 16);
    std::vector<std::string> used;
    const auto isUsed = [&used](const std::string& hex) { return std::find(used.begin(), used.end(), hex) != used.end(); };
    const std::string first = Labels::nextMaskColor(0, isUsed);
    used.push_back(first);
    const std::string second = Labels::nextMaskColor(1, isUsed);
    Z_REQUIRE(first == Labels::kMaskCycle[0] && second != first);
    used = {Labels::kMaskCycle[1]};
    Z_REQUIRE(Labels::nextMaskColor(1, isUsed) == Labels::kMaskCycle[2]); // skips a colour already in use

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
    Z_REQUIRE(proj.getMarkers().front().id == "mk1");

    const QJsonObject json = proj.toJson();
    proj.clear();
    Z_REQUIRE(proj.getMarkers().empty());
    proj.fromJson(json);
    const auto& loadedTrack = proj.getTracks().at(0);
    Z_REQUIRE(loadedTrack.name == "Interview" && loadedTrack.color == "#29D698");
    const auto& loadedClip = loadedTrack.clips.at(0);
    Z_REQUIRE(loadedClip.label == "#F76FA4" && loadedClip.name == "Take 3");
    Z_REQUIRE(loadedClip.effects.at(0).name == "Glow pass");
    Z_REQUIRE(loadedClip.masks.at(0).color == "#E2E264" && loadedClip.masks.at(0).name == "Face");
    const auto& markers = proj.getMarkers();
    Z_REQUIRE(markers.size() == 2);
    Z_REQUIRE(markers[0].id == "mk1" && markers[0].time == 1.25 && markers[0].name == "Intro" &&
           markers[0].comment == "Start the cold open here" && markers[0].color.empty());
    Z_REQUIRE(markers[1].id == "mk2" && markers[1].color == "#EDA63B" && markers[1].comment.empty());
    // A range marker keeps its duration; a point marker writes none.
    Z_REQUIRE(markers[1].duration == 2.0 && markers[0].duration == 0.0);
    for (const QJsonValue& value : json.value("markers").toArray()) {
        const QJsonObject markerObj = value.toObject();
        Z_REQUIRE(markerObj.contains("duration") == (markerObj.value("id").toString() == "mk2"));
    }

    // Unset values stay out of the file; bad colours load as the default.
    QJsonObject root = json;
    QJsonArray tracks = root.value("tracks").toArray();
    QJsonObject trackObj = tracks[0].toObject();
    Z_REQUIRE(trackObj.value("color").toString() == "#29D698");
    trackObj["color"] = "not a colour";
    tracks[0] = trackObj;
    root["tracks"] = tracks;
    root["markers"] = QJsonArray{QJsonObject{{"time", -4.0}}};
    proj.clear();
    proj.fromJson(root);
    Z_REQUIRE(proj.getTracks().at(0).color.empty());
    Z_REQUIRE(proj.getMarkers().size() == 1 && proj.getMarkers()[0].time == 0.0 && !proj.getMarkers()[0].id.empty());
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

    Z_REQUIRE(splitLinkedClips(tracks, "clip", 5.0)); // clip-local cut at 3.0
    const ProjectClip& right = tracks[0].clips[1];
    Z_REQUIRE(right.timelineStart == 5.0);
    const ClipMask& rightMask = right.masks[0];
    const double localOnRight = timelineSample - right.timelineStart;
    Z_REQUIRE(std::abs(rightMask.posXCurve.evaluate(localOnRight) - expectedPos) < 1e-9);
    Z_REQUIRE(std::abs(rightMask.evalPoints(localOnRight)[0].x - expectedPathX) < 1e-5);
    // The left half keeps its original timing.
    Z_REQUIRE(std::abs(tracks[0].clips[0].masks[0].posXCurve.evaluate(1.0) - (0.2 + 0.06)) < 1e-9);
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
    Z_REQUIRE(loaded.layerEffects.size() == 1 && loaded.layerEffects[0].instanceId == "layer-fx");
    Z_REQUIRE(loaded.layerMasks.size() == 1 && loaded.layerMasks[0].id == "layer-mask");
    Z_REQUIRE(loaded.layerEffects[0].maskRefs.size() == 1 && loaded.layerEffects[0].maskRefs[0].maskId == "layer-mask");
    Z_REQUIRE(loaded.layerMasks[0].posXCurve.getKeyframes().front().time == 12.0);
    Z_REQUIRE(loaded.effects.empty()); // legacy template list stays separate

    // Projects without layer data load with empty layers.
    QJsonObject legacyTrack;
    legacyTrack["id"] = 1;
    QJsonObject root;
    root["tracks"] = QJsonArray { legacyTrack };
    proj.clear();
    proj.fromJson(root);
    Z_REQUIRE(proj.getTracks()[0].layerEffects.empty() && proj.getTracks()[0].layerMasks.empty());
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
    Z_REQUIRE(t.pluginId == "datamosh_melt");
    Z_REQUIRE(t.parameters.empty()); // old shader parameters don't apply to the codec transition
    Z_REQUIRE(std::abs(t.duration - 1.5) < 1e-9);
    Project::instance().clear();
    std::cout << "[PASS] testRetiredDatamoshTransitionMigrates\n";
}

void testClipTransformModel() {
    ClipTransform t;
    Z_REQUIRE(t.isDefault() && t.toJson().isEmpty() && t.sample(0.0).isIdentity());
    t.values[ClipTransform::Scale] = 50.0;
    t.values[ClipTransform::Rotation] = 30.0;
    t.blend = BlendMode::Screen;
    t.setAnimated(ClipTransform::Opacity, true, 0.0); // key at 0 s, 100%
    t.curves[ClipTransform::Opacity].insertKeyframe(2.0, 0.0);
    const ClipTransform::Sample s = t.sample(1.0);
    Z_REQUIRE(std::abs(s.opacity - 0.5) < 1e-6 && std::abs(s.scaleX - 0.5) < 1e-9 && std::abs(s.scaleY - 0.5) < 1e-9);
    Z_REQUIRE(s.blend == BlendMode::Screen && std::abs(s.rotation - 30.0) < 1e-9 && !s.isIdentity());
    // Non-uniform scale uses Scale Width for x.
    t.uniformScale = false;
    t.values[ClipTransform::ScaleWidth] = 200.0;
    Z_REQUIRE(std::abs(t.sample(0.0).scaleX - 2.0) < 1e-9 && std::abs(t.sample(0.0).scaleY - 0.5) < 1e-9);
    // Values are clamped to the property range.
    ClipTransform wild;
    wild.values[ClipTransform::Opacity] = 400.0;
    Z_REQUIRE(wild.at(ClipTransform::Opacity, 0.0) == 100.0);

    // JSON keeps only what differs from the defaults.
    const QJsonObject json = t.toJson();
    Z_REQUIRE(json.contains("scale") && json.contains("rotation") && json.contains("opacityKeys") && !json.contains("positionX"));
    Z_REQUIRE(json.value("blend").toString() == "screen" && json.value("uniformScale").toBool(true) == false);
    const ClipTransform back = ClipTransform::fromJson(json);
    Z_REQUIRE(back.values[ClipTransform::Scale] == 50.0 && back.blend == BlendMode::Screen && !back.uniformScale);
    Z_REQUIRE(back.curves[ClipTransform::Opacity].getKeyframes().size() == 2 && std::abs(back.at(ClipTransform::Opacity, 1.0) - 50.0) < 1e-6);
    // Unknown blend names load as Normal; non-finite values as defaults.
    QJsonObject odd;
    odd["blend"] = "nonsense";
    odd["scale"] = QJsonValue(std::nan(""));
    const ClipTransform oddBack = ClipTransform::fromJson(odd);
    Z_REQUIRE(oddBack.blend == BlendMode::Normal);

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
    Z_REQUIRE(tracks[0].clips.size() == 2);
    const ProjectClip& left = tracks[0].clips[0];
    const ProjectClip& right = tracks[0].clips[1];
    Z_REQUIRE(std::abs(left.transform.at(ClipTransform::Opacity, 0.5) - 75.0) < 1e-6);
    Z_REQUIRE(std::abs(right.transform.at(ClipTransform::Opacity, 0.0) - 50.0) < 1e-6);
    Z_REQUIRE(std::abs(right.transform.at(ClipTransform::Opacity, 1.0) - 0.0) < 1e-6);

    // Projects keep the transform and the sequence settings.
    Project& proj = Project::instance();
    proj.clear();
    proj.getTracks() = tracks;
    proj.sequence().width = 1080;
    proj.sequence().height = 1920;
    proj.sequence().fps = 29.97;
    const QJsonObject root = proj.toJson();
    proj.clear();
    Z_REQUIRE(proj.sequence().isAutomatic());
    proj.fromJson(root);
    Z_REQUIRE(proj.sequence().width == 1080 && proj.sequence().height == 1920 && std::abs(proj.sequence().fps - 29.97) < 1e-9);
    Z_REQUIRE(proj.getTracks()[0].clips[1].transform.animated(ClipTransform::Opacity));
    proj.clear();
    std::cout << "[PASS] testClipTransformModel\n";
}

int main() {
    std::cout << "=== Running Project Serialization and Cut Precision Unit Tests ===\n";
    testProjectSaveFailure();
    testUnknownPluginParameters();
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
