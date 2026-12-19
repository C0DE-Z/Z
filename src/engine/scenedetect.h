#ifndef SCENEDETECT_H
#define SCENEDETECT_H

// The minimum gap prevents flashes from triggering two cuts.

#include <functional>
#include <string>
#include <vector>

namespace SceneDetect {

struct Options {
    double threshold = 0.30;  // 0..1: how big a change is a cut (lower finds more)
    double minimumGap = 0.25; // seconds between two cuts
};

struct Result {
    bool ok = false;
    bool cancelled = false;
    std::string error;
    std::vector<double> cuts;   // source seconds: the first frame of each new shot
    int framesAnalysed = 0;
};

// Analyses [start, end) of `filePath` (source seconds). `progress` gets
// 0..1 and returns false to cancel. Runs on the calling thread.
Result detect(const std::string& filePath, double start, double end, const Options& options,
              const std::function<bool(double)>& progress = {});

// The change between two frames' signatures (exposed for the tests).
struct Signature {
    float histogram[3][16] = {};
    unsigned char luma[18][32] = {};
};
double difference(const Signature& a, const Signature& b);

} // namespace SceneDetect

#endif // SCENEDETECT_H
