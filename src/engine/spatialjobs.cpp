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

namespace {

struct Shown {
    double time = 0.0;
    std::shared_ptr<DecodedVideoFrame> frame;
    Tracking::Pyramid grey;
};

Tracking::Pyramid greyOf(const DecodedVideoFrame& f) {
    Tracking::Grey g;
    g.width = f.width;
    g.height = f.height;
    g.values.resize(size_t(f.width) * f.height);
    for (int y = 0; y < f.height; ++y) {
        const uint8_t* row = f.rgbData.data() + size_t(f.height - 1 - y) * f.width * 3;
        float* to = g.values.data() + size_t(y) * f.width;
        for (int x = 0; x < f.width; ++x) to[x] = row[x * 3] * 0.299f + row[x * 3 + 1] * 0.587f + row[x * 3 + 2] * 0.114f;
    }
    return Tracking::Pyramid::of(std::move(g));
}

void trackingSize(VideoDecoder& decoder) {
    // a pixel in a picture about 1000 wide is as exact as footage gets
    decoder.setPlaybackQuality(std::clamp(int(std::lround(decoder.getWidth() / 1000.0)), 1, 8));
}

// every frame from `start` to `end`, read ahead on another thread. false from `use` stops
bool eachFrame(VideoDecoder& decoder, double start, double end, const std::function<bool(Shown&)>& use) {
    const double length = 1.0 / std::max(1.0, decoder.getFps());
    std::atomic<bool> stop{false};
    Belt<std::shared_ptr<Shown>> belt;
    const std::unique_ptr<QThread> reading(QThread::create([&] {
        for (double t = start; !stop;) {
            auto one = std::make_shared<Shown>();
            one->frame = std::make_shared<DecodedVideoFrame>();
            if (!decoder.decodeFrameAt(t, *one->frame, [&] { return stop.load(); }) || one->frame->rgbData.empty()) break;
            one->time = one->frame->timestamp;
            if (one->time > end + length * 0.25) break;
            one->grey = greyOf(*one->frame);
            const double at = one->time;
            belt.push(std::move(one));
            const double next = std::max(at + length, t + length * 0.5) + length * 0.25;
            if (next > end + length * 0.5) break;
            t = next;
        }
        belt.finish();
    }));
    reading->start();
    std::shared_ptr<Shown> one;
    bool whole = true;
    while (belt.pop(one)) {
        if (stop || use(*one)) continue;
        stop = true;
        whole = false;
        belt.finish();
    }
    reading->wait();
    return whole;
}

} // namespace

SurfaceOutcome trackSurface(const SurfaceJob& job, const Progress& progress) {
    SurfaceOutcome out;
    VideoDecoder decoder;
    if (!decoder.openFile(job.media.toStdString(), false, false)) {
        out.error = "The footage could not be opened.";
        return out;
    }
    trackingSize(decoder);
    const double length = 1.0 / std::max(1.0, decoder.getFps()), whole = std::max(length, job.end - (job.backwards ? job.start : job.time));
    double done = 0;
    const auto tell = [&](double step) {
        done += step;
        if (progress && !progress(std::clamp(done / whole, 0.0, 1.0), "Tracking the surface")) out.cancelled = true;
        return !out.cancelled;
    };
    Tracking::SurfaceTracker tracker;
    Tracking::Pyramid first;
    std::vector<SurfaceFrame> later, earlier;
    SurfaceFrame start = job.from;
    const auto take = [&](const Shown& one, std::vector<SurfaceFrame>& into) {
        const auto r = tracker.next(one.grey);
        if (r.lost) {
            if (out.lostAt < 0) out.lostAt = one.time;
            return false;
        }
        SurfaceFrame f;
        f.time = one.time;
        f.corners = r.corners;
        f.confidence = float(r.confidence);
        into.push_back(f);
        return tell(length);
    };
    eachFrame(decoder, job.time, job.end, [&](Shown& one) {
        if (first.empty()) {
            first = one.grey;
            start.time = one.time;
            tracker.begin(one.grey, start.corners);
            return tell(0);
        }
        return take(one, later);
    });
    if (first.empty()) {
        out.error = "There is no frame at the playhead.";
        return out;
    }
    if (job.backwards && !out.cancelled) {
        tracker.begin(first, start.corners);
        // video only plays forwards, so in pieces that are turned around
        double until = start.time - length * 0.5;
        const double piece = 24 * length;
        bool going = true;
        while (going && until > job.start - length * 0.25 && !out.cancelled) {
            std::vector<Shown> held;
            const double from = std::max(job.start, until - piece);
            going = eachFrame(decoder, from, until, [&](Shown& one) {
                if (one.time < until && (held.empty() || one.time > held.back().time + length * 0.25)) held.push_back({one.time, nullptr, std::move(one.grey)});
                return tell(0);
            });
            for (auto it = held.rbegin(); it != held.rend() && going; ++it) going = take(*it, earlier);
            if (held.empty() || from <= job.start) break;
            until = held.front().time - length * 0.25;
        }
    }
    out.track.assign(earlier.rbegin(), earlier.rend());
    start.manual = true;
    out.track.push_back(start);
    out.track.insert(out.track.end(), later.begin(), later.end());
    out.frames = int(out.track.size());
    out.ok = !out.cancelled;
    return out;
}

CameraOutcome solveCamera(const CameraJob& job, const Progress& progress) {
    CameraOutcome out;
    VideoDecoder decoder;
    if (!decoder.openFile(job.media.toStdString(), false, false)) {
        out.error = "The footage could not be opened.";
        return out;
    }
    trackingSize(decoder);
    Solver::Tracks tracks(job.points);
    const double whole = std::max(1e-6, job.end - job.start);
    eachFrame(decoder, job.start, job.end, [&](Shown& one) {
        const DecodedVideoFrame& f = *one.frame;
        tracks.add(one.grey, one.time, [&f](double x, double y) {
            const uint8_t* p = f.rgbData.data() + (size_t(f.height - 1 - std::clamp(int(y), 0, f.height - 1)) * f.width + std::clamp(int(x), 0, f.width - 1)) * 3;
            return qRgb(p[0], p[1], p[2]);
        });
        if (progress && !progress(std::clamp((one.time - job.start) / whole, 0.0, 1.0) * 0.6, "Following points")) out.cancelled = true;
        return !out.cancelled;
    });
    if (out.cancelled) return out;
    out.frames = tracks.frames();
    out.result = Solver::solve(tracks, job.options, [&](double at) { return !progress || progress(0.6 + at * 0.4, "Solving the camera"); });
    out.cancelled = out.result.cancelled;
    out.error = out.result.error;
    out.ok = out.result.ok && !out.cancelled;
    out.result.solve.source = job.media;
    return out;
}

bool rangeFromSolve(const QString& media, Scene& scene, double start, double end) {
    if (scene.depth.maps.isEmpty() || scene.solve.empty() || scene.solve.points.empty()) return false;
    const auto store = DepthStore::open(media, scene.depth.maps);
    std::vector<double> times;
    for (double t : store->times()) if (t >= start - 0.01 && t <= end + 0.01) times.push_back(t);
    std::vector<Reconstruct::Sample> samples;
    const QMatrix4x4 place = scene.solve.alignment();
    for (size_t i = 0; i < times.size(); i += std::max<size_t>(1, times.size() / 12)) {
        const auto map = store->at(times[i], 0.01);
        if (!map) continue;
        const QMatrix4x4 view = scene.cameraPose(0, times[i]).inverted(), lens = projection(scene.solve.fov, scene.solve.aspect, QRectF(0, 0, 1, 1));
        for (const CloudPoint& p : scene.solve.points) {
            const QVector3D at = view.map(place.map(p.position));
            if (at.z() > -0.05f) continue;
            const QVector3D seen = lens.map(at);
            if (std::abs(seen.x()) > 0.98f || std::abs(seen.y()) > 0.98f) continue;
            samples.push_back({map->sample(seen.x() / 2 + 0.5, 0.5 - seen.y() / 2), double(-at.z())});
        }
    }
    return Reconstruct::matchRange(samples, scene.depth);
}

ReconstructOutcome reconstruct(const ReconstructJob& job, const Progress& progress) {
    ReconstructOutcome out;
    const auto tell = [&](double at, const QString& what) {
        if (progress && !progress(at, what)) out.cancelled = true;
        return !out.cancelled;
    };
    const auto store = DepthStore::open(job.media, job.scene.depth.maps);
    const std::vector<double> all = store->times();
    std::vector<double> times;
    if (job.whole) {
        std::vector<double> inside;
        for (double t : all) if (t >= job.start - 0.01 && t <= job.end + 0.01) inside.push_back(t);
        const int count = std::min(int(inside.size()), std::max(2, job.views));
        for (int i = 0; i < count; ++i) times.push_back(inside[size_t(i) * (inside.size() - 1) / size_t(std::max(1, count - 1))]);
        times.erase(std::unique(times.begin(), times.end()), times.end());
    } else {
        double best = -1;
        for (double t : all) if (t <= job.time + 0.01) best = t;
        if (best >= 0 && job.time - best < 0.5) times.push_back(best);
    }
    if (times.empty()) {
        out.error = "There are no depth maps here yet. Make them first.";
        return out;
    }
    VideoDecoder decoder;
    if (!decoder.openFile(job.media.toStdString(), false, false)) {
        out.error = "The footage could not be opened.";
        return out;
    }
    trackingSize(decoder);
    std::vector<Reconstruct::View> views;
    for (size_t i = 0; i < times.size(); ++i) {
        if (!tell(0.4 * double(i) / double(times.size()), "Reading the footage")) return out;
        DecodedVideoFrame frame;
        Reconstruct::View v;
        v.depth = store->at(times[i], 0.01);
        if (!v.depth || !decoder.decodeFrameAt(times[i] + 0.001, frame) || frame.rgbData.empty()) continue;
        v.picture = QImage(frame.width, frame.height, QImage::Format_RGB32);
        for (int y = 0; y < frame.height; ++y) {
            const uint8_t* row = frame.rgbData.data() + size_t(frame.height - 1 - y) * frame.width * 3;
            auto* to = reinterpret_cast<QRgb*>(v.picture.scanLine(y));
            for (int x = 0; x < frame.width; ++x) to[x] = qRgb(row[x * 3], row[x * 3 + 1], row[x * 3 + 2]);
        }
        v.pose = job.scene.cameraPose(times[i] + job.clipOffset, times[i]);
        v.fov = job.scene.fov(times[i] + job.clipOffset);
        v.aspect = double(frame.width) / frame.height;
        v.range = job.scene.depth;
        views.push_back(std::move(v));
    }
    out.views = int(views.size());
    const auto tick = [&](double at) { return tell(0.4 + 0.55 * at, "Building the geometry"); };
    const Mesh mesh = job.points ? Reconstruct::cloud(views, job.settings, tick) : Reconstruct::surface(views, job.settings, tick);
    if (out.cancelled) return out;
    if (mesh.vertices.empty()) {
        out.error = "Nothing was left. Raise the reach, or lower the cleaning.";
        return out;
    }
    if (!MeshFile::savePly(mesh, job.file, &out.error)) return out;
    out.vertices = mesh.vertices.size();
    out.triangles = mesh.indices.size() / 3;
    out.ok = true;
    return out;
}

void releaseModels() {
    std::lock_guard<std::mutex> lock(keptGuard);
    kept.reset();
}

namespace {

struct Bars {
    int left = 0, right = 0, low = 0, high = 0; // the first row is the bottom one
    bool any() const { return left || right || low || high; }
};

Bars barsOf(const DecodedVideoFrame& f) {
    const auto dark = [&](int x, int y) {
        const uint8_t* p = &f.rgbData[(size_t(y) * f.width + x) * 3];
        return p[0] < 20 && p[1] < 20 && p[2] < 20;
    };
    const auto side = [&](bool upright, bool fromEnd) {
        const int length = upright ? f.height : f.width, across = upright ? f.width : f.height;
        for (int n = 0; n < across / 4; ++n) {
            const int at = fromEnd ? across - 1 - n : n;
            int lit = 0;
            for (int k = 0; k < length; ++k) lit += upright ? !dark(at, k) : !dark(k, at);
            // two more, the last lines of a bar are half picture
            if (lit * 50 > length) return n ? n + 2 : 0;
        }
        return 0; // just a dark picture
    };
    return {side(true, false), side(true, true), side(false, false), side(false, true)};
}

void crop(DecodedVideoFrame& f, const Bars& b) {
    const int w = f.width - b.left - b.right, h = f.height - b.low - b.high;
    if (w < 16 || h < 16) return;
    std::vector<uint8_t> kept(size_t(w) * h * 3);
    for (int y = 0; y < h; ++y) std::copy_n(&f.rgbData[(size_t(y + b.low) * f.width + b.left) * 3], size_t(w) * 3, &kept[size_t(y) * w * 3]);
    f.rgbData = std::move(kept);
    f.width = w;
    f.height = h;
}

// back to the size of the picture, with the edges drawn out over the bars. maps have the top row first
DepthMap overBars(const DepthMap& map, const Bars& b, int width, int height) {
    const double sx = double(map.width) / width, sy = double(map.height) / height;
    const int left = int(std::lround(b.left * sx)), right = int(std::lround(b.right * sx));
    const int top = int(std::lround(b.high * sy)), bottom = int(std::lround(b.low * sy));
    DepthMap out;
    out.width = map.width + left + right;
    out.height = map.height + top + bottom;
    out.time = map.time;
    out.values.resize(size_t(out.width) * out.height);
    for (int y = 0; y < out.height; ++y) for (int x = 0; x < out.width; ++x) {
        out.values[size_t(y) * out.width + x] = map.values[size_t(std::clamp(y - top, 0, map.height - 1)) * map.width + size_t(std::clamp(x - left, 0, map.width - 1))];
    }
    return out;
}

} // namespace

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
    // black bars look like something right in front of the lens, so the network doesnt get to see them
    Bars bars{1 << 20, 1 << 20, 1 << 20, 1 << 20};
    for (const double part : {0.1, 0.5, 0.9}) {
        DecodedVideoFrame look;
        const double at = job.single ? job.start : job.start + (job.end - job.start) * part;
        if (!decoder.decodeFrameAt(at, look) || look.rgbData.empty()) continue;
        const Bars here = barsOf(look);
        bars = {std::min(bars.left, here.left), std::min(bars.right, here.right), std::min(bars.low, here.low), std::min(bars.high, here.high)};
        if (job.single) break;
    }
    if (bars.left > 1 << 16) bars = {};
    Belt<std::shared_ptr<DecodedVideoFrame>> frames;
    Belt<std::shared_ptr<Pictured>> results;
    // qt threads. it crashes quietly inside windows when a plain one that used qt objects ends
    const std::unique_ptr<QThread> reading(QThread::create([&] {
        for (double t = job.start; !stop;) {
            auto frame = std::make_shared<DecodedVideoFrame>();
            if (!decoder.decodeFrameAt(t, *frame, [&] { return stop.load(); }) || frame->rgbData.empty()) break;
            const double at = frame->timestamp;
            if (!job.single && at > job.end + frameLength * 0.25) break;
            if (bars.any()) crop(*frame, bars);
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
            DepthMap map = line.next(one->raw.values, one->raw.width, one->raw.height, one->time, one->luma, one->width, one->height);
            if (bars.any()) map = overBars(map, bars, one->width, one->height);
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
