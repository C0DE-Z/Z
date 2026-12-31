#ifndef THUMBNAILCACHE_H
#define THUMBNAILCACHE_H

// use independent decoders so thumbnail seeks cannot disrupt playback

#include "core/workerthread.h"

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

class VideoDecoder;

class ThumbnailCache : public QObject {
    Q_OBJECT
public:
    static ThumbnailCache& instance();

    enum class Sample { Nearby, At, Before };
    QImage thumbnail(const QString& path, double sourceTime, int height, bool queueMissing = true,
                     Sample sample = Sample::Nearby);
    // true when the file could not be opened (it gets no thumbnails)
    bool failed(const QString& path) const;
    // drop a restored file's previous results, or all sources on a project switch
    void invalidate(const QString& path = {});
    // stops the worker (application exit); later requests are ignored
    void shutdown();
    // test hook: waits until every queued request is done (or timeout)
    bool waitIdle(int timeoutMs);
    // number of images held (tests and diagnostics)
    size_t cachedCount() const;

signals:
    // new thumbnails of a file are ready (on the gui thread)
    void updated(const QString& path);

private:
    ThumbnailCache();
    ~ThumbnailCache() override;

    struct Key {
        QString path;
        double sourceTime = 0.0;
        int height = 0;
        bool before = false;
        bool operator<(const Key& other) const;
        bool operator==(const Key& other) const = default;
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
    std::set<QString> expired_; // worker must also close these decoders; empty path means all
    std::set<QString> notifyPending_;
    bool busy_ = false;
    bool stopping_ = false;
    WorkerThread worker_;

    // worker thread only
    std::map<QString, std::unique_ptr<VideoDecoder>> decoders_;
    std::list<QString> decoderOrder_; // most recently used first
};

#endif // THUMBNAILCACHE_H
