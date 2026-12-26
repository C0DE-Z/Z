#include "mediapool.h"
#include "ui/editorcontrols.h"
#include "ui/thememanager.h"

#include "engine/thumbnailcache.h"
#include "media/mediatypes.h"

#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QUrl>

#include <algorithm>

// the list: drags carry only the media id (never the generic item data,
// which the timeline would read as an effect name)
class MediaPool::MediaList : public QListWidget {
public:
    explicit MediaList(MediaPool* owner) : QListWidget(owner), pool(owner) {
        setObjectName("mediaList");
        setAccessibleName("Project media");
        setMinimumHeight(46);
        setTextElideMode(Qt::ElideMiddle);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setDragEnabled(true);
        setDragDropMode(QAbstractItemView::DragOnly);
        setSelectionMode(QAbstractItemView::SingleSelection);
        setIconSize(QSize(64, 36));
        setUniformItemSizes(true);
        setSpacing(1);
    }

protected:
    QStringList mimeTypes() const override { return {QString::fromLatin1(MediaPool::kMediaMime)}; }
    QMimeData* mimeData(const QList<QListWidgetItem*>& items) const override {
        if (items.isEmpty()) return nullptr;
        auto* data = new QMimeData();
        data->setData(MediaPool::kMediaMime, items.first()->data(Qt::UserRole).toString().toUtf8());
        return data;
    }
    void contextMenuEvent(QContextMenuEvent* event) override {
        QListWidgetItem* item = itemAt(event->pos());
        QMenu menu(this);
        if (item) {
            const QString id = item->data(Qt::UserRole).toString();
            menu.addAction("Open in Source Monitor", pool, [this, id] { emit pool->mediaActivated(id); });
            menu.addSeparator();
        }
        menu.addAction("Import…", pool, [this] { emit pool->importRequested(); });
        menu.addAction("Remove Unused", pool, [this] { emit pool->removeUnusedRequested(); });
        menu.exec(event->globalPos());
    }

private:
    MediaPool* pool;
};

MediaPool::MediaPool(QWidget* parent) : QWidget(parent) {
    setObjectName("mediaContainer");
    setAttribute(Qt::WA_StyledBackground, true);
    setAcceptDrops(true);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(UiMetrics::gap, UiMetrics::gap, UiMetrics::gap, UiMetrics::gap);
    layout->setSpacing(UiMetrics::gap);

    auto* headerLayout = new QHBoxLayout();
    headerLayout->setContentsMargins(0, 0, 0, 0);
    auto* title = new QLabel("PROJECT MEDIA", this);
    title->setProperty("zRole", "section");
    headerLayout->addWidget(title, 1);
    importButton = new QPushButton("+ Import", this);
    setImportShortcutHint(QString());
    importButton->setProperty("zRole", "secondary");
    connect(importButton, &QPushButton::clicked, this, &MediaPool::importRequested);
    headerLayout->addWidget(importButton);
    layout->addLayout(headerLayout);

    search = new QLineEdit(this);
    search->setObjectName("mediaSearch");
    search->setPlaceholderText("Search media");
    search->setAccessibleName("Search project media");
    enableClearButton(search, "Clear media search");
    search->installEventFilter(this);
    connect(search, &QLineEdit::returnPressed, this, [this] {
        if (!mediaList->isVisible()) return;
        auto* current = mediaList->currentItem();
        if (!current || current->isHidden()) {
            for (int i = 0; i < mediaList->count(); ++i) {
                if (mediaList->isRowHidden(i)) continue;
                mediaList->setCurrentRow(i);
                break;
            }
        }
        const auto id = currentMediaId();
        if (!id.isEmpty()) emit mediaActivated(id);
    });
    connect(search, &QLineEdit::textChanged, this, [this] { applyFilter(); });
    layout->addWidget(search);

    mediaList = new MediaList(this);
    mediaList->setToolTip("Media in this project. Double-click to open in the Source Monitor; drag to the timeline "
                          "(Ctrl inserts). Drop videos, pictures or audio here to import them.");
    layout->addWidget(mediaList, 1);

    emptyLabel = new QLabel("No media yet.\nDrop videos, pictures or audio here or click + Import", this);
    emptyLabel->setObjectName("mediaEmpty");
    emptyLabel->setAlignment(Qt::AlignCenter);
    emptyLabel->setWordWrap(true);
    emptyLabel->setProperty("zRole", "hint");
    layout->addWidget(emptyLabel, 1);

    connect(mediaList, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* item) {
        if (item) emit mediaSelected(item->data(Qt::UserRole).toString());
    });
    connect(mediaList, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        if (item) emit mediaActivated(item->data(Qt::UserRole).toString());
    });
    connect(&ThumbnailCache::instance(), &ThumbnailCache::updated, this, &MediaPool::refreshThumbnails);
    updateEmptyState();
}

bool MediaPool::eventFilter(QObject* watched, QEvent* event) {
    if (watched == search && (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress) &&
        static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape && !search->text().isEmpty()) {
        event->accept();
        if (event->type() == QEvent::KeyPress) search->clear();
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void MediaPool::setEntries(const std::vector<Entry>& newEntries) {
    // refreshed after every timeline edit: nothing to do when nothing changed
    const auto same = [](const Entry& a, const Entry& b) {
        return a.id == b.id && a.name == b.name && a.details == b.details && a.tooltip == b.tooltip &&
               a.filePath == b.filePath && a.used == b.used && a.offline == b.offline && a.thumbnailTime == b.thumbnailTime &&
               a.audioOnly == b.audioOnly;
    };
    if (newEntries.size() == entries.size() &&
        std::equal(newEntries.begin(), newEntries.end(), entries.begin(), same) && mediaList->count() == static_cast<int>(entries.size())) {
        return;
    }
    const QString current = currentMediaId();
    const int scroll = mediaList->verticalScrollBar()->value();
    entries = newEntries;
    const bool blocked = mediaList->blockSignals(true);
    mediaList->clear();
    for (const Entry& entry : entries) {
        auto* item = new QListWidgetItem(QString("%1\n%2").arg(entry.name, entry.details), mediaList);
        item->setData(Qt::UserRole, entry.id);
        item->setToolTip(entry.tooltip);
        item->setData(Qt::AccessibleTextRole, entry.name + ", " + entry.details);
        item->setSizeHint(QSize(0, std::max(46, mediaList->fontMetrics().lineSpacing() * 2 + 10)));
    }
    refreshThumbnails(QString());
    selectMedia(current);
    mediaList->verticalScrollBar()->setValue(scroll);
    mediaList->blockSignals(blocked);
    applyFilter();
}

void MediaPool::refreshThumbnails(const QString& path) {
    for (int i = 0; i < mediaList->count() && i < static_cast<int>(entries.size()); ++i) {
        const Entry& entry = entries[static_cast<size_t>(i)];
        if (!path.isEmpty() && entry.filePath != path) continue;
        QListWidgetItem* item = mediaList->item(i);
        const QImage thumb = entry.offline || entry.filePath.isEmpty() || entry.audioOnly
            ? QImage() : ThumbnailCache::instance().thumbnail(entry.filePath, entry.thumbnailTime, 36);
        QPixmap icon(64, 36);
        icon.fill(QColor(12, 12, 14));
        if (!thumb.isNull()) {
            QPainter painter(&icon);
            const QImage fitted = thumb.scaled(icon.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
            painter.drawImage((icon.width() - fitted.width()) / 2, (icon.height() - fitted.height()) / 2, fitted);
        } else if (entry.audioOnly && !entry.offline) {
            // a few bars of waveform in the audio colour
            QPainter painter(&icon);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(54, 178, 178));
            static constexpr int heights[] = {6, 12, 20, 14, 24, 10, 18, 26, 16, 8, 14, 22, 12, 6};
            int x = 6;
            for (const int h : heights) {
                painter.drawRoundedRect(QRectF(x, (icon.height() - h) / 2.0, 2.5, h), 1.0, 1.0);
                x += 4;
            }
        }
        item->setIcon(QIcon(icon));
    }
}

void MediaPool::applyFilter() {
    const QString text = search ? search->text().trimmed() : QString();
    for (int i = 0; i < mediaList->count(); ++i) {
        QListWidgetItem* item = mediaList->item(i);
        item->setHidden(!text.isEmpty() && !item->text().contains(text, Qt::CaseInsensitive));
    }
    updateEmptyState();
}

void MediaPool::selectMedia(const QString& id) {
    const bool blocked = mediaList->blockSignals(true);
    for (int i = 0; i < mediaList->count(); ++i) {
        if (mediaList->item(i)->data(Qt::UserRole).toString() == id) {
            mediaList->setCurrentRow(i);
            break;
        }
    }
    mediaList->blockSignals(blocked);
}

QString MediaPool::currentMediaId() const {
    const QListWidgetItem* item = mediaList ? mediaList->currentItem() : nullptr;
    return item && !item->isHidden() ? item->data(Qt::UserRole).toString() : QString();
}

int MediaPool::count() const {
    return mediaList ? mediaList->count() : 0;
}

void MediaPool::updateEmptyState() {
    const bool populated = mediaList->count() > 0;
    bool hasVisibleItems = false;
    for (int i = 0; i < mediaList->count() && !hasVisibleItems; ++i) {
        hasVisibleItems = !mediaList->isRowHidden(i);
    }
    emptyLabel->setText(populated ? "No matching media.\nClear the search or try a shorter name."
                                  : "Drop media here or choose Import.");
    emptyLabel->setVisible(!hasVisibleItems);
    mediaList->setVisible(hasVisibleItems);
}

void MediaPool::clearMedia() {
    search->clear();
    entries.clear();
    mediaList->clear();
    updateEmptyState();
}

void MediaPool::clearSelection() {
    mediaList->setCurrentRow(-1);
}

QStringList MediaPool::droppedMedia(const QMimeData* data) {
    if (!data || !data->hasUrls()) return {};
    QStringList paths;
    for (const QUrl& url : data->urls()) {
        if (!url.isLocalFile()) return {};
        const QString path = url.toLocalFile();
        if (!MediaTypes::isImportable(path)) return {};
        paths.append(path);
    }
    return paths;
}

void MediaPool::dragEnterEvent(QDragEnterEvent* event) {
    if (!droppedMedia(event->mimeData()).isEmpty()) event->acceptProposedAction();
}

void MediaPool::dragMoveEvent(QDragMoveEvent* event) {
    if (!droppedMedia(event->mimeData()).isEmpty()) event->acceptProposedAction();
}

void MediaPool::dropEvent(QDropEvent* event) {
    const auto paths = droppedMedia(event->mimeData());
    if (paths.isEmpty()) return;
    event->acceptProposedAction();
    emit filesDropped(paths);
}

void MediaPool::setImportShortcutHint(const QString& key) {
    if (!importButton) return;
    const auto hint = QStringLiteral("Import one or more videos in order on the timeline");
    importButton->setToolTip(key.isEmpty() ? hint : QString("%1 (%2)").arg(hint, key));
}
