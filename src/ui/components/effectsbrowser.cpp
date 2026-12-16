#include "effectsbrowser.h"
#include "core/audiotransitions.h"
#include "engine/builtineffects.h"
#include "engine/pluginmanager.h"
#include <QHBoxLayout>
#include <QPushButton>
#include <QAction>
#include <functional>
#include <QDir>
#include <algorithm>
#include <vector>

EffectsBrowser::EffectsBrowser(QWidget* parent) : QWidget(parent) {
    this->setObjectName("effectsContainer");
    this->setAttribute(Qt::WA_StyledBackground, true);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    QHBoxLayout* headerLayout = new QHBoxLayout();
    headerLayout->setContentsMargins(0, 0, 0, 0);

    QLabel* title = new QLabel("EFFECTS LIBRARY", this);
    title->setStyleSheet("font-weight: bold; color: #FF72AA; letter-spacing: 0.8px; font-size: 10px;");
    headerLayout->addWidget(title, 1);

    layout->addLayout(headerLayout);

    searchBar = new QLineEdit(this);
    searchBar->setPlaceholderText("Search effects & transitions...");
    searchBar->setClearButtonEnabled(true);
    searchBar->setStyleSheet("QLineEdit { background: #08080A; color: #F7F4F6; border: 1px solid #4E4E58; padding: 4px 8px; border-radius: 4px; } QLineEdit:focus { border-color: #FF4F91; background: #111116; }");
    layout->addWidget(searchBar);

    effectsTree = new QTreeWidget(this);
    effectsTree->setHeaderHidden(true);
    effectsTree->setDragEnabled(true);
    effectsTree->setIndentation(16);
    effectsTree->setAnimated(true);
    effectsTree->setToolTip("Drag effect onto clip/timeline, or double-click to apply");
    layout->addWidget(effectsTree, 1);

    connect(searchBar, &QLineEdit::textChanged, this, &EffectsBrowser::onSearchTextChanged);
    connect(effectsTree, &QTreeWidget::itemDoubleClicked, this, &EffectsBrowser::onItemDoubleClicked);

    populateEffects();
}

void EffectsBrowser::populateEffects() {
    effectsTree->clear();

    // Built-in (decoder) effects and shader plugins share one category tree,
    // so related effects sit together whatever they are implemented with.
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
        // Object masks are renderer-owned editor functionality, not stack effects.
        if (plugin.id == "object_mask") {
            continue;
        }
        // A shader file using a built-in id (for example left over from an
        // older release) would only list the built-in effect a second time.
        if (BuiltinEffects::isDecoderEffect(plugin.id)) {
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

    // Categories alphabetically (uncategorised last), effects alphabetically
    // inside each, so variants such as "XOR (Legacy CPU)" and
    // "XOR (Modern GPU)" end up next to each other.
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
    // "Transitions/Glitch" -> Transitions > Glitch.
    for (const auto& entry : transitions) {
        addItem(getOrCreateFolder(transitionsFolder, entry.category.section('/', 1)), entry.name, entry.id, entry.description);
    }

    // Audio transitions (crossfades) are built in, applied to audio edits.
    QTreeWidgetItem* audioTransitionsFolder = new QTreeWidgetItem(effectsTree);
    audioTransitionsFolder->setText(0, "Audio Transitions");
    QTreeWidgetItem* crossfadeFolder = getOrCreateFolder(audioTransitionsFolder, "Crossfade");
    for (const auto& info : AudioTransitions::all()) {
        addItem(crossfadeFolder, QString::fromUtf8(info.name), QString::fromUtf8(info.id), QString::fromUtf8(info.description));
    }

    effectsTree->expandItem(effectsFolder);
    effectsTree->expandItem(transitionsFolder);
}

void EffectsBrowser::onSearchTextChanged(const QString& text) {
    QString query = text.trimmed().toLower();

    std::function<bool(QTreeWidgetItem*)> filterItem = [&](QTreeWidgetItem* item) -> bool {
        if (item->childCount() == 0) {
            bool matches = item->text(0).toLower().contains(query) || query.isEmpty();
            item->setHidden(!matches);
            return matches;
        } else {
            bool anyChildVisible = false;
            for (int i = 0; i < item->childCount(); ++i) {
                if (filterItem(item->child(i))) {
                    anyChildVisible = true;
                }
            }
            item->setHidden(!anyChildVisible && !query.isEmpty());
            if (anyChildVisible && !query.isEmpty()) {
                item->setExpanded(true);
            }
            return anyChildVisible;
        }
    };

    for (int i = 0; i < effectsTree->topLevelItemCount(); ++i) {
        filterItem(effectsTree->topLevelItem(i));
    }
}

void EffectsBrowser::onItemDoubleClicked(QTreeWidgetItem* item, int column) {
    Q_UNUSED(column);
    if (!item || item->childCount() > 0) return;
    QString pluginId = item->data(0, Qt::UserRole).toString();
    emit effectDoubleClicked(pluginId);
}
