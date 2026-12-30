#pragma once

#include "spatial/depthmap.h"

#include <QString>

#include <array>
#include <list>
#include <memory>
#include <mutex>
#include <vector>

namespace Spatial {

// turns what the network says about single frames into maps that hold still
class DepthLine {
public:
    struct Settings {
        bool refineEdges = true;
        double smoothing = 0.5; // 0 keeps every frame as it came
        int width = 768;        // of the finished map
    };
    explicit DepthLine(const Settings& settings) : settings(settings) {}
    // `luma` is the footage at any size, top row first, 0..1
    DepthMap next(const std::vector<float>& raw, int width, int height, double time, const std::vector<float>& luma, int lumaWidth, int lumaHeight);
    bool lastWasCut() const { return cut; }

private:
    Settings settings;
    std::vector<float> aligned; // at the size of the network
    int alignedWidth = 0, alignedHeight = 0;
    std::vector<float> before;  // the finished one, for smoothing
    std::vector<float> beforeLuma;
    int beforeWidth = 0, beforeHeight = 0;
    bool cut = false;
    // kept between frames. freeing megabytes every frame is slow once a graphics driver watches the memory
    std::vector<float> depth, guide, sample, residual;
    std::array<std::vector<float>, 10> work;
};

// finished maps of one piece of media, on disk. never part of a project
class DepthStore {
public:
    // a folder of its own per media, model and settings
    static std::shared_ptr<DepthStore> open(const QString& media, const QString& flavour);
    static QString root();
    static void setRoot(const QString& folder); // for tests
    static qint64 bytesOnDisk();
    // the oldest maps go first
    static void trim(qint64 limit);
    static void clear();

    explicit DepthStore(const QString& folder);
    bool put(const DepthMap& map);
    // the map that belongs to `time`, null when there is none within `reach` before it
    std::shared_ptr<const DepthMap> at(double time, double reach);
    bool has(double time, double reach) const;
    std::vector<double> times() const;
    void erase(double from, double to);
    const QString& folder() const { return path; }

private:
    QString path;
    mutable std::mutex guard;
    std::vector<qint64> known; // microseconds, sorted
    std::list<std::shared_ptr<const DepthMap>> recent;
    QString fileFor(qint64 stamp) const;
    qint64 find(double time, double reach) const; // -1 for none, needs the lock
};

} // namespace Spatial
