#pragma once

#include "spatial/scene.h"

#include <vector>

// ready made scenes, listed with the other effects
namespace Spatial::Presets {

struct Info {
    const char* id; // "spatial:..."
    const char* name;
    const char* description;
    bool wantsDepth; // does little without depth maps
};
const std::vector<Info>& all();
const Info* find(const QString& id);
// `length` is how long the clip will be, moves are timed to it
Scene build(const QString& id, double length);

} // namespace Spatial::Presets
