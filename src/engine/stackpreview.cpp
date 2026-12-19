#include "stackpreview.h"

#include "core/project.h"
#include "engine/generators.h"

#include <QDir>
#include <QScopeGuard>
#include <QStorageInfo>
#include <algorithm>
#include <cmath>
#include <iterator>

#ifdef Z_STACK_ZSTD
#include <zstd.h>
#endif

namespace {
using Range = StackPreview::Range;
using Ranges = StackPreview::Ranges;

void extend(Ranges& ranges, Range r) {
    if (r.first >= r.end) return;
    if (!ranges.empty() && ranges.back().end >= r.first) {
        ranges.back().end = std::max(ranges.back().end, r.end);
    } else {
        ranges.push_back(r);
    }
}

// Keep each picture independently seekable, including its alpha. Incompressible
// frames are stored verbatim. The file is private to this object and never loaded
// from a project, so the codec and index do not need a persistent file format.
QByteArray pack(const QByteArray& pixels) {
#ifdef Z_STACK_ZSTD
    QByteArray encoded(pixels.size(), Qt::Uninitialized);
    const auto n = ZSTD_compress(encoded.data(), encoded.size(), pixels.constData(), pixels.size(), 1);
    if (ZSTD_isError(n) || n >= size_t(pixels.size())) return pixels;
    encoded.resize(qsizetype(n));
#else
    auto encoded = qCompress(pixels, 1);
    if (encoded.isEmpty() || encoded.size() >= pixels.size()) return pixels;
#endif
    return encoded;
}

QByteArray unpack(const QByteArray& encoded, qsizetype expected) {
    if (encoded.size() == expected) return encoded;
#ifdef Z_STACK_ZSTD
    QByteArray pixels(expected, Qt::Uninitialized);
    const auto n = ZSTD_decompress(pixels.data(), pixels.size(), encoded.constData(), encoded.size());
    if (ZSTD_isError(n) || n != size_t(expected)) return {};
#else
    auto pixels = qUncompress(encoded);
    if (pixels.size() != expected) return {};
#endif
    return pixels;
}
} // namespace

StackPreview::Ranges StackPreview::overlaps(const std::vector<TimelineTrack>& tracks, Timecode::FrameGrid grid,
                                             double start, double end, const std::set<std::string>& selection) {
    if (!std::isfinite(start) || !std::isfinite(end) || end <= start || end > 1e12) return {};
    const auto firstAtOrAfter = [grid](double time) {
        const qint64 nearest = grid.nearest(time);
        return nearest + (grid.seconds(nearest) < time ? 1 : 0);
    };
    // Sweep clip edges rather than scanning every frame of a long sequence.
    // Overlaps within a single track never count as two layers.
    struct Edge {
        qint64 frame;
        size_t track;
        int delta;
        bool picture;
        bool selected;
    };
    std::vector<Edge> edges;
    for (size_t i = 0; i < tracks.size(); ++i) {
        const auto& track = tracks[i];
        if (track.hidden || track.type != TimelineTrackType::Video) continue;
        for (const auto& clip : track.clips) {
            if (!clip.enabled || !std::isfinite(clip.timelineStart) || !std::isfinite(clip.sourceDuration)) continue;
            const double a = std::max({0.0, start, clip.timelineStart});
            const double b = std::min(end, clip.timelineStart + clip.sourceDuration);
            if (b <= a) continue;
            const auto first = firstAtOrAfter(a);
            const auto past = firstAtOrAfter(b);
            if (first >= past) continue;
            const bool picture = clip.generator != Generators::kAdjustment;
            const bool selected = selection.contains(clip.id);
            edges.push_back({first, i, 1, picture, selected});
            edges.push_back({past, i, -1, picture, selected});
        }
    }
    std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) { return a.frame < b.frame; });
    std::vector<int> depth(tracks.size()), sources(tracks.size());
    std::set<size_t> occupied, pictures;
    int selected = 0;
    qint64 cursor = 0;
    Ranges result;
    for (const auto& edge : edges) {
        // An adjustment can sit above a picture, but cannot supply the picture.
        if (!pictures.empty() && occupied.size() >= 2 && *pictures.begin() < *occupied.rbegin() &&
            (selection.empty() || selected > 0)) {
            extend(result, {cursor, edge.frame});
        }
        cursor = edge.frame;
        if ((depth[edge.track] += edge.delta) > 0) occupied.insert(edge.track);
        else occupied.erase(edge.track);
        if (edge.picture) {
            if ((sources[edge.track] += edge.delta) > 0) pictures.insert(edge.track);
            else pictures.erase(edge.track);
        }
        if (edge.selected) selected += edge.delta;
    }
    return result;
}

qint64 StackPreview::count(const Ranges& ranges) {
    qint64 total = 0;
    for (const auto& r : ranges) total += r.end - r.first;
    return total;
}

QSize StackPreview::previewSize(QSize sequence, int divisor) {
    // Preserve portrait aspect as well as landscape. Never upscale small clips.
    if (sequence.isEmpty()) return {};
    const QSize limit = sequence.width() < sequence.height() ? QSize(1080, 1920) : QSize(1920, 1080);
    const double scale = std::min({1.0 / std::max(1, divisor), double(limit.width()) / sequence.width(),
                                   double(limit.height()) / sequence.height()});
    return QSize(std::max(1, qRound(sequence.width() * scale)), std::max(1, qRound(sequence.height() * scale)));
}

StackPreview::StackPreview(QSize canvas, Timecode::FrameGrid grid, qint64 limit)
    : frameSize(canvas), clock(grid), byteLimit(limit), storage(QDir::temp().filePath("Z-stack-XXXXXX")) {}

bool StackPreview::matches(QSize canvas, Timecode::FrameGrid grid) const {
    return frameSize == canvas && clock.numerator == grid.numerator && clock.denominator == grid.denominator;
}

StackPreview::Ranges StackPreview::missing(const Ranges& requested) const {
    Ranges result;
    auto existing = ranges.begin();
    for (auto r : requested) {
        while (existing != ranges.end() && existing->end <= r.first) ++existing;
        while (existing != ranges.end() && existing->first < r.end) {
            extend(result, {r.first, existing->first});
            r.first = std::max(r.first, existing->end);
            if (r.first >= r.end) break;
            ++existing;
        }
        extend(result, r);
    }
    return result;
}

bool StackPreview::append(const Ranges& batch, const Render& render, const Stop& stop, QString& error) {
    error.clear();
    if (batch.empty()) return true;
    if (frameSize.isEmpty() || frameSize.width() > 1920 || frameSize.height() > 1920 ||
        count(batch) > 1000000 - frameCount()) {
        error = "Choose a shorter In/Out range for stacked previews.";
        return false;
    }
    if (missing(batch) != batch) {
        error = "Preview ranges must be disjoint and not already cached.";
        return false;
    }
    if ((!storage.isOpen() && !storage.open()) || !storage.seek(committed)) {
        error = "Cannot open the temporary preview cache: " + storage.errorString();
        return false;
    }
    auto rollback = qScopeGuard([this] { storage.resize(committed); });
    std::map<qint64, Entry> staged;
    const qsizetype rawSize = qsizetype(frameSize.width()) * frameSize.height() * 4;
    qint64 offset = committed;
    qint64 nextSpaceCheck = offset;
    Picture picture;
    for (const auto& r : batch) {
        for (qint64 slot = r.first; slot < r.end; ++slot) {
            if (stop(int(staged.size()))) return false;
            if (offset >= nextSpaceCheck) {
                const QStorageInfo disk(storage.fileName());
                constexpr qint64 reserve = 512LL << 20;
                if (disk.isValid() && disk.bytesAvailable() >= 0 && disk.bytesAvailable() < reserve + rawSize) {
                    error = "Not enough temporary disk space for previews. Free space or mark a shorter range.";
                    return false;
                }
                nextSpaceCheck = offset + (64LL << 20);
            }
            error = render(slot, picture);
            if (!error.isEmpty()) return false;
            if (picture.rgba.size() != rawSize) {
                error = "The compositor returned an incomplete preview frame.";
                return false;
            }
            const auto encoded = pack(picture.rgba);
            if (offset + encoded.size() > byteLimit) {
                error = "Stacked preview cache is full. Clear previews, mark a shorter range or reduce Preview quality.";
                return false;
            }
            if (storage.write(encoded) != encoded.size()) {
                error = "Could not write a preview: " + storage.errorString();
                return false;
            }
            staged.emplace_hint(staged.end(), slot, Entry{offset, int(encoded.size()), picture.sourcePts});
            offset += encoded.size();
        }
    }
    if (!storage.flush()) {
        error = "Could not finish writing previews: " + storage.errorString();
        return false;
    }
    if (stop(int(staged.size()))) return false;
    Ranges all;
    std::merge(ranges.begin(), ranges.end(), batch.begin(), batch.end(), std::back_inserter(all),
               [](Range a, Range b) { return a.first < b.first; });
    Ranges merged;
    for (const auto& r : all) extend(merged, r);
    index.merge(staged);
    ranges.swap(merged);
    committed = offset;
    rollback.dismiss();
    return true;
}

StackPreview::Picture StackPreview::read(qint64 slot) {
    const auto it = index.find(slot);
    if (it == index.end()) return {};
    const auto& entry = it->second;
    if (storage.pos() != entry.offset && !storage.seek(entry.offset)) return {};
    const auto encoded = storage.read(entry.length);
    if (encoded.size() != entry.length) return {};
    const qsizetype expected = qsizetype(frameSize.width()) * frameSize.height() * 4;
    return {unpack(encoded, expected), entry.pts};
}
