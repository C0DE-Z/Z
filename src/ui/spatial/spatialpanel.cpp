#include "ui/spatial/spatialpanel.h"

#include "spatial/mesh.h"
#include "ui/dialoglayout.h"
#include "ui/editorcontrols.h"
#include "ui/spatial/footagepage.h"
#include "ui/spatial/spatialview.h"
#include "ui/thememanager.h"
#include "ui/vector_icons.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

using namespace Spatial;

namespace {

constexpr int kId = Qt::UserRole, kCollection = Qt::UserRole + 1;

// dropping one row on another parents it
class SceneTree : public QTreeWidget {
public:
    std::function<void(const QStringList& ids, QTreeWidgetItem* onto)> dropped;
    using QTreeWidget::QTreeWidget;

protected:
    void dropEvent(QDropEvent* e) override {
        QStringList ids;
        for (auto* item : selectedItems()) if (const QString id = item->data(0, kId).toString(); !id.isEmpty()) ids << id;
        QTreeWidgetItem* onto = itemAt(e->position().toPoint());
        // the tree is rebuilt from the scene, qt must not move rows itself
        e->setDropAction(Qt::IgnoreAction);
        e->accept();
        if (dropped && !ids.isEmpty()) dropped(ids, onto);
    }
};

class KeyDiamond : public QToolButton {
public:
    int state = 0; // none, animated, at a keyframe
    explicit KeyDiamond(QWidget* parent) : QToolButton(parent) {
        setFixedSize(18, 20);
        setAutoRaise(true);
        setFocusPolicy(Qt::TabFocus);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const auto& colors = ThemeManager::instance().palette();
        const QPointF c(width() / 2.0, height() / 2.0);
        const double r = 4.5;
        p.setPen(QPen(state ? colors.accent : underMouse() || hasFocus() ? colors.ink : colors.inkSubtle, 1.3));
        p.setBrush(state == 2 ? QBrush(colors.accent) : QBrush(Qt::NoBrush));
        p.drawPolygon(QPolygonF{c + QPointF(0, -r), c + QPointF(r, 0), c + QPointF(0, r), c + QPointF(-r, 0)});
    }
};

QDoubleSpinBox* spinner(QWidget* parent, const QString& name, double low, double high, double step, int decimals) {
    auto* box = new FocusWheel<QDoubleSpinBox>(parent);
    box->setObjectName(name);
    box->setRange(low, high);
    box->setSingleStep(step);
    box->setDecimals(decimals);
    box->setKeyboardTracking(false);
    box->setMinimumWidth(44);
    box->setButtonSymbols(QAbstractSpinBox::NoButtons);
    box->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    return box;
}

QIcon typeIcon(const Object& o) {
    using VectorIcon::Type;
    switch (o.type) {
    case ObjectType::Camera: return VectorIcon::create(Type::Camera, VectorIcon::Tone::Row);
    case ObjectType::Light: return VectorIcon::create(Type::Light, VectorIcon::Tone::Row);
    case ObjectType::Particles: return VectorIcon::create(Type::Sparkles, VectorIcon::Tone::Row);
    case ObjectType::Cloud: return VectorIcon::create(Type::Points, VectorIcon::Tone::Row);
    case ObjectType::Empty: return VectorIcon::create(Type::Axes, VectorIcon::Tone::Row);
    case ObjectType::Mesh: break;
    }
    return VectorIcon::create(Type::Cube, VectorIcon::Tone::Row);
}

void paintSwatch(QToolButton* button, const QColor& color) {
    QPixmap pixels(28, 14);
    pixels.fill(color);
    button->setIcon(pixels);
    button->setIconSize(pixels.size());
}

const char* kAxisNames[3] = {"X", "Y", "Z"};

} // namespace

SpatialPanel::SpatialPanel(SpatialEditor* e, SpatialViewport* view, QWidget* parent) : QWidget(parent), editor(e) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* split = new QSplitter(Qt::Vertical, this);
    split->setChildrenCollapsible(false);
    layout->addWidget(split);

    auto* scene = new SceneTree(split);
    tree = scene;
    tree->setObjectName("spatialTree");
    tree->setAccessibleName("Scene");
    tree->setColumnCount(3);
    tree->setHeaderHidden(true);
    tree->header()->setMinimumSectionSize(20);
    tree->header()->setStretchLastSection(false);
    tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int column : {1, 2}) {
        tree->header()->setSectionResizeMode(column, QHeaderView::Fixed);
        tree->header()->resizeSection(column, 24);
    }
    tree->setIndentation(14);
    tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree->setEditTriggers(QAbstractItemView::EditKeyPressed);
    tree->setDragDropMode(QAbstractItemView::InternalMove);
    tree->setContextMenuPolicy(Qt::CustomContextMenu);
    tree->setMinimumHeight(90);
    tree->installEventFilter(this);
    scene->dropped = [this](const QStringList& ids, QTreeWidgetItem* onto) {
        const QString parentId = onto ? onto->data(0, kId).toString() : QString(), collection = onto ? onto->data(0, kCollection).toString() : QString();
        editor->finishGesture();
        editor->edit(parentId.isEmpty() ? "Unparent" : "Parent", [&](Scene& s) {
            for (const QString& id : ids) {
                Object* o = s.find(id);
                if (!o || id == parentId) continue;
                o->collection = collection;
                s.setParent(id, parentId, editor->time(), editor->shot().time);
            }
        });
    };
    connect(tree, &QTreeWidget::itemSelectionChanged, this, [this] {
        if (updating) return;
        QStringList ids;
        for (auto* item : tree->selectedItems()) if (const QString id = item->data(0, kId).toString(); !id.isEmpty()) ids << id;
        // the clicked one leads
        if (auto* now = tree->currentItem(); now && now->isSelected()) {
            const QString id = now->data(0, kId).toString();
            if (ids.removeAll(id)) ids << id;
        }
        editor->select(ids);
    });
    connect(tree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int column) {
        if (column == 0) return;
        const QString id = item->data(0, kId).toString(), collection = item->data(0, kCollection).toString();
        editor->finishGesture();
        editor->edit(column == 1 ? "Change visibility" : "Lock", [&](Scene& s) {
            bool on = true;
            for (const Object& o : s.objects) if (id.isEmpty() ? o.collection == collection : o.id == id) on = on && (column == 1 ? o.hidden : o.locked);
            for (Object& o : s.objects) if (id.isEmpty() ? o.collection == collection : o.id == id) (column == 1 ? o.hidden : o.locked) = !on;
        });
    });
    connect(tree, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item, int column) {
        if (updating || column) return;
        const QString id = item->data(0, kId).toString(), name = item->text(0).trimmed();
        if (name.isEmpty()) {
            rebuildTree();
            return;
        }
        editor->finishGesture();
        if (id.isEmpty()) {
            const QString before = item->data(0, kCollection).toString();
            editor->edit("Rename collection", [&](Scene& s) { for (Object& o : s.objects) if (o.collection == before) o.collection = name; });
        } else {
            editor->edit("Rename object", [&](Scene& s) { if (Object* o = s.find(id)) o->name = name; });
        }
    });
    connect(tree, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem*, int column) { if (!column) emit focusRequested(); });
    connect(tree, &QWidget::customContextMenuRequested, this, &SpatialPanel::showTreeMenu);

    tabs = new QTabWidget(split);
    tabs->setObjectName("spatialPages");
    tabs->setDocumentMode(true);
    auto* holder = new QWidget(tabs);
    holder->setLayout(new QVBoxLayout);
    holder->layout()->setContentsMargins(UiMetrics::tight, UiMetrics::tight, UiMetrics::tight, UiMetrics::inset);
    properties = holder;
    tabs->addTab(DialogLayout::scrollPage(holder, "spatialObjectPage"), "Object");
    world = new QWidget(tabs);
    world->setObjectName("spatialWorld");
    tabs->addTab(DialogLayout::scrollPage(world, "spatialWorldPage"), "World");
    buildWorld();
    footagePage = new FootagePage(editor, view, tabs);
    tabs->addTab(DialogLayout::scrollPage(footagePage, "spatialFootagePage"), "Footage");
    split->setStretchFactor(0, 2);
    split->setStretchFactor(1, 5);
    split->setSizes({180, 420});

    connect(editor, &SpatialEditor::sceneChanged, this, [this] {
        rebuildTree();
        rebuildProperties();
        sync();
    });
    connect(editor, &SpatialEditor::selectionChanged, this, [this] {
        syncSelection();
        rebuildProperties();
        sync();
    });
    connect(editor, &SpatialEditor::momentChanged, this, &SpatialPanel::sync);
    rebuildTree();
    rebuildProperties();
    sync();
}

bool SpatialPanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == tree && (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)) {
        const auto* key = static_cast<QKeyEvent*>(event);
        const bool remove = (key->key() == Qt::Key_Delete || key->key() == Qt::Key_Backspace) && key->modifiers() == Qt::NoModifier;
        const bool copy = key->key() == Qt::Key_D && key->modifiers() == Qt::ControlModifier;
        if ((remove || copy) && editor->active()) {
            event->accept();
            if (event->type() == QEvent::KeyPress) {
                if (remove) editor->removeSelected();
                else editor->duplicateSelected();
            }
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void SpatialPanel::rebuildTree() {
    // only when the rows themselves changed, a drag in the viewport doesnt touch them
    QString shape;
    for (const Object& o : editor->scene().objects) {
        shape += o.id + o.name + o.parent + '/' + o.collection + char('0' + o.hidden * 2 + o.locked) + (o.id == editor->scene().activeCamera ? '*' : ' ');
    }
    if (tree->property("shape").toString() == shape && tree->topLevelItemCount()) return;
    tree->setProperty("shape", shape);
    updating = true;
    QSet<QString> closed;
    for (QTreeWidgetItemIterator it(tree); *it; ++it) {
        if ((*it)->childCount() && !(*it)->isExpanded()) closed.insert((*it)->data(0, kId).toString() + (*it)->data(0, kCollection).toString());
    }
    const int scroll = tree->verticalScrollBar()->value();
    tree->clear();
    QHash<QString, QTreeWidgetItem*> rows, folders;
    const auto fill = [&](QTreeWidgetItem* item, bool hidden, bool locked) {
        item->setIcon(1, VectorIcon::create(hidden ? VectorIcon::Type::EyeOff : VectorIcon::Type::Eye, hidden ? VectorIcon::Tone::Faint : VectorIcon::Tone::Row));
        item->setToolTip(1, hidden ? "Show" : "Hide");
        item->setIcon(2, VectorIcon::create(locked ? VectorIcon::Type::Lock : VectorIcon::Type::Unlock, locked ? VectorIcon::Tone::Row : VectorIcon::Tone::Faint));
        item->setToolTip(2, locked ? "Unlock" : "Lock");
        if (hidden) item->setForeground(0, ThemeManager::instance().palette().inkSubtle);
    };
    for (const Object& o : editor->scene().objects) {
        if (o.collection.isEmpty() || folders.contains(o.collection)) continue;
        auto* folder = new QTreeWidgetItem(tree, {o.collection});
        folder->setIcon(0, VectorIcon::create(VectorIcon::Type::Folder, VectorIcon::Tone::Row));
        folder->setData(0, kCollection, o.collection);
        folder->setFlags((folder->flags() | Qt::ItemIsEditable) & ~Qt::ItemIsDragEnabled);
        bool hidden = true, locked = true;
        for (const Object& other : editor->scene().objects) {
            if (other.collection != o.collection) continue;
            hidden = hidden && other.hidden;
            locked = locked && other.locked;
        }
        fill(folder, hidden, locked);
        folders.insert(o.collection, folder);
    }
    for (const Object& o : editor->scene().objects) {
        auto* item = new QTreeWidgetItem({o.name});
        item->setData(0, kId, o.id);
        item->setIcon(0, typeIcon(o));
        item->setFlags(item->flags() | Qt::ItemIsEditable);
        if (o.id == editor->scene().activeCamera) {
            QFont bold = tree->font();
            bold.setBold(true);
            item->setFont(0, bold);
            item->setToolTip(0, "The camera this scene is seen through");
        }
        fill(item, o.hidden, o.locked);
        rows.insert(o.id, item);
    }
    for (const Object& o : editor->scene().objects) {
        QTreeWidgetItem* item = rows.value(o.id);
        if (auto* up = rows.value(o.parent); up && editor->scene().canParent(o.id, o.parent)) up->addChild(item);
        else if (auto* folder = folders.value(o.collection)) folder->addChild(item);
        else tree->addTopLevelItem(item);
    }
    tree->expandAll();
    for (QTreeWidgetItemIterator it(tree); *it; ++it) {
        if (closed.contains((*it)->data(0, kId).toString() + (*it)->data(0, kCollection).toString())) (*it)->setExpanded(false);
    }
    tree->verticalScrollBar()->setValue(scroll);
    updating = false;
    syncSelection();
}

void SpatialPanel::syncSelection() {
    updating = true;
    for (QTreeWidgetItemIterator it(tree); *it; ++it) {
        const QString id = (*it)->data(0, kId).toString();
        (*it)->setSelected(!id.isEmpty() && editor->selection().contains(id));
        if (!editor->selection().isEmpty() && id == editor->selection().last()) {
            tree->setCurrentItem(*it, 0, QItemSelectionModel::NoUpdate);
            tree->scrollToItem(*it);
        }
    }
    updating = false;
}

void SpatialPanel::showTreeMenu(const QPoint& at) {
    if (!editor->open()) return;
    QMenu menu(this);
    SpatialView::fillAddMenu(menu.addMenu("Add"), editor, this);
    const Object* o = editor->active();
    if (o) {
        menu.addSeparator();
        menu.addAction("Rename\tF2", tree, [this] { if (auto* item = tree->currentItem()) tree->editItem(item, 0); });
        menu.addAction("Focus", this, &SpatialPanel::focusRequested);
        menu.addAction("Duplicate\tCtrl+D", editor, &SpatialEditor::duplicateSelected);
        menu.addAction("Group", editor, &SpatialEditor::groupSelected);
        if (!o->parent.isEmpty()) {
            menu.addAction("Unparent", editor, [this] {
                editor->finishGesture();
                editor->edit("Unparent", [&](Scene& s) { for (const QString& id : editor->selection()) s.setParent(id, {}, editor->time(), editor->shot().time); });
            });
        }
        QMenu* move = menu.addMenu("Move to Collection");
        const auto into = [this](const QString& name) {
            editor->finishGesture();
            editor->editSelected("Move to collection", [&](Object& x) { x.collection = name; });
        };
        QStringList known;
        for (const Object& other : editor->scene().objects) if (!other.collection.isEmpty() && !known.contains(other.collection)) known << other.collection;
        for (const QString& name : std::as_const(known)) move->addAction(name, this, [=] { into(name); });
        if (!known.isEmpty()) move->addSeparator();
        move->addAction("New…", this, [=, this] {
            const QString name = QInputDialog::getText(this, "New Collection", "Name:").trimmed();
            if (!name.isEmpty()) into(name);
        });
        if (!o->collection.isEmpty()) move->addAction("None", this, [=] { into({}); });
        if (o->type == ObjectType::Camera) {
            menu.addSeparator();
            const QString id = o->id;
            menu.addAction("Look Through This Camera", this, [this, id] {
                editor->finishGesture();
                editor->edit("Change camera", [&](Scene& s) { s.activeCamera = id; });
                emit lookThroughRequested();
            });
        }
        menu.addSeparator();
        menu.addAction("Delete\tDel", editor, &SpatialEditor::removeSelected);
    }
    menu.exec(tree->viewport()->mapToGlobal(at));
}

void SpatialPanel::section(Form& form, const QString& title) {
    auto* label = new QLabel(title, form.layout->parentWidget());
    label->setProperty("zRole", "section");
    label->setContentsMargins(0, form.layout->rowCount() ? UiMetrics::inset : 0, 0, 0);
    form.layout->addRow(label);
}

QToolButton* SpatialPanel::keyButton(Form& form, const std::vector<Property>& list) {
    auto* key = new KeyDiamond(form.layout->parentWidget());
    key->setObjectName(QString("key_%1").arg(info(list.front()).key));
    key->setToolTip("Animate this. Click to add or remove a keyframe, right-click for more");
    key->setAccessibleName(QString("Keyframe %1").arg(QString::fromLatin1(info(list.front()).label)));
    connect(key, &QToolButton::clicked, this, [this, list] {
        const Object* o = editor->active();
        if (!o) return;
        const bool here = std::any_of(list.begin(), list.end(), [&](Property p) { return o->curves[p].hasKeyframeAt(editor->time()); });
        editor->finishGesture();
        editor->editSelected(here ? "Remove keyframe" : "Add keyframe", [&](Object& x) {
            for (Property p : list) {
                const double value = x.at(p, editor->time());
                if (!here) {
                    x.curves[p].insertKeyframe(editor->time(), value);
                    continue;
                }
                x.curves[p].removeKeyframeAt(editor->time());
                if (x.curves[p].getKeyframes().empty()) x.values[p] = value;
            }
        });
    });
    key->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(key, &QWidget::customContextMenuRequested, this, [this, key, list](const QPoint& at) {
        const Object* o = editor->active();
        if (!o) return;
        const auto keys = o->curves[list.front()].getKeyframes();
        QMenu menu(this);
        double before = -1, after = -1;
        for (const Keyframe& k : keys) {
            if (k.time < editor->time() - 0.005) before = k.time;
            if (k.time > editor->time() + 0.005 && after < 0) after = k.time;
        }
        menu.addAction("Previous Keyframe", this, [=, this] { emit editor->seekRequested(before); })->setEnabled(before >= 0);
        menu.addAction("Next Keyframe", this, [=, this] { emit editor->seekRequested(after); })->setEnabled(after >= 0);
        menu.addSeparator();
        for (const auto& [name, how] : {std::pair{"Linear", KeyframeInterpolation::Linear}, {"Ease In and Out", KeyframeInterpolation::Bezier}, {"Hold", KeyframeInterpolation::Hold}}) {
            menu.addAction(name, this, [=, this, how = how] {
                editor->finishGesture();
                editor->editSelected("Change easing", [&](Object& x) {
                    for (Property p : list) for (size_t i = 0; i < x.curves[p].getKeyframes().size(); ++i) x.curves[p].applyInterpolation(i, how);
                });
            })->setEnabled(!keys.empty());
        }
        menu.addSeparator();
        menu.addAction("Remove Animation", this, [=, this] {
            editor->finishGesture();
            editor->editSelected("Remove animation", [&](Object& x) { for (Property p : list) x.setAnimated(p, false, editor->time()); });
        })->setEnabled(!keys.empty());
        menu.exec(key->mapToGlobal(at));
    });
    form.updates.push_back([this, key, list] {
        const Object* o = editor->active();
        int state = 0;
        if (o) for (Property p : list) state = std::max(state, !o->animated(p) ? 0 : o->curves[p].hasKeyframeAt(editor->time()) ? 2 : 1);
        if (state == key->state) return;
        key->state = state;
        key->update();
    });
    return key;
}

void SpatialPanel::keyed(Form& form, const QString& label, const std::vector<Property>& list) {
    auto* host = new QWidget(form.layout->parentWidget());
    auto* row = new QHBoxLayout(host);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(3);
    for (size_t i = 0; i < list.size(); ++i) {
        const Property p = list[i];
        const PropertyInfo& about = info(p);
        auto* box = spinner(host, about.key, about.minimum, about.maximum, about.step, about.step >= 1 ? 1 : about.step >= 0.05 ? 2 : 3);
        box->setAccessibleName(QString::fromLatin1(about.label));
        if (list.size() == 3) box->setToolTip(QString("%1 %2").arg(label, kAxisNames[i]));
        connect(box, &QDoubleSpinBox::valueChanged, this, [this, p](double value) { if (!updating) editor->set(p, value); });
        connect(box, &QAbstractSpinBox::editingFinished, editor, &SpatialEditor::finishGesture);
        form.updates.push_back([this, box, p] {
            const Object* o = editor->active();
            if (o && !box->hasFocus()) box->setValue(o->at(p, editor->time()));
            else if (o && std::abs(box->value() - o->at(p, editor->time())) > box->singleStep() * 1e-3) box->setValue(o->at(p, editor->time()));
        });
        row->addWidget(box, 1);
    }
    row->addWidget(keyButton(form, list));
    form.layout->addRow(label, host);
}

void SpatialPanel::keyedColor(Form& form, const QString& label) {
    auto* host = new QWidget(form.layout->parentWidget());
    auto* row = new QHBoxLayout(host);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(3);
    auto* swatch = new QToolButton(host);
    swatch->setObjectName("spatialColor");
    swatch->setAccessibleName(label);
    connect(swatch, &QToolButton::clicked, this, [this, label] {
        const Object* o = editor->active();
        if (!o) return;
        const QColor picked = QColorDialog::getColor(o->color(editor->time()), this, label);
        if (!picked.isValid()) return;
        editor->finishGesture();
        editor->editSelected("Change color", [&](Object& x) {
            x.set(Red, picked.redF(), editor->time());
            x.set(Green, picked.greenF(), editor->time());
            x.set(Blue, picked.blueF(), editor->time());
        });
    });
    form.updates.push_back([this, swatch] { if (const Object* o = editor->active()) paintSwatch(swatch, o->color(editor->time())); });
    row->addWidget(swatch);
    row->addStretch();
    row->addWidget(keyButton(form, {Red, Green, Blue}));
    form.layout->addRow(label, host);
}

void SpatialPanel::number(Form& form, const QString& label, const char* name, const Get& get, const Put& put, double low, double high, double step,
                          int decimals, const QString& tip) {
    auto* box = spinner(form.layout->parentWidget(), name, low, high, step, decimals);
    box->setAccessibleName(label);
    box->setToolTip(tip);
    connect(box, &QDoubleSpinBox::valueChanged, this, [this, put, label](double value) {
        if (!updating) editor->editSelected(QString("Change %1").arg(label), [&](Object& o) { put(o, value); });
    });
    connect(box, &QAbstractSpinBox::editingFinished, editor, &SpatialEditor::finishGesture);
    form.updates.push_back([this, box, get] { if (const Object* o = editor->active()) box->setValue(get(*o)); });
    form.layout->addRow(label, box);
}

void SpatialPanel::toggle(Form& form, const QString& label, const char* name, const std::function<bool(const Object&)>& get,
                          const std::function<void(Object&, bool)>& put, const QString& tip) {
    auto* box = new QCheckBox(label, form.layout->parentWidget());
    box->setObjectName(name);
    box->setToolTip(tip);
    connect(box, &QCheckBox::toggled, this, [this, put, label](bool on) {
        if (updating) return;
        editor->finishGesture();
        editor->editSelected(label, [&](Object& o) { put(o, on); });
    });
    form.updates.push_back([this, box, get] { if (const Object* o = editor->active()) box->setChecked(get(*o)); });
    form.layout->addRow(box);
}

void SpatialPanel::rebuildProperties() {
    const Object* o = editor->active();
    QString shape = "none";
    if (o) {
        shape = QString("%1|%2|%3|%4|%5|%6").arg(int(o->type)).arg(o->geometry).arg(int(o->shading)).arg(int(o->light)).arg(o->particles, o->texture);
        for (const SurfaceTrack& t : editor->scene().tracks) shape += '|' + t.id + t.name;
    }
    if (shape == builtFor) return;
    builtFor = shape;
    objectForm.updates.clear();
    if (auto* old = properties->findChild<QWidget*>("spatialObject", Qt::FindDirectChildrenOnly)) {
        old->hide();
        old->setObjectName({});
        old->deleteLater();
    }
    auto* page = new QWidget(properties);
    page->setObjectName("spatialObject");
    auto* form = new QFormLayout(page);
    form->setContentsMargins(0, 0, 0, 0);
    form->setHorizontalSpacing(UiMetrics::gap);
    form->setVerticalSpacing(3);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    objectForm.layout = form;
    static_cast<QVBoxLayout*>(properties->layout())->insertWidget(0, page);
    static_cast<QVBoxLayout*>(properties->layout())->setAlignment(page, Qt::AlignTop);
    page->show();
    if (!o) {
        auto* hint = new QLabel(editor->open() ? "Select something in the scene, or add it with the Add button." : "No 3D scene is selected.", page);
        hint->setWordWrap(true);
        hint->setProperty("zRole", "hint");
        form->addRow(hint);
        return;
    }
    Form& f = objectForm;
    const auto combo = [&](const QString& label, const char* name, const QStringList& items, const std::function<int(const Object&)>& get,
                           const std::function<void(Object&, int)>& put, const QString& tip = {}) {
        auto* box = new FocusWheel<QComboBox>(page);
        box->setObjectName(name);
        box->addItems(items);
        box->setToolTip(tip);
        box->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        connect(box, &QComboBox::activated, this, [this, put, label](int i) {
            editor->finishGesture();
            // the form is rebuilt when this changes it, let the signal finish first
            QMetaObject::invokeMethod(this, [this, put, label, i] {
                editor->editSelected(QString("Change %1").arg(label), [&](Object& x) { put(x, i); });
            }, Qt::QueuedConnection);
        });
        f.updates.push_back([this, box, get] { if (const Object* x = editor->active()) box->setCurrentIndex(get(*x)); });
        form->addRow(label, box);
    };
    const auto file = [&](const QString& label, const char* name, const QString& filter, const std::function<QString(const Object&)>& get,
                          const std::function<void(Object&, const QString&)>& put, bool clearable) {
        auto* host = new QWidget(page);
        auto* row = new QHBoxLayout(host);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(3);
        auto* choose = new QToolButton(host);
        choose->setObjectName(name);
        choose->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        connect(choose, &QToolButton::clicked, this, [this, label, filter, put, get] {
            const Object* x = editor->active();
            const QString path = QFileDialog::getOpenFileName(this, label, x ? QFileInfo(resolveAsset(get(*x))).absolutePath() : QString(), filter);
            if (path.isEmpty()) return;
            editor->finishGesture();
            editor->editSelected(QString("Change %1").arg(label), [&](Object& y) { put(y, path); });
        });
        row->addWidget(choose, 1);
        if (clearable) {
            auto* clear = new QToolButton(host);
            clear->setIcon(VectorIcon::create(VectorIcon::Type::Clear));
            clear->setToolTip("Remove");
            clear->setAutoRaise(true);
            connect(clear, &QToolButton::clicked, this, [this, label, put] {
                editor->finishGesture();
                editor->editSelected(QString("Remove %1").arg(label), [&](Object& y) { put(y, {}); });
            });
            row->addWidget(clear);
        }
        f.updates.push_back([this, choose, get] {
            const Object* x = editor->active();
            const QString path = x ? get(*x) : QString();
            const bool missing = !path.isEmpty() && !QFileInfo::exists(resolveAsset(path));
            choose->setText(path.isEmpty() ? "Choose…" : missing ? "Missing: " + QFileInfo(path).fileName() : QFileInfo(path).fileName());
            choose->setToolTip(path);
        });
        form->addRow(label, host);
    };

    const bool mesh = o->type == ObjectType::Mesh, cloud = o->type == ObjectType::Cloud;
    section(f, "TRANSFORM");
    keyed(f, "Position", {PositionX, PositionY, PositionZ});
    if (o->type != ObjectType::Light || o->light != LightKind::Point) keyed(f, "Rotation", {RotationX, RotationY, RotationZ});
    if (o->type != ObjectType::Camera && o->type != ObjectType::Light) keyed(f, "Scale", {ScaleX, ScaleY, ScaleZ});
    if (mesh) {
        auto* host = new QWidget(page);
        auto* row = new QHBoxLayout(host);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(3);
        for (int k = 0; k < 3; ++k) {
            auto* box = spinner(host, QString("size%1").arg(kAxisNames[k]), 0.0, 10000, 0.1, 2);
            box->setToolTip(QString("Size along %1 in scene units").arg(kAxisNames[k]));
            connect(box, &QDoubleSpinBox::valueChanged, this, [this, k](double value) {
                if (updating) return;
                editor->editSelected("Change dimensions", [&](Object& x) {
                    const auto shapeOf = meshNow(x);
                    const double full = shapeOf ? shapeOf->high[k] - shapeOf->low[k] : 0;
                    if (full > 1e-6 && value > 0) x.set(Property(ScaleX + k), value / full, editor->time());
                });
            });
            connect(box, &QAbstractSpinBox::editingFinished, editor, &SpatialEditor::finishGesture);
            f.updates.push_back([this, box, k] {
                const Object* x = editor->active();
                const auto shapeOf = x ? meshNow(*x) : nullptr;
                if (shapeOf) box->setValue(std::abs((shapeOf->high[k] - shapeOf->low[k]) * x->at(Property(ScaleX + k), editor->time())));
            });
            row->addWidget(box, 1);
        }
        row->addSpacing(21);
        form->addRow("Dimensions", host);
    }
    if (!editor->scene().tracks.empty() && o->type != ObjectType::Camera) {
        QStringList names{"Nothing"}, ids{{}};
        for (const SurfaceTrack& t : editor->scene().tracks) {
            names << t.name;
            ids << t.id;
        }
        combo("Attached to", "spatialAttach", names, [ids](const Object& x) { return std::max(0, int(ids.indexOf(x.track))); },
              [ids](Object& x, int i) { x.track = ids.value(i); }, "A tracked surface that carries this object along");
    }

    if (mesh) {
        if (o->geometry != "cube" && o->geometry != "plane") section(f, "SHAPE");
        if (o->geometry == "text") {
            auto* words = new QPlainTextEdit(page);
            words->setObjectName("spatialText");
            words->setMaximumHeight(54);
            words->setTabChangesFocus(true);
            connect(words, &QPlainTextEdit::textChanged, this, [this, words] {
                if (!updating) editor->editSelected("Edit text", [&](Object& x) { x.text = words->toPlainText(); });
            });
            f.updates.push_back([this, words] {
                const Object* x = editor->active();
                if (x && words->toPlainText() != x->text) words->setPlainText(x->text);
            });
            form->addRow(words);
            auto* font = new FocusWheel<QFontComboBox>(page);
            font->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
            connect(font, &QFontComboBox::currentFontChanged, this, [this](const QFont& picked) {
                if (!updating) editor->editSelected("Change font", [&](Object& x) { x.font = picked.family(); });
            });
            f.updates.push_back([this, font] { if (const Object* x = editor->active()) font->setCurrentFont(QFont(x->font)); });
            form->addRow("Font", font);
            toggle(f, "Bold", "spatialBold", [](const Object& x) { return x.bold; }, [](Object& x, bool on) { x.bold = on; });
        }
        if (o->geometry == "text" || o->geometry == "outline") {
            number(f, "Depth", "spatialExtrude", [](const Object& x) { return x.depth; }, [](Object& x, double v) { x.depth = v; }, 0, 20, 0.05, 2, "How far it is extruded");
        }
        if (QStringList{"sphere", "cylinder", "cone", "torus"}.contains(o->geometry)) {
            number(f, "Segments", "spatialSegments", [](const Object& x) { return x.segments; }, [](Object& x, double v) { x.segments = int(v); }, 3, 256, 4, 0);
        }
        if (o->fromFile()) {
            file("Model", "spatialModel", "3D models (*.glb *.gltf *.obj *.ply *.fbx)", [](const Object& x) { return x.asset; }, [](Object& x, const QString& p) { x.asset = p; }, false);
        }
        section(f, "MATERIAL");
        combo("Look", "spatialShading", {"Standard", "Unlit", "Wireframe", "Hologram", "Portal", "Shadow catcher", "Occluder"},
              [](const Object& x) { return int(x.shading); }, [](Object& x, int i) { x.shading = Shading(i); },
              "Shadow catchers only show the shadows on them. Occluders are invisible but hide what is behind");
    } else if (o->type == ObjectType::Particles) {
        section(f, "PARTICLES");
        static const QStringList kinds{"dust", "snow", "rain", "sparks"};
        combo("Kind", "spatialParticles", {"Dust", "Snow", "Rain", "Sparks"}, [](const Object& x) { return int(kinds.indexOf(x.particles)); },
              [](Object& x, int i) { x.particles = kinds.value(i); });
        number(f, "Count", "spatialCount", [](const Object& x) { return x.count; }, [](Object& x, double v) { x.count = int(v); }, 1, 20000, 50, 0);
        keyed(f, "Amount", {Amount});
        number(f, "Size", "spatialSize", [](const Object& x) { return x.size; }, [](Object& x, double v) { x.size = v; }, 0.001, 5, 0.005, 3);
        number(f, "Speed", "spatialSpeed", [](const Object& x) { return x.speed; }, [](Object& x, double v) { x.speed = v; }, 0, 20, 0.1, 2);
        number(f, "Lifetime", "spatialLife", [](const Object& x) { return x.lifetime; }, [](Object& x, double v) { x.lifetime = v; }, 0.1, 60, 0.25, 2, "Seconds before one fades out");
        if (o->particles != "dust") {
            number(f, "Floor", "spatialFloor", [](const Object& x) { return x.floor; }, [](Object& x, double v) { x.floor = v; }, -1000, 1000, 0.1, 2,
                   "The height where sparks bounce and rain and snow stop");
        }
        number(f, "Seed", "spatialSeed", [](const Object& x) { return x.seed; }, [](Object& x, double v) { x.seed = int(v); }, 1, 9999, 1, 0);
    } else if (cloud) {
        section(f, "POINTS");
        number(f, "Point size", "spatialSize", [](const Object& x) { return x.size; }, [](Object& x, double v) { x.size = v; }, 0.001, 2, 0.002, 3);
    } else if (o->type == ObjectType::Light) {
        section(f, "LIGHT");
        combo("Kind", "spatialLight", {"Sun", "Point", "Spot", "Area"}, [](const Object& x) { return int(x.light); }, [](Object& x, int i) { x.light = LightKind(i); });
        keyedColor(f, "Color");
        keyed(f, "Intensity", {Intensity});
        if (o->light == LightKind::Spot) number(f, "Cone", "spatialCone", [](const Object& x) { return x.cone; }, [](Object& x, double v) { x.cone = v; }, 2, 160, 1, 0);
        if (o->light != LightKind::Sun) number(f, "Range", "spatialRange", [](const Object& x) { return x.range; }, [](Object& x, double v) { x.range = v; }, 0.1, 500, 1, 1);
        number(f, "Softness", "spatialSoftness", [](const Object& x) { return x.softness; }, [](Object& x, double v) { x.softness = v; }, 0, 5, 0.05, 2, "How blurred its shadows are");
        if (o->light != LightKind::Point) toggle(f, "Casts shadows", "spatialCast", [](const Object& x) { return x.castShadow; }, [](Object& x, bool on) { x.castShadow = on; });
    } else if (o->type == ObjectType::Camera) {
        section(f, "CAMERA");
        keyed(f, "Field of view", {Fov});
    }
    if (mesh || cloud || o->type == ObjectType::Particles) {
        keyedColor(f, "Color");
        if (mesh) {
            const bool lit = o->shading == Shading::Standard;
            if (lit || o->shading == Shading::Unlit || o->shading == Shading::Portal) {
                file("Texture", "spatialTexture", "Pictures (*.png *.jpg *.jpeg *.webp *.bmp)", [](const Object& x) { return x.texture; }, [](Object& x, const QString& p) { x.texture = p; }, true);
                if (!o->texture.isEmpty()) {
                    number(f, "Repeat", "spatialRepeat", [](const Object& x) { return x.textureScale; }, [](Object& x, double v) { x.textureScale = v; }, 0.01, 100, 0.1, 2);
                    keyed(f, "Offset", {TextureX, TextureY});
                }
            }
            if (lit) {
                keyed(f, "Metallic", {Metallic});
                keyed(f, "Roughness", {Roughness});
            }
        }
        keyed(f, "Emission", {Emission});
        keyed(f, "Opacity", {Opacity});
        number(f, "Glow", "spatialGlow", [](const Object& x) { return x.glow; }, [](Object& x, double v) { x.glow = v; }, 0, 10, 0.1, 2);
        if (mesh) {
            number(f, "Outline", "spatialOutline", [](const Object& x) { return x.outlineWidth; }, [](Object& x, double v) { x.outlineWidth = v; }, 0, 60, 1, 1, "Pixels at 1080 lines");
            auto* swatch = new QToolButton(page);
            swatch->setAccessibleName("Outline color");
            connect(swatch, &QToolButton::clicked, this, [this] {
                const Object* x = editor->active();
                const QColor picked = x ? QColorDialog::getColor(x->outlineColor, this, "Outline Color") : QColor();
                if (!picked.isValid()) return;
                editor->finishGesture();
                editor->editSelected("Change outline color", [&](Object& y) { y.outlineColor = picked; });
            });
            f.updates.push_back([this, swatch] { if (const Object* x = editor->active()) paintSwatch(swatch, x->outlineColor); });
            form->addRow("Outline color", swatch);
        }
        section(f, "IN THE SHOT");
        keyed(f, "Visible", {Visible});
        toggle(f, "Hidden behind nearer footage", "spatialOccluded", [](const Object& x) { return x.occluded; }, [](Object& x, bool on) { x.occluded = on; },
               "Needs a depth map, see the Footage page");
        number(f, "Depth offset", "spatialBias", [](const Object& x) { return x.occlusionBias; }, [](Object& x, double v) { x.occlusionBias = v; }, -100, 100, 0.1, 2,
               "How much nearer the footage has to be to hide it. Helps when the ground eats into the bottom. Scanned people are measured without it");
        if (mesh) {
            toggle(f, "Casts shadows", "spatialCast", [](const Object& x) { return x.castShadow; }, [](Object& x, bool on) { x.castShadow = on; });
            toggle(f, "Receives shadows", "spatialReceive", [](const Object& x) { return x.receiveShadow; }, [](Object& x, bool on) { x.receiveShadow = on; });
            toggle(f, "Always faces the camera", "spatialBillboard", [](const Object& x) { return x.billboard; }, [](Object& x, bool on) { x.billboard = on; });
            toggle(f, "Show back faces", "spatialTwoSided", [](const Object& x) { return x.doubleSided; }, [](Object& x, bool on) { x.doubleSided = on; });
        }
    }
}

void SpatialPanel::worldNumber(const QString& label, const char* name, const std::function<double(const Scene&)>& get,
                               const std::function<void(Scene&, double)>& put, double low, double high, double step, int decimals, const QString& tip) {
    auto* box = spinner(world, name, low, high, step, decimals);
    box->setAccessibleName(label);
    box->setToolTip(tip);
    connect(box, &QDoubleSpinBox::valueChanged, this, [this, put, label](double value) {
        if (!updating) editor->edit(QString("Change %1").arg(label), [&](Scene& s) { put(s, value); });
    });
    connect(box, &QAbstractSpinBox::editingFinished, editor, &SpatialEditor::finishGesture);
    worldForm.updates.push_back([this, box, get] { box->setValue(get(editor->scene())); });
    worldForm.layout->addRow(label, box);
}

void SpatialPanel::worldToggle(const QString& label, const char* name, const std::function<bool(const Scene&)>& get,
                               const std::function<void(Scene&, bool)>& put, const QString& tip) {
    auto* box = new QCheckBox(label, world);
    box->setObjectName(name);
    box->setToolTip(tip);
    connect(box, &QCheckBox::toggled, this, [this, put, label](bool on) {
        if (updating) return;
        editor->finishGesture();
        editor->edit(label, [&](Scene& s) { put(s, on); });
    });
    worldForm.updates.push_back([this, box, get] { box->setChecked(get(editor->scene())); });
    worldForm.layout->addRow(box);
}

void SpatialPanel::worldColor(const QString& label, const char* name, const std::function<QColor(const Scene&)>& get,
                              const std::function<void(Scene&, const QColor&)>& put) {
    auto* swatch = new QToolButton(world);
    swatch->setObjectName(name);
    swatch->setAccessibleName(label);
    connect(swatch, &QToolButton::clicked, this, [this, label, get, put] {
        const QColor picked = QColorDialog::getColor(get(editor->scene()), this, label);
        if (!picked.isValid()) return;
        editor->finishGesture();
        editor->edit(QString("Change %1").arg(label), [&](Scene& s) { put(s, picked); });
    });
    worldForm.updates.push_back([this, swatch, get] { paintSwatch(swatch, get(editor->scene())); });
    worldForm.layout->addRow(label, swatch);
}

void SpatialPanel::buildWorld() {
    auto* form = new QFormLayout(world);
    form->setContentsMargins(UiMetrics::tight, UiMetrics::tight, UiMetrics::tight, UiMetrics::inset);
    form->setHorizontalSpacing(UiMetrics::gap);
    form->setVerticalSpacing(3);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    worldForm.layout = form;
    section(worldForm, "SURROUNDINGS");
    worldNumber("Ambient light", "worldAmbient", [](const Scene& s) { return s.world.ambient; }, [](Scene& s, double v) { s.world.ambient = v; }, 0, 10, 0.05, 2);
    worldColor("Sky", "worldSky", [](const Scene& s) { return s.world.sky; }, [](Scene& s, const QColor& c) { s.world.sky = c; });
    worldColor("Ground", "worldGround", [](const Scene& s) { return s.world.ground; }, [](Scene& s, const QColor& c) { s.world.ground = c; });
    auto* host = new QWidget(world);
    auto* row = new QHBoxLayout(host);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(3);
    auto* choose = new QToolButton(host);
    choose->setObjectName("worldEnvironment");
    choose->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(choose, &QToolButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, "Environment Picture", {}, "360° pictures (*.hdr *.png *.jpg *.jpeg)");
        if (path.isEmpty()) return;
        editor->finishGesture();
        editor->edit("Change environment", [&](Scene& s) { s.world.environment = path; });
    });
    auto* clear = new QToolButton(host);
    clear->setIcon(VectorIcon::create(VectorIcon::Type::Clear));
    clear->setToolTip("Back to the sky and ground colors");
    clear->setAutoRaise(true);
    connect(clear, &QToolButton::clicked, this, [this] {
        editor->finishGesture();
        editor->edit("Remove environment", [&](Scene& s) { s.world.environment.clear(); });
    });
    row->addWidget(choose, 1);
    row->addWidget(clear);
    worldForm.updates.push_back([this, choose] {
        const QString path = editor->scene().world.environment;
        choose->setText(path.isEmpty() ? "Choose…" : (QFileInfo::exists(resolveAsset(path)) ? "" : "Missing: ") + QFileInfo(path).fileName());
        choose->setToolTip(path.isEmpty() ? "A 360° picture or HDR that lights the scene and shows in reflections" : path);
    });
    form->addRow("Environment", host);
    worldNumber("Turn", "worldTurn", [](const Scene& s) { return s.world.environmentTurn; }, [](Scene& s, double v) { s.world.environmentTurn = v; }, -360, 360, 5, 0);
    worldNumber("Reflections", "worldReflections", [](const Scene& s) { return s.world.reflections; }, [](Scene& s, double v) { s.world.reflections = v; }, 0, 3, 0.05, 2);
    section(worldForm, "SHADOWS");
    worldToggle("Shadows", "worldShadows", [](const Scene& s) { return s.world.shadows; }, [](Scene& s, bool on) { s.world.shadows = on; });
    worldNumber("Strength", "worldShadowStrength", [](const Scene& s) { return s.world.shadowStrength; }, [](Scene& s, double v) { s.world.shadowStrength = v; }, 0, 1, 0.05, 2);
    worldToggle("Contact shading", "worldOcclusion", [](const Scene& s) { return s.world.occlusion; }, [](Scene& s, bool on) { s.world.occlusion = on; },
                "Darkens the creases where objects meet");
    worldNumber("Amount", "worldOcclusionStrength", [](const Scene& s) { return s.world.occlusionStrength; }, [](Scene& s, double v) { s.world.occlusionStrength = v; }, 0, 1, 0.05, 2);
    section(worldForm, "FOG");
    worldToggle("Fog", "worldFog", [](const Scene& s) { return s.world.fog; }, [](Scene& s, bool on) { s.world.fog = on; }, "Covers the footage too when it has a depth map");
    worldColor("Color", "worldFogColor", [](const Scene& s) { return s.world.fogColor; }, [](Scene& s, const QColor& c) { s.world.fogColor = c; });
    worldNumber("Starts at", "worldFogStart", [](const Scene& s) { return s.world.fogStart; }, [](Scene& s, double v) { s.world.fogStart = v; }, 0, 1000, 0.5, 1);
    worldNumber("Density", "worldFogDensity", [](const Scene& s) { return s.world.fogDensity; }, [](Scene& s, double v) { s.world.fogDensity = v; }, 0, 5, 0.01, 3);
}

void SpatialPanel::sync() {
    updating = true;
    for (const auto& update : objectForm.updates) update();
    for (const auto& update : worldForm.updates) update();
    world->setEnabled(editor->open());
    updating = false;
}
