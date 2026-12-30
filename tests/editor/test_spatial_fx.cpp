#include "editor_harness.h"

#include "core/project.h"
#include "engine/generators.h"
#include "engine/videodecoder.h"
#include "spatial/renderer.h"
#include "spatial/scene.h"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFileDialog>
#include <QFileInfo>
#include <QImage>
#include <QLineEdit>
#include <QPushButton>

#include <cmath>
#include <cstdio>

using namespace Spatial;

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (ok) return;
    ++failures;
    std::printf("[FAIL] Spatial FX: %s\n", what);
    std::fflush(stdout);
}

ProjectClip* sceneClip() {
    for (auto& track : Project::instance().getTracks()) {
        for (auto& clip : track.clips) if (clip.generator == Generators::kSpatial) return &clip;
    }
    return nullptr;
}

void exportTo(EditorHarness& h, const QString& path) {
    h.setDialogHandler([path](QWidget* modal) {
        if (auto* files = qobject_cast<QFileDialog*>(modal)) {
            files->setDirectory(QFileInfo(path).absolutePath());
            if (auto* name = files->findChild<QLineEdit*>("fileNameEdit")) name->setText(QFileInfo(path).fileName());
            QMetaObject::invokeMethod(files, "accept", Qt::QueuedConnection);
            return true;
        }
        auto* dialog = qobject_cast<QDialog*>(modal);
        auto* choose = dialog ? dialog->findChild<QPushButton*>("chooseExportDestination") : nullptr;
        if (!choose) return false;
        if (auto* encoder = dialog->findChild<QComboBox*>("exportEncoder")) encoder->setCurrentIndex(encoder->findText("x264", Qt::MatchContains));
        choose->click();
        return true;
    });
    h.setDialogPolicy(EditorHarness::DialogPolicy::Accept);
    h.exportVideo();
    h.setDialogHandler({});
    h.setDialogPolicy(EditorHarness::DialogPolicy::Discard);
}

// middle of the colour the test paints its object with, 0..1 from the left.
// one the test pattern doesnt have
double pink(const uint8_t* rgb, int width, int height) {
    double sum = 0;
    int count = 0;
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        const uint8_t* p = rgb + (size_t(y) * width + x) * 3;
        if (std::abs(p[0] - 200) > 14 || std::abs(p[1] - 90) > 14 || std::abs(p[2] - 160) > 14) continue;
        sum += x + 0.5;
        ++count;
    }
    return count > 60 ? sum / count / width : -1;
}

double pink(const QImage& image) {
    const QImage rgb = image.convertToFormat(QImage::Format_RGB888);
    std::vector<uint8_t> packed(size_t(rgb.width()) * rgb.height() * 3);
    for (int y = 0; y < rgb.height(); ++y) std::copy_n(rgb.constScanLine(y), rgb.width() * 3, packed.data() + size_t(y) * rgb.width() * 3);
    return packed.empty() ? -1 : pink(packed.data(), rgb.width(), rgb.height());
}

void testLayer(EditorHarness& h, const QString& dir) {
    auto* add = h.window().findChild<QAction*>("newSpatialAction");
    check(add != nullptr, "file > new has a 3d scene");
    if (!add) return;
    h.scrub(1.0);
    add->trigger();
    ProjectClip* clip = sceneClip();
    check(clip && std::abs(clip->timelineStart) < 1e-6 && std::abs(clip->sourceDuration - 3.0) < 1e-6, "the scene covers the shot under the playhead");
    if (!clip) return;

    Scene scene = Scene::starter();
    Object& card = scene.add(ObjectType::Mesh, "plane", "Card");
    const QString id = card.id;
    card.shading = Shading::Unlit;
    card.values[Red] = 200 / 255.0;
    card.values[Green] = 90 / 255.0;
    card.values[Blue] = 160 / 255.0;
    card.values[PositionY] = 1.2;
    card.setAnimated(PositionX, true, 0);
    card.set(PositionX, -2.0, 0.0);
    card.set(PositionX, 2.0, 3.0);
    clip->generatorSettings = scene.toJson();
    const auto expected = [&](double time) {
        const double aspect = 640.0 / 360;
        const QMatrix4x4 all = projection(scene.fov(time), aspect, QRectF(0, 0, 1, 1)) * scene.cameraPose(time, time).inverted();
        return all.map(scene.find(id)->position(time)).x() / 2.0 + 0.5;
    };
    for (const double t : {0.5, 2.0, 1.0}) {
        QString error;
        const QString path = dir + "/spatial-frame.png";
        h.scrub(t);
        check(h.exportFrameTo(path, &error), "export a still with a 3d scene");
        const QImage picture(path);
        check(std::abs(pink(picture) - expected(t)) < 0.01, "the object is where the scene puts it");
        const int corner = qGreen(picture.pixel(320, 20)) + qRed(picture.pixel(320, 20)) + qBlue(picture.pixel(320, 20));
        check(corner > 30, "the footage shows around it");
    }

    const QString path = dir + "/spatial.json";
    const QJsonObject before = Project::instance().toJson();
    check(h.saveProjectTo(path) && h.openProject(path) && Project::instance().toJson() == before, "a scene survives saving and reopening");

    const QString movie = dir + "/spatial.mp4";
    exportTo(h, movie);
    VideoDecoder decoder;
    check(decoder.openFile(movie.toStdString(), false, false), "the export opens");
    int wrong = 0, seen = 0;
    for (int i = 0; i < 90; i += 7) {
        DecodedVideoFrame frame;
        if (!decoder.decodeFrameAt((i + 0.25) / 30.0, frame) || frame.rgbData.empty()) {
            ++wrong;
            continue;
        }
        const double at = pink(frame.rgbData.data(), frame.width, frame.height);
        if (std::abs(at - expected(i / 30.0)) > 0.0035) std::printf("info: frame %d at %.4f, wanted %.4f\n", i, at, expected(i / 30.0));
        // one frame of travel is about 0.005
        if (std::abs(at - expected(i / 30.0)) > 0.0035) ++wrong;
        ++seen;
    }
    if (wrong) std::printf("info: %d of %d exported frames are off\n", wrong, seen);
    check(wrong == 0 && seen == 13, "every exported frame has the object of its own time");
}

} // namespace

int testSpatialFx(EditorHarness& h, const QString& dir) {
    failures = 0;
    QString why;
    if (!Renderer::available(&why)) {
        std::printf("[SKIP] Spatial FX: %s\n", qPrintable(why));
        return 0;
    }
    testLayer(h, dir);
    return failures;
}
