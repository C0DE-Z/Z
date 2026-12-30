#pragma once

#include "spatial/scene.h"

#include <QImage>

namespace Spatial {

// light that roughly fits a picture: colours from above and below, and a sun from where it
// is brightest. a start to work from, one picture doesnt say where its light really was
struct LightGuess {
    QColor sky, ground, sun;
    double ambient = 0.6;
    double intensity = 1.0;
    double azimuth = 0.0;    // degrees, 0 from behind the camera, to the right is positive
    double elevation = 45.0;
    double shadow = 0.7;
};
LightGuess guessLight(const QImage& picture);
void applyLight(const LightGuess& guess, Scene& scene, double time);

} // namespace Spatial
