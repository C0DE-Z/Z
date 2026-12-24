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
class QMimeData;

class MediaPool : public QWidget {
    Q_OBJECT
public:
    // the mime type of a media item dragged from the bin (its id as utf-8)
    static constexpr const char* kMediaMime = "application/x-z-media";

    // project bin, empty monitor and timeline accept the same video formats
    static QStringList droppedMedia(const QMimeData* data);

    struct Entry {
        QString id;
        QString name;
        QString details;      // "00:00:06:00 · 1920x1080 · 29.97 fps · A+V"
        QString tooltip;
        QString filePath;     // for the thumbnail
        double thumbnailTime = 0.0;
        bool used = true;     // a clip in the sequence uses it
        bool offline = false;
        bool audioOnly = false; // drawn as a waveform glyph, there is no picture
    };

    explicit MediaPool(QWidget* parent = nullptr);
    void setEntries(const std::vector<Entry>& entries);
    // selects the item without emitting signals
    void selectMedia(const QString& id);
    QString currentMediaId() const;
    void clearMedia();
    void clearSelection();
    void setImportShortcutHint(const QString& key);
    int count() const;

signals:
    void mediaSelected(const QString& id);
    // double-click or enter: open in the source monitor
    void mediaActivated(const QString& id);
    void filesDropped(const QStringList& paths);
    void importRequested();
    // right-click "Remove Unused" (media no clip uses)
    void removeUnusedRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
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
