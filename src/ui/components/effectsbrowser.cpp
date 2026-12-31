#include "effectsbrowser.h"
#include "ui/editorcontrols.h"
#include "core/audiotransitions.h"
#include "engine/builtineffects.h"
#include "engine/pluginmanager.h"
#include "spatial/presets.h"
#include <QHBoxLayout>
#include <QPushButton>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QSignalBlocker>
#include <QStyleOptionComboBox>
#include <QStylePainter>
#include <QTreeWidgetItemIterator>
#include <functional>
#include <QDir>
#include <algorithm>
#include <vector>

EffectTargetCombo::EffectTargetCombo(QWidget* parent) : QComboBox(parent) {
    setFocusPolicy(Qt::StrongFocus);
}

void EffectTargetCombo::wheelEvent(QWheelEvent* event) {
    event->ignore(); // let the enclosing stack scroll instead
}

// long mask names get an ellipsis instead of a hard clip
void EffectTargetCombo::paintEvent(QPaintEvent*) {
    QStylePainter painter(this);
    QStyleOptionComboBox option;
    initStyleOption(&option);
    painter.drawComplexControl(QStyle::CC_ComboBox, option);
    const QRect field = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, this);
    const int icon = option.currentIcon.isNull() ? 0 : option.iconSize.width() + 4;
    option.currentText = option.fontMetrics.elidedText(option.currentText, Qt::ElideRight, std::max(0, field.width() - icon - 2));
    painter.drawControl(QStyle::CE_ComboBoxLabel, option);
}

EffectsBrowser::EffectsBrowser(QWidget* parent) : QWidget(parent) {
    this->setObjectName("effectsContainer");
    this->setAttribute(Qt::WA_StyledBackground, true);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    QHBoxLayout* headerLayout = new QHBoxLayout();
    headerLayout->setContentsMargins(0, 0, 0, 0);

    QLabel* title = new QLabel("EFFECTS LIBRARY", this);
    title->setProperty("zRole", "section");
    headerLayout->addWidget(title, 1);

    stackButton = new QPushButton("Active effects", this);
    stackButton->setObjectName("showActiveEffects");
    stackButton->setToolTip("See applied effects and choose which masks they affect");
    connect(stackButton, &QPushButton::clicked, this, &EffectsBrowser::activeEffectsRequested);
    headerLayout->addWidget(stackButton);
    layout->addLayout(headerLayout);

    auto* targetRow = new QHBoxLayout();
    targetRow->addWidget(new QLabel("Apply to", this));
    target = new EffectTargetCombo(this);
    target->setObjectName("libraryTarget");
    target->setAccessibleName("Apply effect to");
    target->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    target->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    target->addItems({"Clip", "Layer"});
    targetRow->addWidget(target, 1);
    layout->addLayout(targetRow);
    connect(target, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        emit scopeRequested(index == 1);
    });

    searchBar = new QLineEdit(this);
    searchBar->setPlaceholderText("Search effects & transitions…");
    searchBar->setObjectName("effectSearch");
    searchBar->setAccessibleName("Search effects and transitions");
    enableClearButton(searchBar, "Clear effect search");
    searchBar->installEventFilter(this);
    layout->addWidget(searchBar);

    effectsTree = new QTreeWidget(this);
    effectsTree->setHeaderHidden(true);
    effectsTree->setDragEnabled(true);
    effectsTree->setIndentation(16);
    effectsTree->setToolTip("Double-click to apply, or drag to a clip. Drop transitions on a cut.");
    effectsTree->installEventFilter(this);
    layout->addWidget(effectsTree, 1);

    connect(searchBar, &QLineEdit::textChanged, this, &EffectsBrowser::onSearchTextChanged);
    connect(searchBar, &QLineEdit::returnPressed, this, &EffectsBrowser::applyCurrent);
    connect(effectsTree, &QTreeWidget::itemDoubleClicked, this, &EffectsBrowser::applyCurrent);
    connect(effectsTree, &QTreeWidget::currentItemChanged, this, &EffectsBrowser::updateApplyButton);

    hint = new QLabel(this);
    hint->setObjectName("effectHint");
    hint->setWordWrap(true);
    hint->setProperty("zRole", "hint");
    layout->addWidget(hint);
    applyButton = new QPushButton(this);
    applyButton->setObjectName("applyEffectButton");
    connect(applyButton, &QPushButton::clicked, this, &EffectsBrowser::applyCurrent);
    layout->addWidget(applyButton);

    populateEffects();
}

void EffectsBrowser::populateEffects() {
    effectsTree->clear();

    // built-in (decoder) effects and shader plugins share one category tree,
    // so related effects sit together whatever they are implemented with
    QTreeWidgetItem* effectsFolder = new QTreeWidgetItem(effectsTree);
    effectsFolder->setText(0, "Effects");

    QTreeWidgetItem* transitionsFolder = new QTreeWidgetItem(effectsTree);
    transitionsFolder->setText(0, "Transitions");

    auto addItem = [](QTreeWidgetItem* parent, const QString& label, const QString& id, const QString& description) {
        auto* item = new QTreeWidgetItem(parent);
        item->setText(0, label);
        item->setData(0, Qt::UserRole, id);
        const QString hint = QString("Double-click or drag onto the timeline to apply %1").arg(label);
        item->setToolTip(0, description.isEmpty() ? hint : description + "\n\n" + hint);
    };

    auto getOrCreateFolder = [](QTreeWidgetItem* root, const QString& categoryPath) -> QTreeWidgetItem* {
        if (categoryPath.isEmpty()) return root;
        QString normalized = QString(categoryPath).replace('\\', '/');
        QStringList parts = normalized.split('/', Qt::SkipEmptyParts);
        QTreeWidgetItem* current = root;
        for (const QString& part : parts) {
            QTreeWidgetItem* found = nullptr;
            for (int i = 0; i < current->childCount(); ++i) {
                if (current->child(i)->text(0) == part) {
                    found = current->child(i);
                    break;
                }
            }
            if (!found) {
                found = new QTreeWidgetItem(current);
                found->setText(0, part);
            }
            current = found;
        }
        return current;
    };

    struct Entry {
        QString category;
        QString name;
        QString id;
        QString description;
    };
    std::vector<Entry> effects;
    std::vector<Entry> transitions;
    for (const auto& builtin : BuiltinEffects::all()) {
        effects.push_back({builtin.category, builtin.name, builtin.id, builtin.description});
    }
    for (const auto& plugin : PluginManager::instance().getPlugins()) {
        // object masks are renderer-owned editor functionality, not stack effects
        if (plugin.id == "object_mask") {
            continue;
        }
        // a shader file using a built-in id (for example left over from an
        // older release) would only list the built-in effect a second time
        if (BuiltinEffects::find(plugin.id)) {
            continue;
        }
        const QString description = plugin.description == "No description"
            ? QString() : QString::fromStdString(plugin.description);
        Entry entry{QString::fromStdString(plugin.category), QString::fromStdString(plugin.name),
                    QString::fromStdString(plugin.id), description};
        if (entry.category.startsWith("Transitions", Qt::CaseInsensitive)) {
            transitions.push_back(entry);
        } else {
            effects.push_back(entry);
        }
    }

    auto byCategoryThenName = [](const Entry& a, const Entry& b) {
        if (a.category.isEmpty() != b.category.isEmpty()) return b.category.isEmpty();
        const int byCategory = QString::compare(a.category, b.category, Qt::CaseInsensitive);
        if (byCategory != 0) return byCategory < 0;
        return QString::compare(a.name, b.name, Qt::CaseInsensitive) < 0;
    };
    std::sort(effects.begin(), effects.end(), byCategoryThenName);
    std::sort(transitions.begin(), transitions.end(), byCategoryThenName);

    for (const auto& entry : effects) {
        addItem(getOrCreateFolder(effectsFolder, entry.category), entry.name, entry.id, entry.description);
    }
    // "Transitions/Glitch" -> transitions > glitch
    for (const auto& entry : transitions) {
        addItem(getOrCreateFolder(transitionsFolder, entry.category.section('/', 1)), entry.name, entry.id, entry.description);
    }

    // scenes come with their own clip, so there is nothing to drag them onto
    auto* scenesFolder = new QTreeWidgetItem(effectsTree);
    scenesFolder->setText(0, "3D Scenes");
    for (const auto& preset : Spatial::Presets::all()) {
        auto* item = new QTreeWidgetItem(scenesFolder);
        item->setText(0, QString::fromLatin1(preset.name));
        item->setData(0, Qt::UserRole, QString::fromLatin1(preset.id));
        item->setToolTip(0, QString("%1%2\n\nDouble-click to put it over the shot at the playhead").arg(QString::fromLatin1(preset.description), preset.wantsDepth ? ". Needs depth maps" : ""));
        item->setFlags(item->flags() & ~Qt::ItemIsDragEnabled);
    }

    // audio transitions (crossfades) are built in, applied to audio edits
    QTreeWidgetItem* audioTransitionsFolder = new QTreeWidgetItem(effectsTree);
    audioTransitionsFolder->setText(0, "Audio Transitions");
    QTreeWidgetItem* crossfadeFolder = getOrCreateFolder(audioTransitionsFolder, "Crossfade");
    for (const auto& info : AudioTransitions::all()) {
        addItem(crossfadeFolder, QString::fromUtf8(info.name), QString::fromUtf8(info.id), QString::fromUtf8(info.description));
    }

    effectsTree->expandItem(effectsFolder);
    effectsTree->expandItem(transitionsFolder);
    onSearchTextChanged(searchBar->text());
}

void EffectsBrowser::focusSearch() {
    searchBar->setFocus(Qt::ShortcutFocusReason);
    searchBar->selectAll();
}

void EffectsBrowser::setTarget(const QString& clip, const QString& layer, bool layerScope, bool locked, int activeCount) {
    const QSignalBlocker blocked(target);
    target->setItemText(0, clip.isEmpty() ? "Clip · select a video clip" : "Clip · " + clip);
    target->setItemText(1, layer.isEmpty() ? "Layer · select a video track" : "Layer · " + layer);
    target->setCurrentIndex(layerScope ? 1 : 0);
    target->setToolTip(target->currentText() + "\nClip affects one clip. Layer affects its whole track. Transitions apply at a cut.");
    hasTarget = !(layerScope ? layer : clip).isEmpty();
    targetLocked = locked;
    stackButton->setText(QString("Active effects (%1)").arg(activeCount));
    updateApplyButton();
}

void EffectsBrowser::onSearchTextChanged(const QString& text) {
    // match words across both the category and the effect (e.g. "audio fade")
    const auto words = text.toLower().split(' ', Qt::SkipEmptyParts);
    QTreeWidgetItem* first = nullptr;
    std::function<bool(QTreeWidgetItem*, QString)> visit = [&](QTreeWidgetItem* item, QString path) {
        path += ' ' + item->text(0).toLower();
        const bool leaf = item->data(0, Qt::UserRole).isValid();
        bool visible = leaf && std::all_of(words.begin(), words.end(), [&](const QString& word) { return path.contains(word); });
        if (visible && !first) first = item;
        for (int i = 0; i < item->childCount(); ++i) {
            if (visit(item->child(i), path)) visible = true;
        }
        item->setHidden(!visible);
        if (!leaf && visible && !words.empty()) item->setExpanded(true);
        return visible;
    };
    for (int i = 0; i < effectsTree->topLevelItemCount(); ++i) visit(effectsTree->topLevelItem(i), {});
    effectsTree->setCurrentItem(words.empty() ? nullptr : first);
    updateApplyButton();
}

bool EffectsBrowser::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() != QEvent::KeyPress && event->type() != QEvent::ShortcutOverride) return false;
    const int key = static_cast<QKeyEvent*>(event)->key();
    const bool navigate = watched == searchBar && (key == Qt::Key_Up || key == Qt::Key_Down);
    const bool enterTree = watched == effectsTree && (key == Qt::Key_Return || key == Qt::Key_Enter);
    const bool clear = key == Qt::Key_Escape && !searchBar->text().isEmpty();
    if (!navigate && !enterTree && !clear) return false;
    if (event->type() == QEvent::ShortcutOverride) {
        event->accept();
        return true;
    }
    if (clear) {
        searchBar->clear();
    } else if (enterTree) {
        applyCurrent();
    } else {
        auto* current = effectsTree->currentItem();
        QTreeWidgetItemIterator it(effectsTree, QTreeWidgetItemIterator::NotHidden);
        QList<QTreeWidgetItem*> matches;
        for (; *it; ++it) {
            if ((*it)->data(0, Qt::UserRole).isValid()) matches.append(*it);
        }
        if (!matches.isEmpty()) {
            const int count = static_cast<int>(matches.size());
            const int index = static_cast<int>(matches.indexOf(current));
            const int next = index < 0 ? 0 : (index + count + (key == Qt::Key_Down ? 1 : -1)) % count;
            effectsTree->setCurrentItem(matches[next]);
            effectsTree->scrollToItem(matches[next]);
        }
    }
    return true;
}

void EffectsBrowser::updateApplyButton() {
    auto* item = effectsTree->currentItem();
    const bool selected = item && !item->isHidden() && item->data(0, Qt::UserRole).isValid();
    auto* root = item;
    while (root && root->parent()) root = root->parent();
    const bool transition = selected && root->text(0).endsWith("Transitions");
    const bool scene = selected && item->data(0, Qt::UserRole).toString().startsWith("spatial:");
    applyButton->setText(transition ? "Apply at cut" : scene ? "Add to timeline" : "Apply effect");
    applyButton->setEnabled(selected && (transition || scene || (hasTarget && !targetLocked)));
    if (!selected && !searchBar->text().trimmed().isEmpty() && !item) {
        hint->setText("No matches. Try a shorter name or clear the search.");
    } else if (scene) {
        hint->setText("Goes on a track above the shot at the playhead. Change it in the Spatial FX workspace.");
    } else if (transition) {
        hint->setText("Move the playhead to a cut, or drag the transition between two clips.");
    } else if (targetLocked) {
        hint->setText("Unlock the track to change its effects.");
    } else if (!hasTarget) {
        hint->setText(target->currentIndex() ? "Select a video track to apply a layer effect." : "Select a video clip or drag an effect onto one.");
    } else {
        hint->setText("Double-click or press Enter to apply. Drag to target another clip.");
    }
}

void EffectsBrowser::applyCurrent() {
    auto* item = effectsTree->currentItem();
    if (!item || item->isHidden() || !applyButton->isEnabled()) return;
    const QString id = item->data(0, Qt::UserRole).toString();
    if (!id.isEmpty()) emit effectRequested(id);
}
