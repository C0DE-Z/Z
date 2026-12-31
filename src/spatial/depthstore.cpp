#include "spatial/depthstore.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <thread>

namespace Spatial {
namespace {

void resize(const std::vector<float>& from, int width, int height, int w, int h, std::vector<float>& out) {
    if (width == w && height == h) {
        out.assign(from.begin(), from.end());
        return;
    }
    out.resize(size_t(w) * h);
    for (int y = 0; y < h; ++y) {
        const float fy = std::clamp((y + 0.5f) * height / h - 0.5f, 0.0f, float(height - 1));
        const int y0 = int(fy), y1 = std::min(height - 1, y0 + 1);
        const float v = fy - y0;
        for (int x = 0; x < w; ++x) {
            const float fx = std::clamp((x + 0.5f) * width / w - 0.5f, 0.0f, float(width - 1));
            const int x0 = int(fx), x1 = std::min(width - 1, x0 + 1);
            const float u = fx - x0;
            out[size_t(y) * w + x] = (from[size_t(y0) * width + x0] * (1 - u) + from[size_t(y0) * width + x1] * u) * (1 - v) +
                                     (from[size_t(y1) * width + x0] * (1 - u) + from[size_t(y1) * width + x1] * u) * v;
        }
    }
}

// mean over a square, in time that doesnt depend on its size
void box(std::vector<float>& a, int w, int h, int r, std::vector<float>& scratch) {
    scratch.resize(a.size());
    for (int y = 0; y < h; ++y) {
        const float* in = a.data() + size_t(y) * w;
        float* out = scratch.data() + size_t(y) * w;
        double sum = 0;
        for (int x = 0; x < std::min(r, w); ++x) sum += in[x];
        for (int x = 0; x < w; ++x) {
            if (x + r < w) sum += in[x + r];
            if (x - r - 1 >= 0) sum -= in[x - r - 1];
            out[x] = float(sum / (std::min(w - 1, x + r) - std::max(0, x - r) + 1));
        }
    }
    std::vector<double> sum(size_t(w), 0.0);
    for (int y = 0; y < std::min(r, h); ++y) for (int x = 0; x < w; ++x) sum[size_t(x)] += scratch[size_t(y) * w + x];
    for (int y = 0; y < h; ++y) {
        const float count = float(std::min(h - 1, y + r) - std::max(0, y - r) + 1);
        const float* enter = y + r < h ? scratch.data() + size_t(y + r) * w : nullptr;
        const float* leave = y - r - 1 >= 0 ? scratch.data() + size_t(y - r - 1) * w : nullptr;
        float* out = a.data() + size_t(y) * w;
        for (int x = 0; x < w; ++x) {
            if (enter) sum[size_t(x)] += enter[x];
            if (leave) sum[size_t(x)] -= leave[x];
            out[x] = float(sum[size_t(x)] / count);
        }
    }
}

// guided filter: edges of the picture become edges of the depth
void refine(std::vector<float>& depth, const std::vector<float>& guide, int w, int h, int r, std::array<std::vector<float>, 10>& work) {
    const float eps = 4e-4f;
    std::vector<float> &meanI = work[0], &meanP = work[1], &corrI = work[2], &corrIp = work[3], &low = work[4], &high = work[5];
    meanI.assign(guide.begin(), guide.end());
    meanP.assign(depth.begin(), depth.end());
    corrI.resize(guide.size());
    corrIp.resize(guide.size());
    for (size_t i = 0; i < guide.size(); ++i) {
        corrI[i] = guide[i] * guide[i];
        corrIp[i] = guide[i] * depth[i];
    }
    const auto together = [&](std::initializer_list<std::vector<float>*> list) {
        std::vector<std::thread> threads;
        size_t slot = 6;
        for (auto* one : list) threads.emplace_back([one, w, h, r, own = &work[slot++]] { box(*one, w, h, r, *own); });
        for (auto& t : threads) t.join();
    };
    together({&meanI, &meanP, &corrI, &corrIp});
    std::vector<float>& a = corrIp;
    std::vector<float>& b = corrI;
    for (size_t i = 0; i < guide.size(); ++i) {
        const float variance = corrI[i] - meanI[i] * meanI[i], covariance = corrIp[i] - meanI[i] * meanP[i];
        const float slope = covariance / (variance + eps);
        a[i] = slope;
        b[i] = meanP[i] - slope * meanI[i];
    }
    together({&a, &b});
    // the filter bleeds a little where the picture is flat, so it stays inside
    // the range the network gave around each pixel
    low.resize(depth.size());
    high.resize(depth.size());
    const int step = std::max(1, r / 2);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        const float* row = depth.data() + size_t(y) * w;
        float lo = row[x], hi = lo;
        for (int dx = step; dx <= r; dx += step) {
            const float p = row[std::max(0, x - dx)], q = row[std::min(w - 1, x + dx)];
            lo = std::min(lo, std::min(p, q));
            hi = std::max(hi, std::max(p, q));
        }
        low[size_t(y) * w + x] = lo;
        high[size_t(y) * w + x] = hi;
    }
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        const size_t i = size_t(y) * w + x;
        float lo = low[i], hi = high[i];
        for (int dy = step; dy <= r; dy += step) {
            const size_t up = size_t(std::max(0, y - dy)) * w + x, down = size_t(std::min(h - 1, y + dy)) * w + x;
            lo = std::min(lo, std::min(low[up], low[down]));
            hi = std::max(hi, std::max(high[up], high[down]));
        }
        depth[i] = std::clamp(a[i] * guide[i] + b[i], lo, hi);
    }
}

// shuffles what it is given
float percentile(std::vector<float>& values, double at) {
    const size_t k = std::min(values.size() - 1, size_t(at * double(values.size())));
    std::nth_element(values.begin(), values.begin() + ptrdiff_t(k), values.end());
    return values[k];
}

} // namespace

DepthMap DepthLine::next(const std::vector<float>& raw, int width, int height, double time, const std::vector<float>& luma, int lumaWidth, int lumaHeight) {
    DepthMap out;
    if (width < 2 || height < 2 || raw.size() != size_t(width) * height) return out;
    // every frame comes back with a scale and an offset of its own. match them to the
    // frame before on whatever didnt move, or the whole shot pumps
    sample.clear();
    for (size_t i = 0; i < raw.size(); i += 7) sample.push_back(raw[i]);
    const float lowest = percentile(sample, 0.01), highest = percentile(sample, 0.99);
    // room above and below for things that come closer later
    float gain = 0.6f / std::max(1e-6f, highest - lowest), offset = 0.1f - lowest * gain;
    cut = false;
    if (!aligned.empty() && alignedWidth == width && alignedHeight == height) {
        residual.assign(raw.size(), 0.0f);
        double a = 0, b = 0;
        double limit = 1e9, correlation = 0;
        for (int round = 0; round < 4; ++round) {
            double n = 0, sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0;
            for (size_t i = 0; i < raw.size(); i += 3) {
                if (std::abs(residual[i]) > limit) continue;
                const double x = raw[i], y = aligned[i];
                n += 1;
                sx += x;
                sy += y;
                sxx += x * x;
                syy += y * y;
                sxy += x * y;
            }
            if (n < 32) break;
            const double vx = sxx / n - sx / n * (sx / n), vy = syy / n - sy / n * (sy / n), c = sxy / n - sx / n * (sy / n);
            correlation = vx > 0 && vy > 0 ? c / std::sqrt(vx * vy) : 0;
            // the ratio of the spreads, a plain fit shrinks a little every frame
            a = vx > 0 ? std::sqrt(vy / vx) : 0;
            b = sy / n - a * sx / n;
            if (round == 0 && correlation < 0.6) break;
            sample.clear();
            for (size_t i = 0; i < raw.size(); i += 3) {
                residual[i] = float(a * raw[i] + b - aligned[i]);
                if (i % 21 == 0) sample.push_back(std::abs(residual[i]));
            }
            limit = std::max(0.004, 2.5 * percentile(sample, 0.5));
        }
        if (correlation < 0.6 || !(a > 0)) {
            cut = true;
        } else {
            // leans back slowly to the range of the frame itself, so errors dont add up
            const float pull = 0.01f;
            offset = float(b) * (1 - pull) + offset * pull;
            gain = float(a) * (1 - pull) + gain * pull;
        }
    }
    aligned.resize(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) aligned[i] = raw[i] * gain + offset;
    alignedWidth = width;
    alignedHeight = height;

    // some networks squash the picture into a square, the map goes back to the shape of the picture
    const double shape = luma.empty() ? double(height) / width : double(lumaHeight) / lumaWidth;
    const int across = int(std::lround(std::sqrt(double(width) * height / shape)));
    const int w = std::max(2, settings.refineEdges ? std::max(across, settings.width) : across), h = std::max(2, int(std::lround(w * shape)));
    resize(aligned, width, height, w, h, depth);
    guide.clear();
    if (!luma.empty()) resize(luma, lumaWidth, lumaHeight, w, h, guide);
    if (settings.refineEdges && !guide.empty()) {
        refine(depth, guide, w, h, std::max(w / 96, int(std::lround(2.0 * w / width))), work);
    }
    if (settings.smoothing > 0 && !cut && beforeWidth == w && beforeHeight == h) {
        // only where neither the depth nor the picture really changed
        const float keep = float(std::clamp(settings.smoothing, 0.0, 1.0)) * 0.85f;
        const bool seen = !guide.empty() && guide.size() == beforeLuma.size();
        for (size_t i = 0; i < depth.size(); ++i) {
            const float moved = std::abs(depth[i] - before[i]) / 0.05f, changed = seen ? std::abs(guide[i] - beforeLuma[i]) / 0.06f : 0.0f;
            const float still = std::exp(-moved * moved - changed * changed);
            depth[i] += (before[i] - depth[i]) * keep * still;
        }
    }
    beforeWidth = w;
    beforeHeight = h;
    out.width = w;
    out.height = h;
    out.time = time;
    out.values.resize(depth.size());
    for (size_t i = 0; i < depth.size(); ++i) out.values[i] = uint16_t(std::lround(std::clamp(depth[i], 0.0f, 1.0f) * 65535.0f));
    std::swap(before, depth);
    std::swap(beforeLuma, guide);
    return out;
}

namespace {

QString& rootOverride() {
    static QString folder;
    return folder;
}

std::mutex openGuard;
std::map<QString, std::weak_ptr<DepthStore>>& openStores() {
    static std::map<QString, std::weak_ptr<DepthStore>> stores;
    return stores;
}

constexpr quint32 kMagic = 0x3144505a; // ZPD1

} // namespace

QString DepthStore::root() {
    if (!rootOverride().isEmpty()) return rootOverride();
    return QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation)).filePath("depth");
}

void DepthStore::setRoot(const QString& folder) { rootOverride() = folder; }

std::shared_ptr<DepthStore> DepthStore::open(const QString& media, const QString& flavour) {
    const QFileInfo info(media);
    const QString key = QString("%1|%2|%3|%4").arg(info.canonicalFilePath().isEmpty() ? media : info.canonicalFilePath()).arg(info.size())
                            .arg(info.lastModified().toMSecsSinceEpoch()).arg(flavour);
    const QString folder = QDir(root()).filePath(QString::fromLatin1(QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha1).toHex()));
    std::lock_guard<std::mutex> lock(openGuard);
    auto& known = openStores()[folder];
    if (auto store = known.lock()) return store;
    auto store = std::make_shared<DepthStore>(folder);
    known = store;
    return store;
}

qint64 DepthStore::bytesOnDisk() {
    qint64 sum = 0;
    for (QDirIterator it(root(), {"*.zd"}, QDir::Files, QDirIterator::Subdirectories); it.hasNext();) {
        it.next();
        sum += it.fileInfo().size();
    }
    return sum;
}

void DepthStore::trim(qint64 limit) {
    qint64 sum = bytesOnDisk();
    if (sum <= limit) return;
    QFileInfoList folders = QDir(root()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time | QDir::Reversed);
    std::lock_guard<std::mutex> lock(openGuard);
    for (const QFileInfo& folder : std::as_const(folders)) {
        if (sum <= limit) break;
        // whats in use stays
        const auto known = openStores().find(folder.absoluteFilePath());
        if (known != openStores().end() && !known->second.expired()) continue;
        for (const QFileInfo& file : QDir(folder.absoluteFilePath()).entryInfoList(QDir::Files)) sum -= file.size();
        QDir(folder.absoluteFilePath()).removeRecursively();
    }
}

void DepthStore::clear() {
    std::lock_guard<std::mutex> lock(openGuard);
    for (auto& [folder, weak] : openStores()) {
        if (auto store = weak.lock()) store->erase(-1e12, 1e12);
    }
    QDir(root()).removeRecursively();
}

DepthStore::DepthStore(const QString& folder) : path(folder) {
    for (const QString& name : QDir(folder).entryList({"*.zd"}, QDir::Files)) {
        bool ok = false;
        const qint64 stamp = name.chopped(3).toLongLong(&ok);
        if (ok) known.push_back(stamp);
    }
    std::sort(known.begin(), known.end());
}

QString DepthStore::fileFor(qint64 stamp) const { return QDir(path).filePath(QString("%1.zd").arg(stamp)); }

bool DepthStore::put(const DepthMap& map) {
    if (map.empty() || !QDir().mkpath(path)) return false;
    // neighbours are close to each other, so the differences pack much better
    QByteArray body(qsizetype(map.values.size() * 2), Qt::Uninitialized);
    auto* high = reinterpret_cast<uchar*>(body.data());
    auto* low = high + map.values.size();
    uint16_t last = 0;
    for (size_t i = 0; i < map.values.size(); ++i) {
        const uint16_t value = map.values[i] & 0xfff0, step = uint16_t(value - last);
        last = value;
        high[i] = uchar(step >> 8);
        low[i] = uchar(step & 255);
    }
    const qint64 stamp = std::llround(map.time * 1e6);
    QSaveFile file(fileFor(stamp));
    if (!file.open(QIODevice::WriteOnly)) return false;
    const quint32 head[4] = {kMagic, quint32(map.width), quint32(map.height), 0};
    file.write(reinterpret_cast<const char*>(head), sizeof head);
    file.write(qCompress(body, 1));
    if (!file.commit()) return false;
    std::lock_guard<std::mutex> lock(guard);
    const auto at = std::lower_bound(known.begin(), known.end(), stamp);
    if (at == known.end() || *at != stamp) known.insert(at, stamp);
    recent.remove_if([&](const auto& m) { return std::llround(m->time * 1e6) == stamp; });
    return true;
}

qint64 DepthStore::find(double time, double reach) const {
    const qint64 wanted = std::llround(time * 1e6) + 2000;
    auto at = std::upper_bound(known.begin(), known.end(), wanted);
    if (at == known.begin()) return -1;
    --at;
    return wanted - *at <= std::llround(reach * 1e6) + 4000 ? *at : -1;
}

bool DepthStore::has(double time, double reach) const {
    std::lock_guard<std::mutex> lock(guard);
    return find(time, reach) >= 0;
}

std::shared_ptr<const DepthMap> DepthStore::at(double time, double reach) {
    std::lock_guard<std::mutex> lock(guard);
    const qint64 stamp = find(time, reach);
    if (stamp < 0) return nullptr;
    for (auto it = recent.begin(); it != recent.end(); ++it) {
        if (std::llround((*it)->time * 1e6) != stamp) continue;
        recent.splice(recent.begin(), recent, it);
        return recent.front();
    }
    QFile file(fileFor(stamp));
    quint32 head[4] = {};
    const auto lost = [&]() -> std::shared_ptr<const DepthMap> {
        known.erase(std::remove(known.begin(), known.end(), stamp), known.end());
        return nullptr;
    };
    if (!file.open(QIODevice::ReadOnly) || file.read(reinterpret_cast<char*>(head), sizeof head) != sizeof head || head[0] != kMagic ||
        head[1] < 2 || head[2] < 2 || head[1] > 8192 || head[2] > 8192) return lost();
    const QByteArray body = qUncompress(file.readAll());
    const size_t count = size_t(head[1]) * head[2];
    if (size_t(body.size()) != count * 2) return lost();
    auto map = std::make_shared<DepthMap>();
    map->width = int(head[1]);
    map->height = int(head[2]);
    map->time = double(stamp) / 1e6;
    map->values.resize(count);
    const auto* high = reinterpret_cast<const uchar*>(body.constData());
    const auto* low = high + count;
    uint16_t last = 0;
    for (size_t i = 0; i < count; ++i) map->values[i] = last = uint16_t(last + (high[i] << 8 | low[i]));
    recent.push_front(map);
    while (recent.size() > 24) recent.pop_back();
    return map;
}

std::vector<double> DepthStore::times() const {
    std::lock_guard<std::mutex> lock(guard);
    std::vector<double> out;
    for (qint64 stamp : known) out.push_back(double(stamp) / 1e6);
    return out;
}

void DepthStore::erase(double from, double to) {
    std::lock_guard<std::mutex> lock(guard);
    std::erase_if(known, [&](qint64 stamp) {
        const double at = double(stamp) / 1e6;
        if (at < from - 1e-3 || at > to + 1e-3) return false;
        QFile::remove(fileFor(stamp));
        return true;
    });
    recent.clear();
}

} // namespace Spatial
