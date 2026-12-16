#include "thumbnailcache.h"
#include "engine/videodecoder.h"

#include <QCoreApplication>
#include <QMetaObject>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace {
constexpr size_t kMaxImages = 900;   // ~30 KB each at timeline sizes
constexpr size_t kMaxQueued = 240;   // older requests are dropped
constexpr size_t kMaxDecoders = 3;
}

bool ThumbnailCache::Key::operator<(const Key& other) const {
    if (path != other.path) return path < other.path;
    if (tenths != other.tenths) return tenths < other.tenths;
    return height < other.height;
}

bool ThumbnailCache::Key::operator==(const Key& other) const {
    return path == other.path && tenths == other.tenths && height == other.height;
}

ThumbnailCache& ThumbnailCache::instance() {
    static ThumbnailCache cache;
    return cache;
}

ThumbnailCache::ThumbnailCache() {
    worker_ = std::thread([this] { workerLoop(); });
}

ThumbnailCache::~ThumbnailCache() {
    shutdown();
}

void ThumbnailCache::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ && !worker_.joinable()) return;
        stopping_ = true;
        queue_.clear();
        queued_.clear();
    }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
    idle_.notify_all();
}

void ThumbnailCache::cancelPending() {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.clear();
    queued_.clear();
    idle_.notify_all();
}

QImage ThumbnailCache::thumbnail(const QString& path, double sourceTime, int height) {
    if (path.isEmpty() || height < 8 || !std::isfinite(sourceTime)) return {};
    const Key key{path, static_cast<int>(std::lround(std::max(0.0, sourceTime) * 10.0)), height};
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_ || failed_.count(path)) return {};
    const auto found = images_.find(key);
    if (found != images_.end()) {
        const auto used = std::find(recent_.begin(), recent_.end(), key);
        if (used != recent_.end() && used != recent_.begin()) recent_.splice(recent_.begin(), recent_, used);
        return found->second;
    }
    if (!queued_.count(key)) {
        queue_.push_back(key);
        queued_.insert(key);
        while (queue_.size() > kMaxQueued) {
            queued_.erase(queue_.front());
            queue_.pop_front();
        }
        wake_.notify_one();
    }
    return {};
}

bool ThumbnailCache::failed(const QString& path) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return failed_.count(path) > 0;
}

size_t ThumbnailCache::cachedCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return images_.size();
}

bool ThumbnailCache::waitIdle(int timeoutMs) {
    std::unique_lock<std::mutex> lock(mutex_);
    return idle_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] {
        return (queue_.empty() && !busy_) || stopping_;
    });
}

void ThumbnailCache::notify(const QString& path) {
    // Called with mutex_ held: one queued signal per file until the GUI
    // thread has handled it.
    if (notifyPending_.count(path) || !QCoreApplication::instance()) return;
    notifyPending_.insert(path);
    QMetaObject::invokeMethod(this, [this, path] {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            notifyPending_.erase(path);
        }
        emit updated(path);
    }, Qt::QueuedConnection);
}

void ThumbnailCache::workerLoop() {
    for (;;) {
        Key key;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            idle_.notify_all();
            wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) break;
            // Newest first: what is on screen now.
            key = queue_.back();
            queue_.pop_back();
            queued_.erase(key);
            if (images_.count(key) || failed_.count(key.path)) continue;
            busy_ = true;
        }
        bool openFailed = false;
        QImage image = decode(key, openFailed);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            busy_ = false;
            if (stopping_) break;
            if (openFailed) {
                failed_.insert(key.path);
            } else {
                // A frame that can't be decoded is remembered too (as a null
                // image), so it isn't retried on every repaint.
                const bool decoded = !image.isNull();
                images_[key] = std::move(image);
                recent_.push_front(key);
                while (images_.size() > kMaxImages && !recent_.empty()) {
                    images_.erase(recent_.back());
                    recent_.pop_back();
                }
                if (decoded) notify(key.path);
            }
        }
    }
    decoders_.clear();
    idle_.notify_all();
}

VideoDecoder* ThumbnailCache::decoderFor(const QString& path) {
    const auto found = decoders_.find(path);
    if (found != decoders_.end()) {
        decoderOrder_.remove(path);
        decoderOrder_.push_front(path);
        return found->second.get();
    }
    auto decoder = std::make_unique<VideoDecoder>();
    // Software decoding, no audio: thumbnails never take the hardware
    // decoder or the memory of a preloaded soundtrack from playback.
    if (!decoder->openFile(path.toStdString(), false, false) || decoder->getWidth() <= 0 || decoder->getHeight() <= 0) {
        return nullptr;
    }
    VideoDecoder* raw = decoder.get();
    decoders_[path] = std::move(decoder);
    decoderOrder_.push_front(path);
    while (decoderOrder_.size() > kMaxDecoders) {
        decoders_.erase(decoderOrder_.back());
        decoderOrder_.pop_back();
    }
    return raw;
}

QImage ThumbnailCache::decode(const Key& key, bool& openFailed) {
    VideoDecoder* decoder = decoderFor(key.path);
    if (!decoder) {
        openFailed = true;
        return {};
    }
    // Decode at a reduced size (still at least twice the thumbnail).
    int scale = 1;
    while (scale < 8 && decoder->getHeight() / (scale * 2) >= key.height * 2) scale *= 2;
    decoder->setPlaybackQuality(scale);
    double time = key.tenths / 10.0;
    const double duration = decoder->getDuration();
    const double frame = decoder->getFps() > 1.0 ? 1.0 / decoder->getFps() : 1.0 / 30.0;
    if (duration > 0.0) time = std::clamp(time, 0.0, std::max(0.0, duration - frame));
    DecodedVideoFrame decoded;
    if (!decoder->decodeFrameAt(time, decoded) || decoded.rgbData.empty() || decoded.width <= 0 || decoded.height <= 0 ||
        decoded.rgbData.size() < static_cast<size_t>(decoded.width) * decoded.height * 3) {
        return {};
    }
    const QImage frameImage(decoded.rgbData.data(), decoded.width, decoded.height, decoded.width * 3, QImage::Format_RGB888);
    // scaledToHeight copies: the image no longer refers to the frame buffer.
    return frameImage.scaledToHeight(key.height, Qt::SmoothTransformation);
}
