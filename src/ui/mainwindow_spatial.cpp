#include "mainwindow.h"
#include "engine/generators.h"
#include "spatial/mesh.h"
#include "spatial/renderer.h"

#include <QStatusBar>

#include <algorithm>
#include <cmath>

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
            if (object.hidden || object.geometry != "asset" || Spatial::meshFor(object, &problem)) continue;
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
    const bool still = !scene->animated();
    for (auto it = spatialPictures.begin(); it != spatialPictures.end(); ++it) {
        if (it->size != next.size || it->draft != next.draft || it->rect != next.rect || it->footage != next.footage || it->depth != next.depth ||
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
    next.picture = Spatial::Renderer::renderLayer(request, time);
    if (!next.picture) {
        if (preparingExportFrame) exportLayerError = QString("The graphics card could not draw %1.").arg(QString::fromStdString(clip.name));
        return nullptr;
    }
    spatialPictures.push_front(std::move(next));
    while (spatialPictures.size() > 4) spatialPictures.pop_back();
    return spatialPictures.front().picture;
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
