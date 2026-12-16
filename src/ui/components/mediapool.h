#ifndef MEDIAPOOL_H
#define MEDIAPOOL_H

#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>

#include <vector>

class QLineEdit;

// The Project panel's media bin (Premiere's Project panel): every media file
// in the project with a thumbnail, its length, size and frame rate, whether
// the sequence uses it, a search field, and drag to the timeline. A
// double-click opens the file in the Source Monitor.
class MediaPool : public QWidget {
    Q_OBJECT
public:
    // The mime type of a media item dragged from the bin (its id as UTF-8).
    static constexpr const char* kMediaMime = "application/x-z-media";

    struct Entry {
        QString id;
        QString name;
        QString details;      // "00:00:06:00 · 1920x1080 · 29.97 fps · A+V"
        QString tooltip;
        QString filePath;     // for the thumbnail
        double thumbnailTime = 0.0;
        bool used = true;     // a clip in the sequence uses it
    };

    explicit MediaPool(QWidget* parent = nullptr);
    void setEntries(const std::vector<Entry>& entries);
    // Selects the item without emitting signals.
    void selectMedia(const QString& id);
    QString currentMediaId() const;
    void clearMedia();
    void clearSelection();
    void setImportShortcutHint(const QString& key);
    int count() const;

signals:
    void mediaSelected(const QString& id);
    // Double-click or Enter: open in the Source Monitor.
    void mediaActivated(const QString& id);
    void fileDropped(const QString& filePath);
    void importRequested();
    // Right-click "Remove Unused" (media no clip uses).
    void removeUnusedRequested();

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    class MediaList;
    MediaList* mediaList = nullptr;
    QLabel* emptyLabel = nullptr;
    QPushButton* importButton = nullptr;
    QLineEdit* search = nullptr;
    std::vector<Entry> entries;
    void updateEmptyState();
    void applyFilter();
    void refreshThumbnails(const QString& path);
};

#endif // MEDIAPOOL_H
