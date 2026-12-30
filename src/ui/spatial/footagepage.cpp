#include "ui/spatial/footagepage.h"

#include "ui/editorcontrols.h"
#include "ui/spatial/spatialviewport.h"
#include "ui/thememanager.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>

#include <algorithm>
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

void FootagePage::sync() {
    updating = true;
    for (const auto& update : updates) update();
    updating = false;
    const auto& shot = editor->shot();
    const bool ready = editor->open() && !shot.media.isEmpty() && !job->running();
    for (QWidget* w : needShot) w->setEnabled(ready);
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
