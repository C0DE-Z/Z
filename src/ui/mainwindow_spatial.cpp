#include "mainwindow.h"
#include "core/appstate.h"
#include "engine/generators.h"
#include "spatial/depthstore.h"
#include "spatial/mesh.h"
#include "spatial/presets.h"
#include "spatial/renderer.h"
#include "spatial/subjects.h"
#include "ui/components/generatorpanel.h"
#include "ui/spatial/footagepage.h"
#include "ui/spatial/spatialpanel.h"
#include "ui/spatial/spatialview.h"

#include <QApplication>
#include <QFileInfo>
#include <QPointer>
#include <QPolygonF>
#include <QStandardPaths>
#include <QStatusBar>

#include <algorithm>
#include <cmath>
#include <map>

MainWindow::SpatialFootage MainWindow::spatialFootageAt(const ProjectClip& scene, double time) const {
    SpatialFootage found;
    const auto& tracks = Project::instance().getTracks();
    int above = static_cast<int>(tracks.size());
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        for (const auto& c : tracks[static_cast<size_t>(t)].clips) if (c.id == scene.id) above = t;
    }
    for (int t = above - 1; t >= 0 && !found.clip; --t) {
        const auto& track = tracks[static_cast<size_t>(t)];
        if (track.type != TimelineTrackType::Video || track.hidden) continue;
        for (const auto& c : track.clips) {
            if (c.enabled && c.generator.empty() && time >= c.timelineStart && time < c.timelineStart + c.sourceDuration) {
                found.clip = &c;
                break;
            }
        }
    }
    if (!found.clip) return found;
    found.time = pictureSourceTime(*found.clip, time);
    const QSize canvas = sequenceFrameSize();
    const QSize source = clipSourceSize(*found.clip);
    const double content = std::clamp(found.clip->contentAtTimeline(time), 0.0, std::max(0.0, found.clip->sourceSpan()));
    const auto motion = found.clip->transform.sample(content);
    GLWidget::LayerComposite place;
    place.sourceWidth = source.width();
    place.sourceHeight = source.height();
    const QSizeF fit = place.fittedSize(canvas);
    const double w = fit.width() * motion.scaleX / canvas.width(), h = fit.height() * motion.scaleY / canvas.height();
    if (w > 1e-4 && h > 1e-4) found.rect = {motion.positionX - motion.anchorX * w, motion.positionY - motion.anchorY * h, w, h};
    return found;
}

std::shared_ptr<const Spatial::DepthMap> MainWindow::spatialDepth(const Spatial::Scene& scene, const SpatialFootage& footage) {
    const auto& d = scene.depth;
    if (!footage.clip || d.maps.isEmpty()) return nullptr;
    const std::string key = footage.clip->mediaId.empty() ? footage.clip->id : footage.clip->mediaId;
    const double frame = 1.0 / std::max(1.0, VideoEngine::instance().getFps(key));
    // stills and holds have one map for all of it
    const double reach = VideoEngine::instance().isPicture(key) ? 1e9 : std::max(frame, d.interval) + frame * 0.5;
    const QString media = QString::fromStdString(footage.clip->filePath);
    if (!spatialMaps || spatialMapsKey != media + '|' + d.maps) {
        spatialMaps = Spatial::DepthStore::open(media, d.maps);
        spatialMapsKey = media + '|' + d.maps;
    }
    const double at = d.frozen.value_or(footage.time);
    auto map = spatialMaps->at(at, reach);
    if (!map || d.subjects == Spatial::DepthSettings::Subjects::Ignore) return map;
    const auto& scan = footage.clip->detectionScan;
    const QJsonArray choice{scan.value("revision"), scan.value("classFilter"), scan.value("hidden")};
    for (auto it = spatialCuts.begin(); it != spatialCuts.end(); ++it) {
        if (it->from != map || it->time != at || it->choice != choice) continue;
        spatialCuts.splice(spatialCuts.begin(), spatialCuts, it);
        return it->made;
    }
    const auto sample = sampleScan(*footage.clip, at);
    if (sample.width <= 0) return map; // not scanned here
    const auto classes = scan.value("classFilter");
    const auto wanted = classes.toArray(), hidden = scan.value("hidden").toArray();
    std::map<int, Spatial::Subject> found;
    int loose = -1;
    const auto collect = [&](const CachedDetectionSample& seen, QPolygonF Spatial::Subject::*into) {
        for (const auto& box : seen.detections) {
            if (!box.outlineIsSemantic || hidden.contains(box.trackId) || (classes.isArray() && !wanted.contains(QString::fromStdString(box.label)))) continue;
            QPolygonF outline;
            for (const auto& p : box.outline) outline << QPointF(p.x, 1.0 - p.y);
            found[box.trackId > 0 ? box.trackId : loose--].*into = std::move(outline);
        }
    };
    collect(sample, &Spatial::Subject::now);
    collect(sampleScan(*footage.clip, at - frame), &Spatial::Subject::before);
    collect(sampleScan(*footage.clip, at + frame), &Spatial::Subject::after);
    std::vector<Spatial::Subject> subjects;
    for (auto& [id, subject] : found) subjects.push_back(std::move(subject));
    spatialCuts.push_front({map, at, choice, Spatial::withSubjects(*map, subjects)});
    while (spatialCuts.size() > 4) spatialCuts.pop_back();
    return spatialCuts.front().made;
}

std::shared_ptr<const Spatial::Scene> MainWindow::spatialScene(const ProjectClip& clip) {
    for (auto it = spatialScenes.begin(); it != spatialScenes.end(); ++it) {
        if (it->first != clip.generatorSettings) continue;
        spatialScenes.splice(spatialScenes.begin(), spatialScenes, it);
        return it->second;
    }
    spatialScenes.emplace_front(clip.generatorSettings, std::make_shared<const Spatial::Scene>(Spatial::Scene::fromJson(clip.generatorSettings)));
    while (spatialScenes.size() > 6) spatialScenes.pop_back();
    return spatialScenes.front().second;
}

std::shared_ptr<const DecodedVideoFrame> MainWindow::spatialLayer(const ProjectClip& clip, double time) {
    const auto scene = spatialScene(clip);
    const QSize full = sequenceFrameSize();
    QSize size = full;
    if (!preparingExportFrame && glWidget) {
        // what the monitor cant show isnt worth drawing
        const QSize shown = full.scaled(glWidget->previewRenderSize(), Qt::KeepAspectRatio);
        if (shown.width() < full.width() && shown.width() >= 16 && shown.height() >= 16) size = shown;
    }
    QString problem;
    if (!Spatial::Renderer::available(&problem)) {
        if (preparingExportFrame) exportLayerError = problem;
        else statusBar()->showMessage(problem, 6000);
        return nullptr;
    }
    if (preparingExportFrame) {
        for (const auto& object : scene->objects) {
            if (object.hidden || !object.fromFile() || Spatial::meshFor(object, &problem)) continue;
            exportLayerError = QString("%1 in %2: %3 Hide or replace it in Spatial FX.").arg(object.name, QString::fromStdString(clip.name), problem);
            return nullptr;
        }
    }

    const auto footage = spatialFootageAt(clip, time);
    SpatialPicture next;
    next.settings = clip.generatorSettings;
    next.size = size;
    next.draft = isPlaying && !preparingExportFrame;
    next.rect = footage.rect;
    next.time = clip.generatorTimeAt(time).position;
    next.footageTime = footage.clip ? footage.time : next.time;
    if (footage.clip && scene->footage != Spatial::FootageEffect::None) {
        next.footage = underlayFrame(footage.clip->mediaId.empty() ? footage.clip->id : footage.clip->mediaId, footage.time);
    }
    const bool usesDepth = scene->depth.enabled || scene->footage != Spatial::FootageEffect::None || scene->world.fog;
    if (usesDepth && !scene->depth.maps.isEmpty()) {
        next.depth = spatialDepth(*scene, footage);
        if (!next.depth && footage.clip && preparingExportFrame) {
            exportLayerError = QString("%1 has no depth map at %2 s. Make the depth maps again in Spatial FX, or switch off \"Footage hides what is behind it\".")
                                   .arg(QString::fromStdString(clip.name)).arg(footage.time, 0, 'f', 2);
            return nullptr;
        }
    }
    const bool still = !scene->animated();
    for (auto it = spatialPictures.begin(); it != spatialPictures.end(); ++it) {
        if ((preparingExportFrame || waitForModels) && !it->whole) continue;
        if (it->meshes != spatialMeshes || it->size != next.size || it->draft != next.draft || it->rect != next.rect || it->footage != next.footage || it->depth != next.depth ||
            (!still && (it->time != next.time || it->footageTime != next.footageTime)) || it->settings != next.settings) continue;
        spatialPictures.splice(spatialPictures.begin(), spatialPictures, it);
        return it->picture;
    }
    Spatial::RenderRequest request;
    request.scene = scene.get();
    request.time = next.time;
    request.footageTime = next.footageTime;
    request.size = size;
    request.footageRect = next.rect;
    request.footage = next.footage;
    request.depth = next.depth;
    request.draft = next.draft;
    request.patient = preparingExportFrame || waitForModels;
    next.meshes = spatialMeshes;
    next.whole = request.patient;
    next.picture = Spatial::Renderer::renderLayer(request, time);
    if (!next.picture) {
        if (preparingExportFrame) exportLayerError = QString("The graphics card could not draw %1.").arg(QString::fromStdString(clip.name));
        return nullptr;
    }
    spatialPictures.push_front(std::move(next));
    while (spatialPictures.size() > 4) spatialPictures.pop_back();
    return spatialPictures.front().picture;
}

void MainWindow::addSpatialPreset(const QString& id) {
    const auto* preset = Spatial::Presets::find(id);
    if (!preset) return;
    double length = 5.0;
    for (const auto& track : Project::instance().getTracks()) {
        if (track.type != TimelineTrackType::Video || track.hidden) continue;
        for (const auto& c : track.clips) {
            if (c.enabled && c.generator.empty() && currentPlayhead >= c.timelineStart && currentPlayhead < c.timelineStart + c.sourceDuration) length = c.sourceDuration;
        }
    }
    const QString made = addSpatialScene(Spatial::Presets::build(id, length));
    for (auto& track : Project::instance().getTracks()) for (auto& c : track.clips) if (QString::fromStdString(c.id) == made) c.name = preset->name;
    statusBar()->showMessage(preset->wantsDepth ? QString("%1 added. Open Spatial FX and press Make Depth Maps on the Footage page.").arg(preset->name)
                                                : QString("%1 added. Open Spatial FX to change it.").arg(preset->name), 8000);
}

QString MainWindow::addSpatialScene(Spatial::Scene scene) {
    // as long as the shot it goes over
    std::optional<std::pair<double, double>> range;
    const auto& tracks = Project::instance().getTracks();
    for (int t = static_cast<int>(tracks.size()) - 1; t >= 0 && !range; --t) {
        const auto& track = tracks[static_cast<size_t>(t)];
        if (track.type != TimelineTrackType::Video || track.hidden) continue;
        for (const auto& c : track.clips) {
            if (c.enabled && c.generator.empty() && currentPlayhead >= c.timelineStart && currentPlayhead < c.timelineStart + c.sourceDuration) {
                range = {c.timelineStart, c.sourceDuration};
                break;
            }
        }
    }
    return addGeneratorClip(Generators::kSpatial, scene.toJson(), range);
}

void MainWindow::createSpatialPanels(QDockWidget* left, QDockWidget* right) {
    spatialEditor = new SpatialEditor(this);
    const auto dockFor = [this](const QString& title, const char* name, QWidget* panel, Qt::DockWidgetArea area, QDockWidget* with) {
        auto* dock = new QDockWidget(title, this);
        dock->setObjectName(name);
        dock->setAllowedAreas(Qt::AllDockWidgetAreas);
        dock->setWidget(panel);
        panelDocks.append(dock);
        addDockWidget(area, dock);
        if (with) tabifyDockWidget(with, dock);
        dock->hide();
        if (with) with->raise();
        connect(dock, &QDockWidget::visibilityChanged, this, [this](bool visible) { if (visible) refreshSpatialEditor(); });
        return dock;
    };
    spatialView = new SpatialView(spatialEditor, this);
    dockFor("3D Viewport", "panelSpatialView", spatialView, Qt::LeftDockWidgetArea, left);
    spatialPanel = new SpatialPanel(spatialEditor, spatialView->viewport(), this);
    dockFor("3D Scene", "panelSpatialScene", spatialPanel, Qt::RightDockWidgetArea, right);

    Spatial::setMeshLoaded([window = QPointer<MainWindow>(this)] {
        QMetaObject::invokeMethod(qApp, [window] {
            if (!window) return;
            ++window->spatialMeshes;
            emit window->spatialEditor->depthChanged();
        });
    });
    spatialPanel->footage()->scanFolder = [this] {
        // next to the project, so it travels with it. these take a while to make again
        if (!currentProjectPath.isEmpty()) return QFileInfo(currentProjectPath).absolutePath() + '/' + QFileInfo(currentProjectPath).completeBaseName() + " 3D";
        return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/scans";
    };
    spatialEditor->footageFrame = [this]() -> std::shared_ptr<const DecodedVideoFrame> {
        const auto* clip = findClipById(spatialEditor->clipId());
        const auto footage = clip ? spatialFootageAt(*clip, currentPlayhead) : SpatialFootage{};
        if (!footage.clip) return nullptr;
        return underlayFrame(footage.clip->mediaId.empty() ? footage.clip->id : footage.clip->mediaId, footage.time);
    };
    spatialEditor->depthMap = [this]() -> std::shared_ptr<const Spatial::DepthMap> {
        const auto* clip = findClipById(spatialEditor->clipId());
        return clip ? spatialDepth(spatialEditor->scene(), spatialFootageAt(*clip, currentPlayhead)) : nullptr;
    };
    connect(spatialEditor, &SpatialEditor::depthChanged, this, [this] { if (!isPlaying) onTimelineScrubbed(currentPlayhead); });
    connect(generatorPanel, &GeneratorPanel::spatialRequested, this, [this] { applyWorkspacePreset("Spatial FX"); });
    connect(spatialEditor, &SpatialEditor::edited, this, &MainWindow::onSpatialEdited);
    connect(spatialEditor, &SpatialEditor::message, this, [this](const QString& text) { statusBar()->showMessage(text, 6000); });
    connect(spatialEditor, &SpatialEditor::seekRequested, this, [this](double time) {
        const auto* clip = findClipById(spatialEditor->clipId());
        if (!clip) return;
        const double last = clip->timelineStart + clip->sourceDuration - 0.5 / sequenceFrameRate();
        onTimelineScrubbed(std::clamp(clip->timelineAtContent(time), clip->timelineStart, std::max(clip->timelineStart, last)));
    });
    connect(spatialPanel, &SpatialPanel::focusRequested, spatialView->viewport(), &SpatialViewport::frameSelection);
    connect(spatialPanel, &SpatialPanel::lookThroughRequested, spatialView->viewport(), [this] { spatialView->viewport()->setLook(SpatialViewport::Look::Camera); });
}

const ProjectClip* MainWindow::findClipById(const QString& id) const {
    const std::string wanted = id.toStdString();
    for (const auto& track : Project::instance().getTracks()) {
        for (const auto& clip : track.clips) if (clip.id == wanted) return &clip;
    }
    return nullptr;
}

void MainWindow::refreshSpatialEditor() {
    if (!spatialEditor || !spatialView || (!spatialView->isVisible() && !spatialPanel->isVisible())) return;
    const auto scene = [](const ProjectClip* clip) { return clip && clip->generator == Generators::kSpatial; };
    const auto under = [this](const ProjectClip* clip) {
        return currentPlayhead >= clip->timelineStart && currentPlayhead < clip->timelineStart + clip->sourceDuration;
    };
    const ProjectClip* clip = findClipById(selectedClipId);
    if (!scene(clip)) {
        // selecting the footage doesnt close the scene over it
        clip = findClipById(spatialEditor->clipId());
        if (!scene(clip) || !under(clip)) {
            const ProjectClip* here = nullptr;
            for (const auto& track : Project::instance().getTracks()) {
                if (track.type != TimelineTrackType::Video || track.hidden) continue;
                for (const auto& c : track.clips) if (scene(&c) && under(&c)) here = &c;
            }
            if (here) clip = here;
            else if (!scene(clip)) clip = nullptr;
        }
    }
    if (!clip) {
        if (spatialEditor->open()) spatialEditor->setClip({}, {}, sequenceFrameSize());
        return;
    }
    spatialEditor->setClip(QString::fromStdString(clip->id), clip->generatorSettings, sequenceFrameSize());
    const double at = std::clamp(currentPlayhead, clip->timelineStart, clip->timelineStart + std::max(0.0, clip->sourceDuration - 1e-4));
    const auto clock = clip->generatorTimeAt(at);
    SpatialEditor::Shot shot;
    const auto footage = spatialFootageAt(*clip, at);
    shot.time = clock.position;
    shot.length = clock.duration;
    shot.fps = sequenceFrameRate();
    shot.playing = isPlaying;
    if (footage.clip) {
        const std::string key = footage.clip->mediaId.empty() ? footage.clip->id : footage.clip->mediaId;
        shot.media = QString::fromStdString(footage.clip->filePath);
        shot.time = footage.time;
        shot.rect = footage.rect;
        shot.fps = VideoEngine::instance().getFps(key);
        const double from = std::max(clip->timelineStart, footage.clip->timelineStart);
        const double to = std::min(clip->timelineStart + clip->sourceDuration, footage.clip->timelineStart + footage.clip->sourceDuration);
        const double a = pictureSourceTime(*footage.clip, from), b = pictureSourceTime(*footage.clip, to);
        shot.start = std::min(a, b);
        shot.length = std::abs(b - a);
    }
    spatialEditor->setMoment(clock.position, clock.duration, shot);
}

void MainWindow::onSpatialEdited(const QJsonObject& settings, const QString& what, int gesture) {
    auto& tracks = Project::instance().getTracks();
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            if (clip.id != spatialEditor->clipId().toStdString()) continue;
            if (track.locked) {
                statusBar()->showMessage("The scene's track is locked. Unlock it to change the scene.", 3000);
                refreshSpatialEditor();
                return;
            }
            const bool same = gesture == lastSpatialGesture && what == lastSpatialWhat && spatialEditCounter == editCounter;
            const std::string id = clip.id;
            if (!same) AppState::instance().pushUndoState(what);
            lastSpatialGesture = gesture;
            lastSpatialWhat = what;
            spatialEditCounter = editCounter;
            // the snapshot can move the clips
            if (auto* mine = const_cast<ProjectClip*>(findClipById(QString::fromStdString(id)))) mine->generatorSettings = settings;
            onTimelineScrubbed(currentPlayhead);
            return;
        }
    }
}
