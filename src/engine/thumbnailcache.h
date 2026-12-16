#ifndef THUMBNAILCACHE_H
#define THUMBNAILCACHE_H

// Small video frames for the clip thumbnails on the timeline (Premiere's
// video track thumbnails), decoded in the background.
//
// One worker thread decodes with its own software decoders (one per file,
// the three most recently used kept open), so thumbnails never compete with
// playback's decoder or block the UI. Requests are answered newest first: the
// part of the timeline being looked at fills in before anything scrolled
// away, and the queue is bounded. Times are rounded to 1/10 s and images are
// kept in a bounded least-recently-used cache.

#include <QImage>
#include <QObject>
#include <QString>

#include <condition_variable>
#include <deque>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

class VideoDecoder;

class ThumbnailCache : public QObject {
    Q_OBJECT
public:
    static ThumbnailCache& instance();

    // The frame of `path` at `sourceTime` (seconds), scaled to `height`
    // pixels. A null image until it has been decoded: the request is queued
    // and updated() follows.
    QImage thumbnail(const QString& path, double sourceTime, int height);
    // True when the file could not be opened (it gets no thumbnails).
    bool failed(const QString& path) const;
    // Drops queued requests (e.g. when the window closes).
    void cancelPending();
    // Stops the worker (application exit); later requests are ignored.
    void shutdown();
    // Test hook: waits until every queued request is done (or timeout).
    bool waitIdle(int timeoutMs);
    // Number of images held (tests and diagnostics).
    size_t cachedCount() const;

signals:
    // New thumbnails of a file are ready (on the GUI thread).
    void updated(const QString& path);

private:
    ThumbnailCache();
    ~ThumbnailCache() override;

    struct Key {
        QString path;
        int tenths = 0; // source time in 1/10 s
        int height = 0;
        bool operator<(const Key& other) const;
        bool operator==(const Key& other) const;
    };
    void workerLoop();
    QImage decode(const Key& key, bool& openFailed);
    VideoDecoder* decoderFor(const QString& path);
    void notify(const QString& path);

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable idle_;
    std::map<Key, QImage> images_;
    std::list<Key> recent_;          // most recently used first
    std::deque<Key> queue_;          // newest at the back
    std::set<Key> queued_;
    std::set<QString> failed_;
    std::set<QString> notifyPending_;
    bool busy_ = false;
    bool stopping_ = false;
    std::thread worker_;

    // Worker thread only.
    std::map<QString, std::unique_ptr<VideoDecoder>> decoders_;
    std::list<QString> decoderOrder_; // most recently used first
};

#endif // THUMBNAILCACHE_H
