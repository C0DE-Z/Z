#include "thumbnailcache.h"
#include "engine/videodecoder.h"

#include <QCoreApplication>
#include <QMetaObject>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <tuple>

namespace {
constexpr size_t kMaxImages = 900;   // ~30 KB each at timeline sizes
constexpr size_t kMaxQueued = 240;   // older requests are dropped
constexpr size_t kMaxDecoders = 3;
}

bool ThumbnailCache::Key::operator<(const Key& other) const {
    return std::tie(path, sourceTime, height, before) < std::tie(other.path, other.sourceTime, other.height, other.before);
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

void ThumbnailCache::invalidate(const QString& path) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) return;
        if (path.isEmpty()) {
            queue_.clear();
            queued_.clear();
            recent_.clear();
            images_.clear();
            failed_.clear();
            expired_.clear();
        } else {
            const auto matches = [&](const Key& key) { return key.path == path; };
            std::erase_if(queue_, matches);
            std::erase_if(queued_, matches);
            std::erase_if(recent_, matches);
            std::erase_if(images_, [&](const auto& item) { return matches(item.first); });
            failed_.erase(path);
        }
        expired_.insert(path);
    }
    wake_.notify_one();
}

QImage ThumbnailCache::thumbnail(const QString& path, double sourceTime, int height, bool queueMissing, Sample sample) {
    if (path.isEmpty() || height < 8 || !std::isfinite(sourceTime)) return {};
    // Reuse nearby samples inside long strips. At a cut, either rounding
    // or dropping the side of the boundary can show the adjacent shot.
    sourceTime = std::max(0.0, sourceTime);
    if (sample == Sample::Nearby) sourceTime = std::round(sourceTime * 10.0) / 10.0;
    const Key key{path, sourceTime, height, sample == Sample::Before};
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_ || failed_.count(path)) return {};
    const auto found = images_.find(key);
    if (!queueMissing) return found == images_.end() ? QImage{} : found->second;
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
        return (queue_.empty() && expired_.empty() && !busy_) || stopping_;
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
            wake_.wait(lock, [this] { return stopping_ || !expired_.empty() || !queue_.empty(); });
            if (stopping_) break;
            if (!expired_.empty()) {
                std::set<QString> closing;
                closing.swap(expired_);
                busy_ = true;
                lock.unlock();
                if (closing.contains(QString{})) {
                    decoders_.clear();
                    decoderOrder_.clear();
                } else {
                    for (const auto& path : closing) {
                        decoders_.erase(path);
                        decoderOrder_.remove(path);
                    }
                }
                lock.lock();
                busy_ = false;
                continue;
            }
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
            if (expired_.contains(QString{}) || expired_.contains(key.path)) continue;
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
    const double duration = decoder->getDuration();
    double time = key.sourceTime;
    if (duration > 0.0 && time >= duration) time = decoder->frameBefore(duration);
    else if (key.before) time = decoder->frameBefore(time);
    DecodedVideoFrame decoded;
    if (!decoder->decodeFrameAt(time, decoded) || decoded.rgbData.empty() || decoded.width <= 0 || decoded.height <= 0 ||
        decoded.rgbData.size() < static_cast<size_t>(decoded.width) * decoded.height * 3) {
        return {};
    }
    const QImage frameImage(decoded.rgbData.data(), decoded.width, decoded.height, decoded.width * 3, QImage::Format_RGB888);
    // scaledToHeight copies: the image no longer refers to the frame buffer.
    return frameImage.scaledToHeight(key.height, Qt::SmoothTransformation);
}
