#include "mediapool.h"

#include "engine/thumbnailcache.h"

#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QUrl>

#include <algorithm>

// The list: drags carry only the media id (never the generic item data,
// which the timeline would read as an effect name).
class MediaPool::MediaList : public QListWidget {
public:
    explicit MediaList(MediaPool* owner) : QListWidget(owner), pool(owner) {
        setObjectName("mediaList");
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
        menu.addAction("Import...", pool, [this] { emit pool->importRequested(); });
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
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto* headerLayout = new QHBoxLayout();
    headerLayout->setContentsMargins(0, 0, 0, 0);
    auto* title = new QLabel("PROJECT MEDIA", this);
    title->setStyleSheet("font-weight: bold; color: #FF72AA; letter-spacing: 0.8px; font-size: 10px;");
    headerLayout->addWidget(title, 1);
    importButton = new QPushButton("+ Import", this);
    setImportShortcutHint(QString());
    importButton->setStyleSheet("QPushButton { background: #32101F; border: 1px solid #80324F; color: #FFB8D2; padding: 2px 8px; "
                                "font-size: 10px; font-weight: bold; border-radius: 3px; } QPushButton:hover { background: #5C1E38; "
                                "border-color: #FF4F91; color: white; }");
    connect(importButton, &QPushButton::clicked, this, &MediaPool::importRequested);
    headerLayout->addWidget(importButton);
    layout->addLayout(headerLayout);

    search = new QLineEdit(this);
    search->setObjectName("mediaSearch");
    search->setPlaceholderText("Search media");
    search->setClearButtonEnabled(true);
    connect(search, &QLineEdit::textChanged, this, [this] { applyFilter(); });
    layout->addWidget(search);

    mediaList = new MediaList(this);
    mediaList->setToolTip("Media in this project. Double-click to open in the Source Monitor; drag to the timeline "
                          "(Ctrl inserts). Drop video files here to import them.");
    layout->addWidget(mediaList, 1);

    emptyLabel = new QLabel("No media yet.\nDrop video files here or click + Import", this);
    emptyLabel->setAlignment(Qt::AlignCenter);
    emptyLabel->setStyleSheet("color: #918B92; font-size: 10px; padding: 20px;");
    layout->addWidget(emptyLabel);

    connect(mediaList, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* item) {
        if (item) emit mediaSelected(item->data(Qt::UserRole).toString());
    });
    connect(mediaList, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        if (item) emit mediaActivated(item->data(Qt::UserRole).toString());
    });
    connect(&ThumbnailCache::instance(), &ThumbnailCache::updated, this, &MediaPool::refreshThumbnails);
    updateEmptyState();
}

void MediaPool::setEntries(const std::vector<Entry>& newEntries) {
    // Refreshed after every timeline edit: nothing to do when nothing changed.
    const auto same = [](const Entry& a, const Entry& b) {
        return a.id == b.id && a.name == b.name && a.details == b.details && a.tooltip == b.tooltip &&
               a.filePath == b.filePath && a.used == b.used && a.thumbnailTime == b.thumbnailTime;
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
        if (!entry.used) item->setForeground(QColor(150, 144, 156));
        item->setSizeHint(QSize(0, 42));
    }
    refreshThumbnails(QString());
    selectMedia(current);
    mediaList->verticalScrollBar()->setValue(scroll);
    mediaList->blockSignals(blocked);
    applyFilter();
    updateEmptyState();
}

void MediaPool::refreshThumbnails(const QString& path) {
    for (int i = 0; i < mediaList->count() && i < static_cast<int>(entries.size()); ++i) {
        const Entry& entry = entries[static_cast<size_t>(i)];
        if (!path.isEmpty() && entry.filePath != path) continue;
        QListWidgetItem* item = mediaList->item(i);
        const QImage thumb = entry.filePath.isEmpty() ? QImage()
                                                      : ThumbnailCache::instance().thumbnail(entry.filePath, entry.thumbnailTime, 36);
        QPixmap icon(64, 36);
        icon.fill(QColor(12, 12, 14));
        if (!thumb.isNull()) {
            QPainter painter(&icon);
            const QImage fitted = thumb.scaled(icon.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
            painter.drawImage((icon.width() - fitted.width()) / 2, (icon.height() - fitted.height()) / 2, fitted);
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
    return item ? item->data(Qt::UserRole).toString() : QString();
}

int MediaPool::count() const {
    return mediaList ? mediaList->count() : 0;
}

void MediaPool::updateEmptyState() {
    const bool hasItems = mediaList && mediaList->count() > 0;
    if (emptyLabel) emptyLabel->setVisible(!hasItems);
    if (mediaList) mediaList->setVisible(hasItems);
}

void MediaPool::clearMedia() {
    entries.clear();
    mediaList->clear();
    updateEmptyState();
}

void MediaPool::clearSelection() {
    mediaList->clearSelection();
}

void MediaPool::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasUrls()) event->acceptProposedAction();
}

void MediaPool::dragMoveEvent(QDragMoveEvent* event) {
    if (event->mimeData()->hasUrls()) event->acceptProposedAction();
}

void MediaPool::dropEvent(QDropEvent* event) {
    if (!event->mimeData()->hasUrls()) return;
    for (const QUrl& url : event->mimeData()->urls()) {
        if (!url.isLocalFile()) continue;
        const QString path = url.toLocalFile();
        const QString ext = QFileInfo(path).suffix().toLower();
        if (ext == "mp4" || ext == "m4v" || ext == "mov" || ext == "avi" || ext == "mkv" || ext == "webm" || ext == "flv" || ext == "ts") {
            emit fileDropped(path);
            event->acceptProposedAction();
            return;
        }
    }
}

void MediaPool::setImportShortcutHint(const QString& key) {
    if (!importButton) return;
    importButton->setToolTip(key.isEmpty() ? QStringLiteral("Import video clip") : QString("Import video clip (%1)").arg(key));
}
