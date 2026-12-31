#include "ui/spatial/footagepage.h"

#include "spatial/lightmatch.h"
#include "spatial/mesh.h"
#include "spatial/planepose.h"
#include "ui/editorcontrols.h"
#include "ui/spatial/spatialviewport.h"
#include "ui/thememanager.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QListWidget>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

using namespace Spatial;

namespace {
constexpr int kDetails[3] = {294, 518, 742};
constexpr qint64 kCacheLimit = qint64(6) << 30;
}

FootagePage::FootagePage(SpatialEditor* e, SpatialViewport* v, QWidget* parent) : QWidget(parent), editor(e), view(v), job(new SpatialTask(this)), depthModels(new DepthModels(this)) {
    setObjectName("spatialFootage");
    form = new QFormLayout(this);
    form->setContentsMargins(UiMetrics::tight, UiMetrics::tight, UiMetrics::tight, UiMetrics::inset);
    form->setHorizontalSpacing(UiMetrics::gap);
    form->setVerticalSpacing(3);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    // always in the same place, whatever is running
    status = new QLabel(this);
    status->setObjectName("spatialStatus");
    status->setWordWrap(true);
    status->setProperty("zRole", "hint");
    form->addRow(status);
    auto* host = new QWidget(this);
    auto* row = new QHBoxLayout(host);
    row->setContentsMargins(0, 0, 0, 0);
    bar = new QProgressBar(host);
    bar->setObjectName("spatialProgress");
    bar->setRange(0, 1000);
    bar->setTextVisible(false);
    bar->setMaximumHeight(8);
    row->addWidget(bar, 1);
    stopButton = new QPushButton("Cancel", host);
    stopButton->setObjectName("spatialCancel");
    stopButton->setProperty("zRole", "compact");
    connect(stopButton, &QPushButton::clicked, this, [this] {
        job->cancel();
        status->setText("Stopping…");
    });
    row->addWidget(stopButton);
    form->addRow(host);
    host->hide();
    connect(job, &SpatialTask::changed, this, [this, host] {
        host->setVisible(job->running());
        bar->setValue(0);
        sync();
    });
    connect(job, &SpatialTask::progressed, this, [this](double at, const QString& what) {
        if (!job->running()) return;
        bar->setValue(int(at * 1000));
        status->setText(QString("%1  %2%").arg(what).arg(int(at * 100)));
    });

    auto* idle = new QTimer(this);
    idle->setSingleShot(true);
    connect(idle, &QTimer::timeout, this, [this] { if (!job->running()) SpatialJobs::releaseModels(); });
    connect(job, &SpatialTask::changed, idle, [this, idle] {
        if (job->running()) idle->stop();
        else idle->start(60000);
    });

    buildDepth();
    buildSurfaces();
    buildCamera();
    buildGeometry();
    connect(view, &SpatialViewport::changed, this, &FootagePage::sync);
    connect(editor, &SpatialEditor::selectionChanged, this, &FootagePage::sync);
    connect(editor, &SpatialEditor::sceneChanged, this, &FootagePage::sync);
    connect(editor, &SpatialEditor::momentChanged, this, &FootagePage::sync);
    connect(editor, &SpatialEditor::depthChanged, this, &FootagePage::sync);
    connect(depthModels, &DepthModels::changed, this, &FootagePage::fillModels);
    fillModels();
    sync();
}

// a model that outlives the graphics runtime takes the process down with it
FootagePage::~FootagePage() {
    delete std::exchange(job, nullptr);
    SpatialJobs::releaseModels();
}

void FootagePage::say(const QString& text) {
    status->setText(text);
    emit editor->message(text);
}

void FootagePage::section(const QString& title) {
    auto* label = new QLabel(title, this);
    label->setProperty("zRole", "section");
    label->setContentsMargins(0, UiMetrics::inset, 0, 0);
    form->addRow(label);
}

void FootagePage::number(const QString& label, const char* name, const std::function<double(const Scene&)>& get, const std::function<void(Scene&, double)>& put,
                         double low, double high, double step, int decimals, const QString& tip) {
    auto* box = new FocusWheel<QDoubleSpinBox>(this);
    box->setObjectName(name);
    box->setAccessibleName(label);
    box->setRange(low, high);
    box->setSingleStep(step);
    box->setDecimals(decimals);
    box->setKeyboardTracking(false);
    box->setButtonSymbols(QAbstractSpinBox::NoButtons);
    box->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    box->setToolTip(tip);
    connect(box, &QDoubleSpinBox::valueChanged, this, [this, put, label](double value) {
        if (!updating) editor->edit(QString("Change %1").arg(label.toLower()), [&](Scene& s) { put(s, value); });
    });
    connect(box, &QAbstractSpinBox::editingFinished, editor, &SpatialEditor::finishGesture);
    updates.push_back([this, box, get] { box->setValue(get(editor->scene())); });
    form->addRow(label, box);
}

void FootagePage::toggle(const QString& label, const char* name, const std::function<bool(const Scene&)>& get, const std::function<void(Scene&, bool)>& put, const QString& tip) {
    auto* box = new QCheckBox(label, this);
    box->setObjectName(name);
    box->setToolTip(tip);
    connect(box, &QCheckBox::toggled, this, [this, put, label](bool on) {
        if (updating) return;
        editor->finishGesture();
        editor->edit(label, [&](Scene& s) { put(s, on); });
    });
    updates.push_back([this, box, get] { box->setChecked(get(editor->scene())); });
    form->addRow(box);
}

QComboBox* FootagePage::choice(const QString& label, const char* name, const QStringList& items, const std::function<int(const Scene&)>& get,
                               const std::function<void(Scene&, int)>& put, const QString& tip) {
    auto* box = new FocusWheel<QComboBox>(this);
    box->setObjectName(name);
    box->addItems(items);
    box->setToolTip(tip);
    box->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(box, &QComboBox::activated, this, [this, put, label](int i) {
        editor->finishGesture();
        editor->edit(QString("Change %1").arg(label.toLower()), [&](Scene& s) { put(s, i); });
    });
    updates.push_back([this, box, get] { box->setCurrentIndex(get(editor->scene())); });
    form->addRow(label, box);
    return box;
}

QPushButton* FootagePage::action(const QString& text, const char* name, const QString& tip, const std::function<void()>& run) {
    auto* button = new QPushButton(text, this);
    button->setObjectName(name);
    button->setToolTip(tip);
    button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(button, &QPushButton::clicked, this, run);
    needShot.push_back(button);
    return button;
}

QString FootagePage::flavour(const DepthSettings& d) {
    return QString("%1|%2|%3|%4|%5").arg(QFileInfo(d.model).fileName()).arg(d.detail).arg(d.refineEdges).arg(d.smoothing, 0, 'f', 2).arg(d.interval, 0, 'f', 3);
}

void FootagePage::fillModels() {
    updating = true;
    modelBox->clear();
    for (const QString& path : depthModels->installed()) modelBox->addItem(DepthModels::label(path), QFileInfo(path).fileName());
    if (!modelBox->count()) modelBox->addItem("None installed");
    updating = false;
    sync();
}

void FootagePage::buildDepth() {
    section("DEPTH");
    auto* host = new QWidget(this);
    auto* row = new QHBoxLayout(host);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(3);
    modelBox = new FocusWheel<QComboBox>(host);
    modelBox->setObjectName("depthModel");
    modelBox->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(modelBox, &QComboBox::activated, this, [this](int i) {
        const QString name = modelBox->itemData(i).toString();
        editor->finishGesture();
        if (!name.isEmpty()) editor->edit("Change depth model", [&](Scene& s) { s.depth.model = name; });
    });
    updates.push_back([this] { modelBox->setCurrentIndex(std::max(0, modelBox->findData(QFileInfo(depthModels->pick(editor->scene().depth.model)).fileName()))); });
    row->addWidget(modelBox, 1);
    auto* manage = new QPushButton("Models…", host);
    manage->setObjectName("depthManage");
    manage->setProperty("zRole", "compact");
    manage->setToolTip("Get a depth model, add your own, or choose what it runs on");
    connect(manage, &QPushButton::clicked, this, [this] {
        const QString path = depthModels->manage(this, editor->scene().depth.model);
        if (path.isEmpty()) return;
        editor->finishGesture();
        editor->edit("Change depth model", [&](Scene& s) { s.depth.model = QFileInfo(path).fileName(); });
    });
    row->addWidget(manage);
    form->addRow("Model", host);
    choice("Detail", "depthDetail", {"Fast", "Balanced", "Fine"},
           [](const Scene& s) { return s.depth.detail <= 400 ? 0 : s.depth.detail <= 600 ? 1 : 2; },
           [](Scene& s, int i) { s.depth.detail = kDetails[std::clamp(i, 0, 2)]; }, "How large the picture is that the network looks at");
    choice("Maps", "depthInterval", {"Every frame", "Every second frame", "Five a second"},
           [](const Scene& s) { return s.depth.interval <= 0 ? 0 : s.depth.interval < 0.15 ? 1 : 2; },
           [this](Scene& s, int i) { s.depth.interval = i == 0 ? 0 : i == 1 ? 2.0 / std::max(1.0, editor->shot().fps) : 0.2; }, "Fewer maps are quicker to make, but edges lag behind");
    toggle("Sharpen edges with the picture", "depthRefine", [](const Scene& s) { return s.depth.refineEdges; }, [](Scene& s, bool on) { s.depth.refineEdges = on; });
    number("Smoothing", "depthSmoothing", [](const Scene& s) { return s.depth.smoothing; }, [](Scene& s, double v) { s.depth.smoothing = v; }, 0, 1, 0.1, 2,
           "Holds still parts of the shot steady from frame to frame");

    auto* buttons = new QWidget(this);
    auto* line = new QHBoxLayout(buttons);
    line->setContentsMargins(0, 0, 0, 0);
    line->setSpacing(3);
    wholeButton = action("Make Depth Maps", "depthWhole", "Works out how far away everything in the shot is, frame by frame", [this] { makeDepth(false); });
    wholeButton->setProperty("zRole", "secondary");
    frameButton = action("This Frame", "depthFrame", "Only the frame at the playhead, to try the settings", [this] { makeDepth(true); });
    line->addWidget(wholeButton, 2);
    line->addWidget(frameButton, 1);
    form->addRow(buttons);
    depthState = new QLabel(this);
    depthState->setObjectName("depthState");
    depthState->setWordWrap(true);
    depthState->setProperty("zRole", "hint");
    form->addRow(depthState);
    auto* show = new FocusWheel<QComboBox>(this);
    show->setObjectName("depthShow");
    show->addItems({"The footage", "Depth in grey", "Depth in color"});
    show->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    show->setToolTip("Only for looking at it in the viewport, it isn't exported");
    connect(show, &QComboBox::activated, this, [this](int i) {
        if (i) view->setLook(SpatialViewport::Look::Camera);
        view->setDepthShown(i);
    });
    form->addRow("Show", show);

    toggle("Footage hides what is behind it", "depthEnabled", [](const Scene& s) { return s.depth.enabled; }, [](Scene& s, bool on) { s.depth.enabled = on; });
    choice("Scanned people", "depthSubjects", {"Like the rest of the footage", "Keep them whole", "Only they hide things"},
           [](const Scene& s) { return int(s.depth.subjects); }, [](Scene& s, int i) { s.depth.subjects = DepthSettings::Subjects(std::clamp(i, 0, 2)); },
           "Uses what a scan in Detect found in the clip below. Each one is in front of an object or behind it, never cut in half");
    number("Nearest", "depthNear", [](const Scene& s) { return s.depth.nearest; }, [](Scene& s, double v) { s.depth.nearest = std::min(v, s.depth.farthest - 0.01); }, 0.02, 100000, 0.1, 2,
           "How far away the closest things are, in scene units. A depth map only knows nearer and farther");
    number("Farthest", "depthFar", [](const Scene& s) { return s.depth.farthest; }, [](Scene& s, double v) { s.depth.farthest = std::max(v, s.depth.nearest + 0.01); }, 0.03, 100000, 1, 2);
    number("Cut far end", "depthLow", [](const Scene& s) { return s.depth.low; }, [](Scene& s, double v) { s.depth.low = std::min(v, s.depth.high - 0.01); }, 0, 0.99, 0.01, 2,
           "Everything below this counts as farthest");
    number("Cut near end", "depthHigh", [](const Scene& s) { return s.depth.high; }, [](Scene& s, double v) { s.depth.high = std::max(v, s.depth.low + 0.01); }, 0.01, 1, 0.01, 2,
           "Everything above this counts as nearest");
    number("Curve", "depthGamma", [](const Scene& s) { return s.depth.gamma; }, [](Scene& s, double v) { s.depth.gamma = v; }, 0.1, 10, 0.1, 2, "Bends the depth between the two ends");
    number("Shift", "depthBias", [](const Scene& s) { return s.depth.bias; }, [](Scene& s, double v) { s.depth.bias = v; }, -1000, 1000, 0.1, 2, "Pushes all of the footage away, or closer below zero");
    number("Edge softness", "depthSoftness", [](const Scene& s) { return s.depth.softness; }, [](Scene& s, double v) { s.depth.softness = v; }, 0, 0.5, 0.01, 3);
    toggle("Freeze this frame's map", "depthFreeze", [](const Scene& s) { return s.depth.frozen.has_value(); },
           [this](Scene& s, bool on) { s.depth.frozen = on ? std::optional(editor->shot().time) : std::nullopt; }, "Uses the map of this frame for the whole shot. For a camera that stands still");

    section("LIGHT");
    form->addRow(action("Match Light to This Frame", "lightMatch", "Takes the colors of the sky, the ground and the sun from the picture. A start to work from", [this] { matchLight(); }));

    section("FOOTAGE EFFECT");
    choice("Effect", "footageEffect", {"None", "Depth blur", "Depth displacement", "Depth in grey", "Depth in color"},
           [](const Scene& s) { return int(s.footage); }, [](Scene& s, int i) { s.footage = FootageEffect(i); },
           "The scene draws the footage itself, without the effects on the clip below");
    number("Amount", "footageAmount", [](const Scene& s) { return s.footageAmount; }, [](Scene& s, double v) { s.footageAmount = v; }, 0, 1, 0.05, 2);
    number("Focus distance", "footageFocus", [](const Scene& s) { return s.focus; }, [](Scene& s, double v) { s.focus = v; }, 0.05, 100000, 0.25, 2, "What stays sharp, or in place");
}

void FootagePage::makeDepth(bool single) {
    const auto& shot = editor->shot();
    if (!editor->open() || shot.media.isEmpty()) {
        say("Put the scene over a video clip first.");
        return;
    }
    if (job->running()) return;
    QString model = depthModels->pick(editor->scene().depth.model);
    if (model.isEmpty()) {
        model = depthModels->manage(this, {});
        if (model.isEmpty()) {
            say("Depth maps need a depth model. Get one under Models.");
            return;
        }
    }
    editor->finishGesture();
    editor->edit("Make depth maps", [&](Scene& s) {
        s.depth.model = QFileInfo(model).fileName();
        s.depth.maps = flavour(s.depth);
    });
    const DepthSettings& d = editor->scene().depth;
    SpatialJobs::DepthJob work;
    work.media = shot.media;
    work.model = model;
    work.backend = depthModels->backend();
    work.detail = d.detail;
    work.single = single;
    work.start = single ? shot.time : shot.start;
    work.end = shot.start + shot.length;
    work.interval = d.interval;
    work.line.refineEdges = d.refineEdges;
    work.line.smoothing = d.smoothing;
    work.flavour = d.maps;
    job->start([this, work](const SpatialJobs::Progress& progress) -> std::function<void()> {
        DepthStore::trim(kCacheLimit);
        const auto out = SpatialJobs::estimateDepth(work, progress);
        return [this, out, work] {
            if (out.cancelled) say(QString("Stopped. %1 maps are done.").arg(out.frames));
            else if (!out.error.isEmpty()) say(out.error);
            else if (work.single) say(QString("Depth map made on %1.").arg(out.device));
            else say(QString("%1 depth maps made on %2, %3 ms each.").arg(out.frames).arg(out.device).arg(out.msPerFrame, 0, 'f', 0));
            emit editor->depthChanged();
        };
    });
}

QWidget* FootagePage::rowOf(const std::vector<QWidget*>& widgets) {
    auto* host = new QWidget(this);
    auto* row = new QHBoxLayout(host);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(3);
    for (QWidget* w : widgets) row->addWidget(w, 1);
    form->addRow(host);
    return host;
}

void FootagePage::buildSurfaces() {
    section("SURFACES");
    surfaces = new QListWidget(this);
    surfaces->setObjectName("surfaceList");
    surfaces->setMaximumHeight(84);
    surfaces->setToolTip("Flat things in the shot. Objects can be attached to them on the Object page. Double-click to rename");
    connect(surfaces, &QListWidget::currentRowChanged, this, [this] { if (!updating) sync(); });
    connect(surfaces, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
        if (updating) return;
        const QString id = item->data(Qt::UserRole).toString(), name = item->text().section(QStringLiteral("  ·  "), 0, 0).trimmed();
        editor->finishGesture();
        // the list is filled again by this, let the edit widget go first
        QMetaObject::invokeMethod(this, [this, id, name] {
            editor->edit("Rename surface", [&](Scene& s) { if (SurfaceTrack* t = s.track(id); t && !name.isEmpty()) t->name = name; });
            sync();
        }, Qt::QueuedConnection);
    });
    form->addRow(surfaces);
    markButton = action("Mark a Surface", "surfaceMark", "Puts four corners over the footage. Drag them onto a wall, a screen, a table", [this] {
        if (view->placingCorners()) {
            view->endCorners();
            fixing.clear();
            say({});
        } else {
            markSurface();
        }
    });
    keepButton = action("Track It", "surfaceKeep", "Takes the corners as they are and follows them through the shot", [this] { keepSurface(true); });
    keepButton->setProperty("zRole", "secondary");
    auto* find = action("Find Them", "surfaceFind", "Looks for floors and walls in the depth map of this frame", [this] { findSurfaces(); });
    needDepth.push_back(find);
    rowOf({markButton, keepButton, find});
    trackButton = action("Track Again", "surfaceTrack", "Follows the selected surface from this frame in both directions, up to frames set by hand", [this] { trackSurface(currentSurface(), true); });
    fixButton = action("Fix Here", "surfaceFix", "Move the corners of the selected surface on this frame. The frames around follow along", [this] { fixSurface(); });
    dropButton = action("Delete", "surfaceDelete", "Forgets the selected surface. What is attached to it stays where it is", [this] {
        const QString id = currentSurface();
        editor->finishGesture();
        editor->edit("Delete surface", [&](Scene& s) {
            for (Object& o : s.objects) {
                if (o.track != id) continue;
                const QMatrix4x4 world = s.placement(o, editor->time(), editor->shot().time);
                o.track.clear();
                applyMatrix(o, s.parentWorld(o, editor->time(), editor->shot().time).inverted() * world, editor->time());
            }
            std::erase_if(s.tracks, [&](const SurfaceTrack& t) { return t.id == id; });
        });
    });
    rowOf({trackButton, fixButton, dropButton});
    number("Width", "surfaceWidth", [this](const Scene& s) {
        const SurfaceTrack* t = s.track(currentSurface());
        return t ? t->width : 2.0;
    }, [this](Scene& s, double v) { s.setSurfaceWidth(currentSurface(), v); }, 0.01, 10000, 0.1, 2,
           "How wide the selected surface really is. It sets how far away it stands");
}

QString FootagePage::currentSurface() const {
    const auto* item = surfaces ? surfaces->currentItem() : nullptr;
    return item ? item->data(Qt::UserRole).toString() : QString();
}

void FootagePage::markSurface() {
    fixing.clear();
    view->beginCorners({QPointF(0.35, 0.35), QPointF(0.65, 0.35), QPointF(0.65, 0.65), QPointF(0.35, 0.65)});
    say("Drag the corners onto the surface, then press Track It.");
}

void FootagePage::fixSurface() {
    const SurfaceTrack* t = editor->scene().track(currentSurface());
    if (!t || t->frames.empty()) return;
    fixing = t->id;
    view->beginCorners(t->cornersAt(editor->shot().time));
    say("Move the corners back into place, then press Track It.");
}

void FootagePage::keepSurface(bool track) {
    if (!view->placingCorners()) return;
    const auto corners = view->cornerPoints();
    view->endCorners();
    const auto& shot = editor->shot();
    editor->finishGesture();
    if (!fixing.isEmpty()) {
        const QString id = std::exchange(fixing, QString());
        editor->edit("Fix surface", [&](Scene& s) { if (SurfaceTrack* t = s.track(id)) t->correct(shot.time, corners); });
        say("The surface is fixed here. Track again to follow it from this frame.");
        return;
    }
    const Scene& scene = editor->scene();
    const double aspect = shot.rect.width() * editor->canvas().width() / std::max(1.0, shot.rect.height() * editor->canvas().height());
    SurfaceTrack t;
    t.id = newId();
    t.source = shot.media;
    t.footageAspect = aspect;
    const bool solved = scene.solve.enabled && !scene.solve.empty();
    const auto shape = PlanePose::estimateShape(corners, scene.fov(editor->time()), aspect);
    // the scene camera decides how it is drawn, so it has to be the same lens
    t.fov = scene.fov(editor->time());
    t.aspect = std::clamp(shape.aspect, 0.05, 20.0);
    SurfaceFrame f;
    f.time = shot.time;
    f.corners = corners;
    f.manual = true;
    t.frames.push_back(f);
    const auto map = editor->depthMap ? editor->depthMap() : nullptr;
    if (map) {
        // as wide as it has to be to stand where the depth map has it
        QPointF middle;
        for (const QPointF& c : corners) middle += c / 4;
        const double wanted = scene.depth.distance(map->sample(middle.x(), middle.y()));
        if (const auto pose = t.poseAt(shot.time)) t.width = std::clamp(t.width * wanted / std::max(0.01, double(-pose->column(3).z())), 0.01, 10000.0);
    }
    const bool lens = shape.fovFromPerspective && !solved && scene.camera() && !scene.camera()->animated(Fov) && scene.tracks.empty();
    QString plane;
    editor->edit("Add surface", [&](Scene& s) {
        QStringList taken;
        for (const SurfaceTrack& other : s.tracks) taken << other.name;
        for (int n = 1; t.name.isEmpty() || taken.contains(t.name); ++n) t.name = QString("Surface %1").arg(n);
        if (lens) {
            // the perspective of the first surface tells what lens it was filmed with
            s.find(s.camera()->id)->values[Fov] = shape.fov;
            t.fov = shape.fov;
            t.aspect = std::clamp(shape.aspect, 0.05, 20.0);
        }
        s.tracks.push_back(t);
        Object& o = s.add(ObjectType::Mesh, "plane", t.name);
        plane = o.id;
        o.track = t.id;
        o.shading = Shading::Unlit;
        o.occluded = false;
        o.castShadow = false;
        o.values[Red] = 1.0;
        o.values[Green] = 0.35;
        o.values[Blue] = 0.55;
        o.values[Opacity] = 0.45;
        o.values[ScaleX] = t.width;
        o.values[ScaleY] = t.width / t.aspect;
    });
    editor->select({plane});
    sync();
    for (int i = 0; i < surfaces->count(); ++i) if (surfaces->item(i)->data(Qt::UserRole).toString() == t.id) surfaces->setCurrentRow(i);
    if (track) trackSurface(t.id, true);
}

void FootagePage::trackSurface(const QString& id, bool backwards) {
    const auto& shot = editor->shot();
    const SurfaceTrack* t = editor->scene().track(id);
    if (!t || t->frames.empty() || job->running()) return;
    SpatialJobs::SurfaceJob work;
    work.media = shot.media;
    work.time = shot.time;
    work.start = shot.start;
    work.end = shot.start + shot.length;
    work.backwards = backwards;
    work.from.time = shot.time;
    work.from.corners = t->cornersAt(shot.time);
    // frames set by hand stay, the tracker fills what is between them
    for (const SurfaceFrame& f : t->frames) {
        if (!f.manual) continue;
        if (f.time < shot.time - 0.004) work.start = std::max(work.start, f.time + 0.004);
        if (f.time > shot.time + 0.004) work.end = std::min(work.end, f.time - 0.004);
    }
    const QString clip = editor->clipId();
    job->start([this, work, id, clip](const SpatialJobs::Progress& progress) -> std::function<void()> {
        const auto out = SpatialJobs::trackSurface(work, progress);
        return [this, out, work, id, clip] {
            if (!out.error.isEmpty()) {
                say(out.error);
                return;
            }
            if (editor->clipId() != clip || !editor->scene().track(id)) return;
            editor->finishGesture();
            bool carried = false;
            editor->edit("Track surface", [&](Scene& s) {
                SurfaceTrack* t = s.track(id);
                const double from = out.track.front().time - 0.004, to = out.track.back().time + 0.004;
                std::erase_if(t->frames, [&](const SurfaceFrame& f) { return (f.time >= from && f.time <= to) || (!f.manual && f.time >= work.start - 0.01 && f.time <= work.end + 0.01); });
                t->frames.insert(t->frames.end(), out.track.begin(), out.track.end());
                std::sort(t->frames.begin(), t->frames.end(), [](const SurfaceFrame& a, const SurfaceFrame& b) { return a.time < b.time; });
                const bool weak = std::any_of(t->frames.begin(), t->frames.end(), [](const SurfaceFrame& f) { return !f.manual && f.confidence < 0.65f; });
                const double was = t->width;
                carried = !out.cancelled && (out.lostAt >= 0 || weak) && s.solve.enabled && Solver::carry(s.solve, *t, work.start, work.end);
                if (carried) {
                    const double wide = std::exchange(t->width, was);
                    s.setSurfaceWidth(id, wide);
                }
            });
            if (out.cancelled) say(QString("Stopped after %1 frames.").arg(out.frames));
            else if (carried) say(QString("The surface was followed over %1 frames. Where it was hard to see it goes along with the solved camera.").arg(editor->scene().track(id)->frames.size()));
            else if (out.lostAt >= 0) say(QString("The surface was lost at %1 s. Go there, press Fix Here, and track again.").arg(out.lostAt, 0, 'f', 2));
            else say(QString("The surface was followed over %1 frames.").arg(out.frames));
        };
    });
}

void FootagePage::findSurfaces() {
    const auto map = editor->depthMap ? editor->depthMap() : nullptr;
    const auto& shot = editor->shot();
    if (!map) {
        say("There is no depth map for this frame yet. Press This Frame above first.");
        return;
    }
    const Scene& scene = editor->scene();
    Reconstruct::View v;
    v.depth = map;
    v.pose = scene.cameraPose(editor->time(), shot.time);
    v.fov = scene.fov(editor->time());
    v.aspect = shot.rect.width() * editor->canvas().width() / std::max(1.0, shot.rect.height() * editor->canvas().height());
    v.range = scene.depth;
    const auto found = Reconstruct::flats(v, 4);
    if (found.empty()) {
        say("Nothing flat enough was found. Mark a surface by hand.");
        return;
    }
    const bool solved = scene.solve.enabled && !scene.solve.empty();
    QStringList made;
    editor->finishGesture();
    editor->edit("Find surfaces", [&](Scene& s) {
        for (const Reconstruct::Flat& flat : found) {
            QString name = flat.name;
            QStringList taken;
            for (const SurfaceTrack& t : s.tracks) taken << t.name;
            for (int n = 2; taken.contains(name); ++n) name = QString("%1 %2").arg(flat.name).arg(n);
            Object& o = s.add(ObjectType::Mesh, "plane", name);
            made << o.id;
            o.shading = Shading::ShadowCatcher;
            o.castShadow = false;
            if (solved) {
                // the camera is known, so it can stand in the scene by itself
                applyMatrix(o, flat.pose, editor->time());
            } else {
                SurfaceTrack t;
                t.id = newId();
                t.name = name;
                t.source = shot.media;
                t.fov = v.fov;
                t.footageAspect = v.aspect;
                t.aspect = std::max(0.01, flat.width / std::max(1e-6, flat.height));
                t.width = flat.width;
                SurfaceFrame f;
                f.time = shot.time;
                f.corners = flat.corners;
                f.manual = true;
                t.frames.push_back(f);
                o.track = t.id;
                s.tracks.push_back(t);
            }
            o.values[ScaleX] = flat.width;
            o.values[ScaleY] = flat.height;
        }
    });
    editor->select(made);
    say(QString("%1 found. They catch shadows, change that under Look on the Object page.").arg(found.size() == 1 ? QString("One surface was") : QString("%1 surfaces were").arg(found.size())));
}

void FootagePage::buildCamera() {
    section("CAMERA");
    pointsBox = new FocusWheel<QComboBox>(this);
    pointsBox->setObjectName("cameraPoints");
    pointsBox->addItems({"Few points", "Normal", "Many points"});
    pointsBox->setCurrentIndex(1);
    pointsBox->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    pointsBox->setToolTip("More points help with soft or busy footage and take longer");
    form->addRow("Tracking", pointsBox);
    lensBox = new FocusWheel<QDoubleSpinBox>(this);
    lensBox->setObjectName("cameraLens");
    lensBox->setRange(0, 120);
    lensBox->setDecimals(1);
    lensBox->setSuffix("°");
    lensBox->setSpecialValueText("Work it out");
    lensBox->setButtonSymbols(QAbstractSpinBox::NoButtons);
    lensBox->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    lensBox->setToolTip("The vertical field of view of the real lens when you know it, 0 to work it out");
    form->addRow("Lens", lensBox);
    auto* solve = action("Solve Camera", "cameraSolve", "Follows points through the shot and works out how the camera moved", [this] { solveCamera(); });
    solve->setProperty("zRole", "secondary");
    form->addRow(solve);
    cameraState = new QLabel(this);
    cameraState->setObjectName("cameraState");
    cameraState->setWordWrap(true);
    cameraState->setProperty("zRole", "hint");
    form->addRow(cameraState);
    toggle("Use the solved camera", "cameraUse", [](const Scene& s) { return s.solve.enabled; }, [](Scene& s, bool on) { s.solve.enabled = on; });
    auto* dots = new QCheckBox("Show its points", this);
    dots->setObjectName("cameraDots");
    dots->setChecked(true);
    dots->setToolTip("The points the solve is made of, in the viewport while nothing is selected");
    connect(dots, &QCheckBox::toggled, view, &SpatialViewport::setPointsShown);
    form->addRow(dots);
    auto* floor = action("Level the Floor", "cameraFloor", "Turns the scene so the largest level surface lies at height zero", [this] { levelFloor(); });
    auto* match = action("Match Depth", "cameraDepth", "Sets the distances of the depth maps from the solved points", [this] {
        Scene trial = editor->scene();
        const auto& shot = editor->shot();
        if (!SpatialJobs::rangeFromSolve(shot.media, trial, shot.start, shot.start + shot.length)) {
            say("The depth maps and the solved points don't agree well enough.");
            return;
        }
        editor->finishGesture();
        editor->edit("Match depth to camera", [&](Scene& s) { s.depth = trial.depth; });
        say(QString("The depth maps now reach from %1 to %2 units.").arg(trial.depth.nearest, 0, 'f', 1).arg(trial.depth.farthest, 0, 'f', 1));
    });
    auto* bake = action("To Keyframes", "cameraBake", "Copies the solve to the scene camera as keyframes, to change it by hand", [this] { bakeCamera(); });
    rowOf({floor, match, bake});
    needSolve = {floor, match, bake};
    needDepth.push_back(match);
    const auto part = [this](const QString& label, const char* name, double low, double high, double step, const std::function<double(const CameraSolve&)>& get,
                             const std::function<void(CameraSolve&, double)>& put, const QString& tip) {
        number(label, name, [get](const Scene& s) { return get(s.solve); }, [put](Scene& s, double v) { put(s.solve, v); }, low, high, step, 3, tip);
    };
    part("Scene size", "cameraScale", 0.0001, 10000, 0.05, [](const CameraSolve& c) { return c.scale; }, [](CameraSolve& c, double v) { c.scale = v; }, "Nobody can tell real sizes from pictures. Scales the path of the camera");
    part("Height", "cameraHeight", -10000, 10000, 0.1, [](const CameraSolve& c) { return double(c.offset.y()); }, [](CameraSolve& c, double v) { c.offset.setY(float(v)); }, "Lifts the camera over the floor");
    part("Tilt", "cameraTilt", -180, 180, 0.5, [](const CameraSolve& c) { return double(c.turn.x()); }, [](CameraSolve& c, double v) { c.turn.setX(float(v)); }, "Tips the whole solve forwards or back");
    part("Turn", "cameraTurn", -180, 180, 1, [](const CameraSolve& c) { return double(c.turn.y()); }, [](CameraSolve& c, double v) { c.turn.setY(float(v)); }, "Turns the whole solve around the upright axis");
    part("Roll", "cameraRoll", -180, 180, 0.5, [](const CameraSolve& c) { return double(c.turn.z()); }, [](CameraSolve& c, double v) { c.turn.setZ(float(v)); }, "Leans the whole solve to one side");
}

void FootagePage::solveCamera() {
    const auto& shot = editor->shot();
    if (!editor->open() || shot.media.isEmpty() || job->running()) return;
    SpatialJobs::CameraJob work;
    work.media = shot.media;
    work.start = shot.start;
    work.end = shot.start + shot.length;
    work.points = std::array{180, 350, 700}[size_t(std::clamp(pointsBox->currentIndex(), 0, 2))];
    work.options.fov = lensBox->value() >= 2 ? lensBox->value() : 0;
    const QString clip = editor->clipId();
    job->start([this, work, clip](const SpatialJobs::Progress& progress) -> std::function<void()> {
        auto out = SpatialJobs::solveCamera(work, progress);
        const bool floor = out.ok && !out.result.solve.rotationOnly && Solver::level(out.result.solve);
        return [this, out, work, clip, floor] {
            if (out.cancelled) {
                say("Stopped. The camera was not changed.");
                return;
            }
            if (!out.ok) {
                say(out.error);
                return;
            }
            if (editor->clipId() != clip) return;
            editor->finishGesture();
            bool matched = false;
            editor->edit("Solve camera", [&](Scene& s) {
                s.solve = out.result.solve;
                // everything has to agree about the lens
                for (SurfaceTrack& t : s.tracks) t.fov = s.solve.fov;
                matched = SpatialJobs::rangeFromSolve(work.media, s, work.start, work.end);
            });
            QString text = QString("Solved %1 frames, off by %2 pixels on average.").arg(out.frames).arg(out.result.solve.error, 0, 'f', 2);
            if (floor) text += " The floor is level.";
            if (matched) text += " The depth maps were matched to it.";
            if (!out.result.note.isEmpty()) text += ' ' + out.result.note;
            say(text);
            view->setLook(SpatialViewport::Look::Camera);
        };
    });
}

void FootagePage::levelFloor() {
    CameraSolve trial = editor->scene().solve;
    if (!Solver::level(trial)) {
        say("There is no level surface among the points. Use Tilt, Roll and Height.");
        return;
    }
    editor->finishGesture();
    editor->edit("Level the floor", [&](Scene& s) { s.solve = trial; });
    say("The floor lies at height zero now.");
}

void FootagePage::bakeCamera() {
    const double shift = editor->time() - editor->shot().time;
    editor->finishGesture();
    editor->edit("Camera to keyframes", [&](Scene& s) {
        if (s.solve.empty()) return;
        if (!s.camera()) s.activeCamera = s.add(ObjectType::Camera, {}, "Camera").id;
        s.activeCamera = s.camera()->id;
        const double fov = s.solve.fov;
        std::vector<std::pair<double, QMatrix4x4>> path;
        for (const Pose& p : s.solve.poses) path.push_back({p.time + shift, s.cameraPose(p.time + shift, p.time)});
        Object* eye = s.find(s.activeCamera);
        eye->parent.clear();
        eye->track.clear();
        for (int p = PositionX; p <= RotationZ; ++p) eye->curves[size_t(p)].clear();
        eye->values[Fov] = fov;
        QVector3D last;
        for (size_t i = 0; i < path.size(); ++i) {
            if (path[i].first < -0.001) continue;
            QVector3D angles = eulerOf(QQuaternion::fromRotationMatrix(path[i].second.normalMatrix()));
            // no jumps from 180 to -180 between two frames
            if (i) for (int k = 0; k < 3; ++k) angles[k] = last[k] + float(std::remainder(double(angles[k] - last[k]), 360.0));
            last = angles;
            for (int k = 0; k < 3; ++k) {
                eye->curves[size_t(PositionX + k)].insertKeyframe(path[i].first, path[i].second.column(3)[k]);
                eye->curves[size_t(RotationX + k)].insertKeyframe(path[i].first, angles[k]);
            }
        }
        s.solve.enabled = false;
    });
    say("The camera has the move as keyframes now. The solve is still there, switch it back on to return to it.");
}

void FootagePage::matchLight() {
    const auto frame = editor->footageFrame ? editor->footageFrame() : nullptr;
    if (!frame || frame->rgbData.empty()) {
        say("There is no footage under the scene here.");
        return;
    }
    QImage picture(frame->width, frame->height, QImage::Format_RGB888);
    const size_t row = size_t(frame->width) * 3;
    for (int y = 0; y < frame->height; ++y) std::copy_n(frame->rgbData.data() + size_t(frame->height - 1 - y) * row, row, picture.scanLine(y));
    const LightGuess guess = guessLight(picture);
    editor->finishGesture();
    editor->edit("Match light", [&](Scene& s) { applyLight(guess, s, editor->time()); });
    say("The light follows the colors of this frame now. Turn the sun until the shadows fall like the ones in the shot.");
}

void FootagePage::buildGeometry() {
    section("3D GEOMETRY");
    choice("From", "scanFrom", {"This frame, a guess", "The whole shot, needs a solved camera"}, [](const Scene& s) { return s.scan.whole ? 1 : 0; },
           [](Scene& s, int i) { s.scan.whole = i == 1; }, "One picture only gives a plausible shape. Several of a moving camera give a measured one, as good as the solve");
    choice("Detail", "scanDetail", {"Rough", "Medium", "Fine", "Finest"}, [](const Scene& s) { return s.scan.detail; }, [](Scene& s, int i) { s.scan.detail = i; });
    number("Cleaning", "scanCleaning", [](const Scene& s) { return s.scan.cleaning; }, [](Scene& s, double v) { s.scan.cleaning = v; }, 0, 1, 0.1, 2, "Throws away stray points and edges that belong to nothing");
    number("Smoothing", "scanSmoothing", [](const Scene& s) { return s.scan.smoothing; }, [](Scene& s, double v) { s.scan.smoothing = v; }, 0, 1, 0.1, 2, "For surfaces");
    number("Reach", "scanReach", [](const Scene& s) { return s.scan.reach; }, [](Scene& s, double v) { s.scan.reach = v; }, 0.1, 100000, 1, 1, "Nothing further away than this");
    auto* points = action("Point Cloud", "scanPoints", "Makes colored points from the depth maps", [this] { reconstruct(true); });
    auto* mesh = action("Surface", "scanSurface", "Makes a mesh from the depth maps. Set it to Occluder and things disappear behind it", [this] { reconstruct(false); });
    exportButton = action("Export…", "scanExport", "Saves the selected geometry as PLY or OBJ", [this] { exportGeometry(); });
    rowOf({points, mesh, exportButton});
    needDepth.push_back(points);
    needDepth.push_back(mesh);
}

void FootagePage::reconstruct(bool points) {
    const auto& shot = editor->shot();
    const Scene& scene = editor->scene();
    if (!editor->open() || shot.media.isEmpty() || job->running()) return;
    const bool solved = scene.solve.enabled && !scene.solve.empty() && !scene.solve.rotationOnly;
    SpatialJobs::ReconstructJob work;
    work.whole = scene.scan.whole && solved;
    work.media = shot.media;
    work.start = shot.start;
    work.end = shot.start + shot.length;
    work.time = scene.depth.frozen.value_or(shot.time);
    work.points = points;
    work.scene = scene;
    work.clipOffset = editor->time() - shot.time;
    work.settings.detail = scene.scan.detail;
    work.settings.cleaning = scene.scan.cleaning;
    work.settings.smoothing = scene.scan.smoothing;
    work.settings.reach = scene.scan.reach;
    const QString folder = scanFolder ? scanFolder() : QDir::tempPath();
    if (!QDir().mkpath(folder)) {
        say(QString("Nothing can be saved in %1.").arg(QDir::toNativeSeparators(folder)));
        return;
    }
    work.file = QDir(folder).filePath(QString("%1-%2.ply").arg(points ? "points" : "surface", newId()));
    const bool asked = scene.scan.whole && !solved;
    const QString clip = editor->clipId();
    job->start([this, work, clip, asked](const SpatialJobs::Progress& progress) -> std::function<void()> {
        const auto out = SpatialJobs::reconstruct(work, progress);
        return [this, out, work, clip, asked] {
            if (out.cancelled) {
                say("Stopped. Nothing was made.");
                return;
            }
            if (!out.ok) {
                say(out.error);
                return;
            }
            if (editor->clipId() != clip) return;
            editor->add(work.points ? ObjectType::Cloud : ObjectType::Mesh, "scan", work.points ? "Points" : "Scan", [&](Object& o) {
                o.asset = work.file;
                o.occluded = false;
                o.castShadow = false;
                o.values[Roughness] = 0.9;
                for (int p : {Red, Green, Blue}) o.values[size_t(p)] = 1;
                if (work.points) o.size = std::array{0.05, 0.03, 0.016, 0.01}[size_t(work.settings.detail)];
                else o.shading = Shading::Unlit;
            });
            const QString what = work.points ? QString("%L1 points").arg(out.vertices) : QString("%L1 triangles").arg(out.triangles);
            say(work.whole ? QString("%1 merged from %2 frames.").arg(what).arg(out.views)
                           : QString("%1 from a single picture. The shapes are a guess, not a measurement.%2").arg(what, asked ? QString(" Solve the camera first to use the whole shot.") : QString()));
        };
    });
}

void FootagePage::exportGeometry() {
    const Object* o = editor->active();
    const auto mesh = o ? meshFor(*o) : nullptr;
    if (!mesh) return;
    const QString path = QFileDialog::getSaveFileName(this, "Export Geometry", o->name + ".ply", "PLY (*.ply);;OBJ (*.obj)");
    if (path.isEmpty()) return;
    // as it stands in the scene
    Mesh out = *mesh;
    const QMatrix4x4 world = editor->scene().placement(*o, editor->time(), editor->shot().time);
    const QMatrix3x3 turn = world.normalMatrix();
    for (Vertex& v : out.vertices) {
        v.position = world.map(v.position);
        const QVector3D n = v.normal;
        v.normal = QVector3D(turn(0, 0) * n.x() + turn(0, 1) * n.y() + turn(0, 2) * n.z(), turn(1, 0) * n.x() + turn(1, 1) * n.y() + turn(1, 2) * n.z(),
                             turn(2, 0) * n.x() + turn(2, 1) * n.y() + turn(2, 2) * n.z()).normalized();
    }
    QString error;
    const bool ok = path.endsWith(".obj", Qt::CaseInsensitive) ? MeshFile::saveObj(out, path, &error) : MeshFile::savePly(out, path, &error);
    say(ok ? QString("%1 saved.").arg(QFileInfo(path).fileName()) : "The file could not be saved: " + error);
}

void FootagePage::sync() {
    if (editor->shot().playing) return;
    const Scene& content = editor->scene();
    updating = true;
    {
        QString shape;
        for (const SurfaceTrack& t : content.tracks) shape += t.id + t.name + QString::number(t.frames.size()) + '|';
        if (surfaces->property("shape").toString() != shape) {
            const QString chosen = currentSurface();
            surfaces->setProperty("shape", shape);
            surfaces->clear();
            for (const SurfaceTrack& t : content.tracks) {
                auto* item = new QListWidgetItem(t.frames.size() > 1 ? QString("%1  ·  %2 frames").arg(t.name).arg(t.frames.size()) : QString("%1  ·  not tracked").arg(t.name), surfaces);
                item->setData(Qt::UserRole, t.id);
                item->setFlags(item->flags() | Qt::ItemIsEditable);
                if (t.id == chosen) surfaces->setCurrentItem(item);
            }
            if (!surfaces->currentItem() && surfaces->count()) surfaces->setCurrentRow(surfaces->count() - 1);
        }
    }
    for (const auto& update : updates) update();
    updating = false;
    const auto& shot = editor->shot();
    const bool ready = editor->open() && !shot.media.isEmpty() && !job->running();
    for (QWidget* w : needShot) w->setEnabled(ready);
    const bool placing = view->placingCorners(), solved = !content.solve.empty(), mapped = !content.depth.maps.isEmpty();
    markButton->setText(placing ? "Cancel" : "Mark a Surface");
    keepButton->setEnabled(ready && placing);
    keepButton->setText(!fixing.isEmpty() && placing ? "Done" : "Track It");
    const SurfaceTrack* surface = content.track(currentSurface());
    for (QPushButton* b : {trackButton, fixButton}) b->setEnabled(ready && surface && !placing);
    dropButton->setEnabled(editor->open() && surface && !job->running());
    for (QWidget* w : needSolve) w->setEnabled(ready && solved);
    for (QWidget* w : needDepth) w->setEnabled(w->isEnabled() && mapped);
    const Object* chosen = editor->active();
    exportButton->setEnabled(chosen && (chosen->type == ObjectType::Mesh || chosen->type == ObjectType::Cloud));
    if (!solved) cameraState->setText("Not solved. Works best when the camera moves past things at different distances.");
    else if (content.solve.rotationOnly) cameraState->setText(QString("The camera turns on the spot, lens %1°.").arg(content.solve.fov, 0, 'f', 1));
    else cameraState->setText(QString("Lens %1°, off by %2 pixels, %3 points.").arg(content.solve.fov, 0, 'f', 1).arg(content.solve.error, 0, 'f', 2).arg(content.solve.points.size()));
    if (DepthModel::backends().isEmpty()) {
        wholeButton->setEnabled(false);
        frameButton->setEnabled(false);
    }
    if (!editor->open()) {
        depthState->setText({});
    } else if (shot.media.isEmpty()) {
        depthState->setText("There is no footage under this scene here.");
    } else {
        const DepthSettings& d = editor->scene().depth;
        size_t have = 0;
        if (!d.maps.isEmpty()) {
            for (double t : DepthStore::open(shot.media, d.maps)->times()) have += t >= shot.start - 0.1 && t <= shot.start + shot.length + 0.1;
        }
        const double step = std::max(d.interval, 1.0 / std::max(1.0, shot.fps));
        const int want = std::max(1, int(std::lround(shot.length / step)));
        QString text = !have ? QString("No depth maps yet.") : int(have) + 2 >= want ? QString("The whole shot has depth.") : QString("%1 of about %2 maps.").arg(have).arg(want);
        if (have && d.maps != flavour(d)) text += " The settings changed since, make them again to see it.";
        depthState->setText(text);
    }
}
