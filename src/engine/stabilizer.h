#ifndef STABILIZER_H
#define STABILIZER_H

// Stabilizer (Premiere's Warp Stabilizer, "Position" and "Position, Scale,
// Rotation" methods): measures the camera shake in a stretch of footage and
// returns, for every frame, the Motion correction that keeps the picture on a
// smoothed path, plus the scale that hides the moving borders.
//
// Every frame is decoded in order on its own software decoder (about 480 px
// wide). Corner features of the previous frame are found again in the next
// one by normalised cross-correlation in a small search window; a robust
// (RANSAC) similarity transform between the two gives the frame's movement,
// rotation and zoom. The accumulated path is smoothed with a Gaussian, and
// the difference is the correction. Only OpenCV core/imgproc are needed.

#include <functional>
#include <string>
#include <vector>

namespace Stabilizer {

struct Options {
    double smoothness = 0.5;      // 0..1: 1 = the smoothest path (about 2 s of smoothing)
    bool rotationAndScale = true; // false: position only
    bool autoScale = true;        // zoom in to hide the moving borders
    double maximumScale = 1.5;    // auto-scale never zooms more than this
};

struct FrameCorrection {
    double time = 0.0;   // source seconds of the frame
    double dx = 0.0;     // shift of the picture, fractions of its width / height
    double dy = 0.0;
    double angle = 0.0;  // degrees, clockwise
    double scale = 1.0;  // zoom correction (1 = none)
};

struct Result {
    bool ok = false;
    bool cancelled = false;
    std::string error;
    std::vector<FrameCorrection> frames;
    // The measured path (picture-centre position in pixels of the analysis
    // frame, accumulated angle in degrees) and its smoothed version.
    std::vector<double> pathX, pathY, pathAngle;
    std::vector<double> smoothX, smoothY, smoothAngle;
    double autoScale = 1.0;
    int analysisWidth = 0;
    int analysisHeight = 0;
};

// Analyses [start, end) of `filePath` (source seconds). `progress` gets
// 0..1 and returns false to cancel. Runs on the calling thread.
Result analyze(const std::string& filePath, double start, double end, const Options& options,
               const std::function<bool(double)>& progress = {});

// True when this build can stabilise (OpenCV available).
bool available();

} // namespace Stabilizer

#endif // STABILIZER_H
