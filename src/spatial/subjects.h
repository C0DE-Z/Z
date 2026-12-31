#pragma once

#include "spatial/depthmap.h"

#include <QPolygonF>

#include <memory>
#include <vector>

namespace Spatial {

// the outline of one person or thing, from 0 to 1, top row first. the frames before and after
// fill in what a scan missed in this one
struct Subject {
    QPolygonF now, before, after;
};

// adds what a scan found in the footage to its depth map. each subject gets a single
// distance, so an object is in front of all of it or behind all of it
std::shared_ptr<const DepthMap> withSubjects(const DepthMap& map, const std::vector<Subject>& found);

} // namespace Spatial
