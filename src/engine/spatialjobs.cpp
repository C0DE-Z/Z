#include "engine/spatialjobs.h"

#include "engine/videodecoder.h"

#include <QElapsedTimer>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace Spatial;

namespace SpatialJobs {

void fullSpeed(bool on) {
#ifdef _WIN32
    PROCESS_POWER_THROTTLING_STATE state{PROCESS_POWER_THROTTLING_CURRENT_VERSION, on ? ULONG(PROCESS_POWER_THROTTLING_EXECUTION_SPEED) : 0, 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof state);
#else
    (void)on;
#endif
}

namespace {

// hands work from one stage to the next, never more than a few frames deep
template<class T>
class Belt {
public:
    void push(T value) {
        std::unique_lock<std::mutex> lock(guard);
        room.wait(lock, [&] { return items.size() < 3 || shut; });
        if (!shut) items.push_back(std::move(value));
        ready.notify_one();
    }
    bool pop(T& out) {
        std::unique_lock<std::mutex> lock(guard);
        ready.wait(lock, [&] { return !items.empty() || shut; });
        if (items.empty()) return false;
        out = std::move(items.front());
        items.pop_front();
        room.notify_one();
        return true;
    }
    // whatever is on it still gets through
    void finish() {
        std::lock_guard<std::mutex> lock(guard);
        shut = true;
        ready.notify_all();
        room.notify_all();
    }

private:
    std::mutex guard;
    std::condition_variable ready, room;
    std::deque<T> items;
    bool shut = false;
};

struct Pictured {
    double time = 0.0;
    std::vector<float> luma;
    int width = 0, height = 0;
    DepthModel::Raw raw;
};

std::mutex keptGuard;
std::shared_ptr<DepthModel> kept; // loading takes seconds, trying a setting shouldnt
QString keptKey;

} // namespace

void releaseModels() {
    std::lock_guard<std::mutex> lock(keptGuard);
    kept.reset();
}

DepthOutcome estimateDepth(const DepthJob& job, const Progress& progress) {
    DepthOutcome out;
    const auto tell = [&](double at, const QString& what) {
        if (progress && !progress(at, what)) out.cancelled = true;
        return !out.cancelled;
    };
    if (!tell(0, "Loading the depth model…")) return out;
    // only one job runs at a time, so nobody else can be using it
    const auto model = [&]() -> std::shared_ptr<DepthModel> {
        std::lock_guard<std::mutex> lock(keptGuard);
        const QString key = job.model + '|' + QString::number(int(job.backend));
        if (!kept || keptKey != key) {
            kept.reset();
            auto fresh = std::make_shared<DepthModel>();
            if (!fresh->load(job.model, job.backend, &out.error)) return nullptr;
            kept = fresh;
            keptKey = key;
        }
        return kept;
    }();
    if (!model) return out;
    out.device = model->device();
    VideoDecoder decoder;
    if (!decoder.openFile(job.media.toStdString(), false, false)) {
        out.error = "The footage could not be opened.";
        return out;
    }
    decoder.setSequentialScan(!job.single);
    // the network sees far less than this anyway
    decoder.setPlaybackQuality(std::clamp(std::min(decoder.getWidth(), decoder.getHeight()) / 540, 1, 8));
    const double frameLength = 1.0 / std::max(1.0, decoder.getFps());
    const auto store = DepthStore::open(job.media, job.flavour);
    if (!job.single) store->erase(job.start, job.end);

    std::atomic<bool> stop{false}, full{false};
    Belt<std::shared_ptr<DecodedVideoFrame>> frames;
    Belt<std::shared_ptr<Pictured>> results;
    // qt threads. it crashes quietly inside windows when a plain one that used qt objects ends
    const std::unique_ptr<QThread> reading(QThread::create([&] {
        for (double t = job.start; !stop;) {
            auto frame = std::make_shared<DecodedVideoFrame>();
            if (!decoder.decodeFrameAt(t, *frame, [&] { return stop.load(); }) || frame->rgbData.empty()) break;
            const double at = frame->timestamp;
            if (!job.single && at > job.end + frameLength * 0.25) break;
            frames.push(std::move(frame));
            if (job.single || decoder.isStill()) break;
            const double next = std::max(at + frameLength, t + frameLength * 0.5) + std::max(0.0, job.interval - frameLength) + frameLength * 0.25;
            if (next > job.end + frameLength * 0.5) break;
            t = next;
        }
        frames.finish();
    }));
    const std::unique_ptr<QThread> finishing(QThread::create([&] {
        DepthLine line(job.line);
        std::shared_ptr<Pictured> one;
        while (results.pop(one)) {
            if (stop) continue;
            const DepthMap map = line.next(one->raw.values, one->raw.width, one->raw.height, one->time, one->luma, one->width, one->height);
            if (!store->put(map)) {
                full = true;
                stop = true;
            }
        }
    }));
    reading->start();
    finishing->start();

    QElapsedTimer clock;
    std::shared_ptr<DecodedVideoFrame> frame;
    while (frames.pop(frame)) {
        if (stop) continue;
        auto one = std::make_shared<Pictured>();
        if (!model->infer(*frame, job.detail, one->raw, &out.error)) {
            stop = true;
            continue;
        }
        if (out.frames++ == 0) clock.start(); // the first one also builds the graph
        one->time = frame->timestamp;
        one->width = frame->width;
        one->height = frame->height;
        one->luma.resize(size_t(frame->width) * frame->height);
        for (int y = 0; y < frame->height; ++y) {
            const uint8_t* row = frame->rgbData.data() + size_t(frame->height - 1 - y) * frame->width * 3;
            float* to = one->luma.data() + size_t(y) * frame->width;
            for (int x = 0; x < frame->width; ++x) to[x] = (row[x * 3] * 0.299f + row[x * 3 + 1] * 0.587f + row[x * 3 + 2] * 0.114f) / 255.0f;
        }
        const double at = one->time;
        results.push(std::move(one));
        const double done = job.single ? 1.0 : std::clamp((at - job.start) / std::max(1e-6, job.end - job.start), 0.0, 1.0);
        if (!tell(done, QString("Depth on %1").arg(out.device))) stop = true;
    }
    frames.finish();
    results.finish();
    reading->wait();
    finishing->wait();
    if (out.frames > 1) out.msPerFrame = clock.nsecsElapsed() / 1e6 / (out.frames - 1);
    if (full) out.error = "The depth maps could not be written. Check the free space on the cache drive.";
    else if (!out.frames && out.error.isEmpty() && !out.cancelled) out.error = "There are no frames to work on here.";
    out.ok = out.error.isEmpty() && !out.cancelled;
    return out;
}

} // namespace SpatialJobs
