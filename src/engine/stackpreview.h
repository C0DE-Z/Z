#pragma once

#include "core/timecode.h"

#include <QByteArray>
#include <QSize>
#include <QTemporaryFile>

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

struct TimelineTrack;

// A disposable picture cache, not media in the project. Frame ranges are
// half-open, on the sequence clock; source time is only presentation metadata.
class StackPreview {
public:
    struct Range {
        qint64 first = 0;
        qint64 end = 0;
        bool operator==(const Range&) const = default;
    };
    using Ranges = std::vector<Range>;
    struct Picture {
        QByteArray rgba; // straight, bottom row first, ready for OpenGL
        double sourcePts = 0.0;
    };
    using Render = std::function<QString(qint64, Picture&)>;
    using Stop = std::function<bool(int)>;

    // Restrict to the union of the selected video clips when selection is
    // nonempty. Other tracks still contribute to the picture in those intervals.
    static Ranges overlaps(const std::vector<TimelineTrack>& tracks, Timecode::FrameGrid grid,
                           double start, double end, const std::set<std::string>& selection = {});
    static qint64 count(const Ranges& ranges);
    static QSize previewSize(QSize sequence, int divisor);

    explicit StackPreview(QSize canvas, Timecode::FrameGrid grid, qint64 limit = 8LL << 30);
    bool matches(QSize canvas, Timecode::FrameGrid grid) const;
    Ranges missing(const Ranges& requested) const;
    const Ranges& ready() const { return ranges; }
    bool contains(qint64 slot) const { return index.contains(slot); }
    int frameCount() const { return static_cast<int>(index.size()); }
    qint64 bytes() const { return committed; }
    QSize size() const { return frameSize; }
    // Submit just missing ranges in ascending order. Nothing becomes readable
    // until the complete batch is flushed. A cancellation has no error text.
    bool append(const Ranges& batch, const Render& render, const Stop& stop, QString& error);
    Picture read(qint64 slot);

private:
    struct Entry {
        qint64 offset = 0;
        int length = 0;
        double pts = 0.0;
    };
    const QSize frameSize;
    const Timecode::FrameGrid clock;
    const qint64 byteLimit;
    QTemporaryFile storage;
    std::map<qint64, Entry> index;
    Ranges ranges;
    qint64 committed = 0;
};
