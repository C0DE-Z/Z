#include "waveformcache.h"
#include "audiosource.h"

#include <QDebug>
#include <QMetaObject>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace {
// libswresample upmixes mono to stereo at the -3 dB centre level; undo it so
// a mono file's waveform shows its own sample values.
constexpr float kMonoCompensation = 1.41421356f;
constexpr float kQuantum = 32767.0f;

int16_t quantize(float value) {
    return static_cast<int16_t>(std::lround(std::clamp(value, -1.0f, 1.0f) * kQuantum));
}
} // namespace

WaveformPeaks::WaveformPeaks(int rate, int channels, int64_t capacityFrames)
    : rate_(std::max(1, rate)), channels_(channels == 1 ? 1 : 2) {
    int64_t buckets = std::max<int64_t>(1, (capacityFrames + kBaseBucket - 1) / kBaseBucket);
    for (int level = 0; level < kLevels; ++level) {
        capacity_[static_cast<size_t>(level)] = buckets;
        data_[static_cast<size_t>(level)].assign(static_cast<size_t>(buckets) * channels_ * 2, 0);
        buckets = (buckets + kFanIn - 1) / kFanIn;
    }
}

int64_t WaveformPeaks::bucketFrames(int level) {
    int64_t frames = kBaseBucket;
    for (int i = 0; i < level; ++i) frames *= kFanIn;
    return frames;
}

double WaveformPeaks::readySeconds() const {
    if (complete()) return duration_;
    return static_cast<double>(ready_[0].load(std::memory_order_acquire)) * kBaseBucket / rate_;
}

bool WaveformPeaks::full() const {
    return ready_[0].load(std::memory_order_relaxed) >= capacity_[0];
}

void WaveformPeaks::storeBucket(int level, int64_t index, const float* lowHigh) {
    std::vector<int16_t>& data = data_[static_cast<size_t>(level)];
    for (int c = 0; c < channels_; ++c) {
        const size_t at = (static_cast<size_t>(index) * channels_ + static_cast<size_t>(c)) * 2;
        data[at] = quantize(lowHigh[c * 2]);
        data[at + 1] = quantize(lowHigh[c * 2 + 1]);
    }
    ready_[static_cast<size_t>(level)].store(index + 1, std::memory_order_release);

    // Summarise every kFanIn buckets into the level above.
    if (level + 1 >= kLevels) return;
    auto& partial = partial_[static_cast<size_t>(level) + 1];
    int& count = partialCount_[static_cast<size_t>(level) + 1];
    for (int c = 0; c < channels_; ++c) {
        partial[static_cast<size_t>(c) * 2] = count == 0 ? lowHigh[c * 2] : std::min(partial[static_cast<size_t>(c) * 2], lowHigh[c * 2]);
        partial[static_cast<size_t>(c) * 2 + 1] = count == 0 ? lowHigh[c * 2 + 1]
                                                             : std::max(partial[static_cast<size_t>(c) * 2 + 1], lowHigh[c * 2 + 1]);
    }
    if (++count == kFanIn) {
        count = 0;
        const int64_t upper = ready_[static_cast<size_t>(level) + 1].load(std::memory_order_relaxed);
        if (upper < capacity_[static_cast<size_t>(level) + 1]) storeBucket(level + 1, upper, partial.data());
    }
}

void WaveformPeaks::addFrames(const float* stereo, int frames, float monoScale) {
    for (int i = 0; i < frames; ++i) {
        if (full()) return;
        for (int c = 0; c < channels_; ++c) {
            const float value = channels_ == 1 ? stereo[static_cast<size_t>(i) * 2] * monoScale
                                               : stereo[static_cast<size_t>(i) * 2 + static_cast<size_t>(c)];
            float& low = open_[static_cast<size_t>(c) * 2];
            float& high = open_[static_cast<size_t>(c) * 2 + 1];
            if (pending_ == 0) {
                low = value;
                high = value;
            } else {
                low = std::min(low, value);
                high = std::max(high, value);
            }
        }
        ++framesSeen_;
        if (++pending_ == kBaseBucket) {
            pending_ = 0;
            storeBucket(0, ready_[0].load(std::memory_order_relaxed), open_.data());
        }
    }
}

void WaveformPeaks::finish() {
    if (pending_ > 0 && !full()) {
        pending_ = 0;
        storeBucket(0, ready_[0].load(std::memory_order_relaxed), open_.data());
    }
    // Close partially filled upper buckets (the file's tail).
    for (int level = 1; level < kLevels; ++level) {
        int& count = partialCount_[static_cast<size_t>(level)];
        if (count == 0) continue;
        count = 0;
        const int64_t index = ready_[static_cast<size_t>(level)].load(std::memory_order_relaxed);
        if (index < capacity_[static_cast<size_t>(level)]) {
            // storeBucket would also feed the level above; finish handles that level next.
            std::vector<int16_t>& data = data_[static_cast<size_t>(level)];
            const auto& partial = partial_[static_cast<size_t>(level)];
            for (int c = 0; c < channels_; ++c) {
                const size_t at = (static_cast<size_t>(index) * channels_ + static_cast<size_t>(c)) * 2;
                data[at] = quantize(partial[static_cast<size_t>(c) * 2]);
                data[at + 1] = quantize(partial[static_cast<size_t>(c) * 2 + 1]);
            }
            ready_[static_cast<size_t>(level)].store(index + 1, std::memory_order_release);
            if (level + 1 < kLevels) {
                auto& above = partial_[static_cast<size_t>(level) + 1];
                int& aboveCount = partialCount_[static_cast<size_t>(level) + 1];
                for (int c = 0; c < channels_; ++c) {
                    above[static_cast<size_t>(c) * 2] = aboveCount == 0 ? partial[static_cast<size_t>(c) * 2]
                        : std::min(above[static_cast<size_t>(c) * 2], partial[static_cast<size_t>(c) * 2]);
                    above[static_cast<size_t>(c) * 2 + 1] = aboveCount == 0 ? partial[static_cast<size_t>(c) * 2 + 1]
                        : std::max(above[static_cast<size_t>(c) * 2 + 1], partial[static_cast<size_t>(c) * 2 + 1]);
                }
                ++aboveCount;
            }
        }
    }
    duration_ = static_cast<double>(framesSeen_) / rate_;
    complete_.store(true, std::memory_order_release);
}

void WaveformPeaks::readBucket(int level, int64_t index, int channel, float& low, float& high) const {
    const std::vector<int16_t>& data = data_[static_cast<size_t>(level)];
    const size_t at = (static_cast<size_t>(index) * channels_ + static_cast<size_t>(channel)) * 2;
    low = std::min(low, data[at] / kQuantum);
    high = std::max(high, data[at + 1] / kQuantum);
}

bool WaveformPeaks::range(double from, double to, int channel, float& low, float& high) const {
    if (to < from) std::swap(from, to);
    const double f0 = from * rate_;
    const double f1 = to * rate_;
    if (f1 < 0.0) return false;
    // Coarsest level whose buckets are at most half the requested span.
    const double span = std::max(1.0, f1 - f0);
    int level = 0;
    while (level + 1 < kLevels && static_cast<double>(bucketFrames(level + 1)) * 2.0 <= span) ++level;
    const int64_t size = bucketFrames(level);
    const int64_t ready = ready_[static_cast<size_t>(level)].load(std::memory_order_acquire);
    const int64_t first = std::max<int64_t>(0, static_cast<int64_t>(std::floor(f0 / size)));
    const int64_t last = std::min<int64_t>(ready - 1, static_cast<int64_t>(std::floor(std::max(f0, f1 - 1e-9) / size)));
    if (first > last) return false;
    low = std::numeric_limits<float>::max();
    high = -std::numeric_limits<float>::max();
    for (int64_t bucket = first; bucket <= last; ++bucket) {
        if (channel < 0 || channel >= channels_) {
            for (int c = 0; c < channels_; ++c) readBucket(level, bucket, c, low, high);
        } else {
            readBucket(level, bucket, channel, low, high);
        }
    }
    return true;
}

WaveformCache& WaveformCache::instance() {
    static WaveformCache cache;
    return cache;
}

WaveformCache::WaveformCache() {
    // Two decoders: enough to keep up with imports without competing with
    // playback decoding for every core.
    for (int i = 0; i < 2; ++i) workers_.emplace_back([this] { workerLoop(); });
}

WaveformCache::~WaveformCache() {
    shutdown();
}

void WaveformCache::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ && workers_.empty()) return;
        stopping_ = true;
        queue_.clear();
    }
    wake_.notify_all();
    for (std::thread& worker : workers_) {
        if (worker.joinable()) worker.join();
    }
    workers_.clear();
    idle_.notify_all();
}

std::shared_ptr<const WaveformPeaks> WaveformCache::peaks(const std::string& path, bool queueMissing) {
    if (path.empty()) return nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = entries_.find(path);
    if (found != entries_.end()) return found->second->peaks;
    if (!queueMissing || stopping_) return nullptr;
    entries_[path] = std::make_shared<Entry>();
    queue_.push_back(path);
    wake_.notify_one();
    return nullptr;
}

double WaveformCache::progress(const std::string& path) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = entries_.find(path);
    if (found == entries_.end()) return 0.0;
    return found->second->failed ? -1.0 : found->second->progress;
}

void WaveformCache::invalidate(const std::string& path) {
    std::lock_guard lock(mutex_);
    if (path.empty()) {
        for (auto& [_, entry] : entries_) entry->cancelled = true;
        entries_.clear();
        queue_.clear();
    } else if (auto it = entries_.find(path); it != entries_.end()) {
        it->second->cancelled = true;
        entries_.erase(it);
        std::erase(queue_, path);
    }
    idle_.notify_all();
}

bool WaveformCache::waitIdle(int timeoutMs) {
    std::unique_lock<std::mutex> lock(mutex_);
    return idle_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] {
        return (queue_.empty() && busy_ == 0) || stopping_;
    });
}

void WaveformCache::workerLoop() {
    for (;;) {
        std::string path;
        std::shared_ptr<Entry> entry;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) return;
            path = queue_.front();
            queue_.pop_front();
            entry = entries_.at(path);
            ++busy_;
        }
        decode(path, *entry);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            --busy_;
        }
        idle_.notify_all();
    }
}

void WaveformCache::notify(const std::string& path) {
    const QString name = QString::fromStdString(path);
    QMetaObject::invokeMethod(this, [this, name] { emit updated(name); }, Qt::QueuedConnection);
}

void WaveformCache::decode(const std::string& path, Entry& entry) {
    const auto stopping = [&] {
        std::lock_guard lock(mutex_);
        return stopping_ || entry.cancelled;
    };
    const auto fail = [&] {
        {
            std::lock_guard lock(mutex_);
            if (stopping_ || entry.cancelled) return;
            entry.failed = true;
        }
        notify(path);
    };
    AudioSourceReader probe;
    if (!probe.open(path, 48000)) return fail();
    // Decode at the file's own rate: the peaks are its samples, not a resampled copy.
    const int rate = std::clamp(probe.sourceSampleRate(), 8000, 384000);
    const int channels = probe.sourceChannels() == 1 ? 1 : 2;
    const double duration = probe.durationSeconds();
    const float monoScale = channels == 1 ? kMonoCompensation : 1.0f;
    // Retry with more capacity if the container underestimates duration.
    int64_t capacity = duration > 0.0 ? static_cast<int64_t>(duration * rate * 1.02) + rate : static_cast<int64_t>(rate) * 600;
    const auto started = std::chrono::steady_clock::now();
    for (int attempt = 0; attempt < 6; ++attempt) {
        AudioSourceReader reader;
        if (!reader.open(path, rate)) break;
        auto peaks = std::make_shared<WaveformPeaks>(rate, channels, capacity);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || entry.cancelled) return;
            entry.peaks = peaks;
        }
        std::vector<float> buffer(8192 * 2);
        auto lastNotify = std::chrono::steady_clock::now();
        bool overflow = false;
        for (;;) {
            if (stopping()) return;
            const int got = reader.read(buffer.data(), 8192);
            if (got <= 0) break;
            peaks->addFrames(buffer.data(), got, monoScale);
            if (peaks->full()) {
                overflow = true;
                break;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now - lastNotify > std::chrono::milliseconds(250)) {
                lastNotify = now;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    entry.progress = duration > 0.0 ? std::min(0.99, peaks->readySeconds() / duration) : 0.5;
                }
                notify(path);
            }
        }
        if (overflow) {
            capacity *= 2;
            continue;
        }
        peaks->finish();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || entry.cancelled) return;
            entry.progress = 1.0;
        }
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        qInfo().noquote() << QString("[Waveform] %1: %2 s of audio (%3 Hz, %4) in %5 s")
                                 .arg(QString::fromStdString(path).section('/', -1).section('\\', -1))
                                 .arg(peaks->durationSeconds(), 0, 'f', 1).arg(rate)
                                 .arg(channels == 1 ? "mono" : "stereo").arg(seconds, 0, 'f', 2);
        notify(path);
        return;
    }
    fail();
}
