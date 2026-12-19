#include "core/project.h"
#include "engine/generators.h"
#include "engine/stackpreview.h"

#include <QCoreApplication>
#include <cassert>
#include <random>

namespace {
using Ranges = StackPreview::Ranges;

ProjectClip piece(std::string id, double start, double length) {
    ProjectClip c;
    c.id = std::move(id);
    c.timelineStart = start;
    c.sourceDuration = length;
    return c;
}

void checkRanges() {
    const auto grid = Timecode::FrameGrid::fromRate(30.0);
    std::vector<TimelineTrack> tracks(5);
    tracks[0].clips = {piece("base", 0.0, 4.0), piece("same track", 0.25, 0.5)};
    tracks[1].clips = {piece("hidden", 0.0, 4.0)};
    tracks[1].hidden = true;
    tracks[2].clips = {piece("disabled", 0.0, 4.0)};
    tracks[2].clips[0].enabled = false;
    tracks[3].type = TimelineTrackType::Audio;
    tracks[3].clips = {piece("audio", 0.0, 4.0)};
    assert(StackPreview::overlaps(tracks, grid, 0, 4).empty());
    tracks[1].hidden = false;
    tracks[1].locked = true;
    tracks[1].clips = {piece("a", 0.5, 0.5), piece("b", 1, 0.5), piece("c", 2.125, 0.25)};
    tracks[4].clips = {piece("adjust", 2.25, 0.75)};
    tracks[4].clips[0].generator = Generators::kAdjustment;
    assert((StackPreview::overlaps(tracks, grid, 0, 4) == Ranges{{15, 45}, {64, 90}}));
    assert((StackPreview::overlaps(tracks, grid, 0.75, 2.5) == Ranges{{23, 45}, {64, 75}}));
    assert((StackPreview::overlaps(tracks, grid, 0, 4, {"a", "c"}) == Ranges{{15, 30}, {64, 72}}));
    assert(StackPreview::overlaps(tracks, grid, 0, 4, {"audio"}).empty());
    assert(StackPreview::overlaps(tracks, grid, 1.5, 2.125).empty());
    tracks[0].hidden = true;
    assert((StackPreview::overlaps(tracks, grid, 0, 4) == Ranges{{68, 72}}));
    tracks[1].clips[2].generator = Generators::kAdjustment;
    assert(StackPreview::overlaps(tracks, grid, 0, 4).empty());
    const auto ntsc = Timecode::FrameGrid::fromRate(30000.0 / 1001.0);
    tracks[0].hidden = false;
    assert((StackPreview::overlaps(tracks, ntsc, ntsc.seconds(22), ntsc.seconds(43)) == Ranges{{22, 43}}));
    assert(StackPreview::previewSize({3840, 2160}, 1) == QSize(1920, 1080));
    assert(StackPreview::previewSize({2160, 3840}, 4) == QSize(540, 960));
    assert(StackPreview::previewSize({640, 360}, 2) == QSize(320, 180));
}

void checkBatch() {
    const auto grid = Timecode::FrameGrid::fromRate(30);
    const QSize size(64, 32);
    StackPreview cache(size, grid);
    assert(cache.matches(size, grid));
    assert(!cache.matches(size, Timecode::FrameGrid::fromRate(24)));
    const auto render = [&](qint64 frame, StackPreview::Picture& picture) {
        picture.sourcePts = grid.seconds(77 - frame);
        picture.rgba.fill(char(frame), size.width() * size.height() * 4);
        if (frame % 2) {
            std::mt19937 random(unsigned(frame) + 1);
            for (auto& byte : picture.rgba) byte = char(random());
        }
        return QString();
    };
    const auto keepGoing = [](int) { return false; };
    QString error;
    assert(cache.append({{10, 14}, {16, 20}}, render, keepGoing, error));
    assert(cache.frameCount() == 8 && cache.bytes() > 0);
    assert((cache.missing({{8, 22}}) == Ranges{{8, 10}, {14, 16}, {20, 22}}));
    assert(cache.missing({{10, 11}, {12, 14}, {16, 18}}).empty());
    const qint64 committed = cache.bytes();
    const Ranges gap{{14, 16}};
    assert(!cache.append(gap, render, [](int written) { return written == 1; }, error));
    assert(error.isEmpty() && cache.bytes() == committed && !cache.contains(14));
    assert(!cache.append(gap, [](qint64, StackPreview::Picture&) { return QString("offline"); }, keepGoing, error));
    assert(error == "offline" && cache.bytes() == committed);
    assert(!cache.read(10).rgba.isEmpty() && cache.read(14).rgba.isEmpty());
    assert(cache.append(gap, render, keepGoing, error));
    assert((cache.ready() == Ranges{{10, 20}}));
    for (int f : {19, 16, 15, 10, 17, 13}) {
        StackPreview::Picture expected;
        render(f, expected);
        const auto actual = cache.read(f);
        assert(expected.rgba == actual.rgba && expected.sourcePts == actual.sourcePts);
    }
    StackPreview tiny(size, grid, 1);
    assert(!tiny.append(gap, render, keepGoing, error));
    assert(!error.isEmpty() && tiny.bytes() == 0 && tiny.ready().empty());
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    checkRanges();
    checkBatch();
    return 0;
}
