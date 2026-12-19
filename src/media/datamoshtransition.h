#pragma once

#include <QString>
#include <atomic>
#include <functional>
#include <string>

namespace DatamoshTransition {

enum class Style { Melt, Bloom };

struct Request {
    Style style = Style::Melt;
    QString leftPath;            // outgoing clip media
    double leftSourceStart = 0;  // earliest source time A shows in the window
    double leftDuration = 0;     // timeline seconds of A (transition start -> cut)
    double leftSpeed = 1.0;      // A's average speed in the window (source s per timeline s)
    bool leftReverse = false;    // A plays its footage backwards
    QString rightPath;           // incoming clip media
    double rightSourceStart = 0; // earliest source time B shows in the window
    double rightDuration = 0;    // timeline seconds of B (cut -> transition end)
    double rightSpeed = 1.0;
    bool rightReverse = false;
    double fps = 30.0;
    int width = 0;               // output size (even); B is fitted inside it
    int height = 0;
    double moshLength = 0.85;    // share of B's part before a clean keyframe (1 = none)
    double bloomLength = 0.45;   // Bloom: share of B's part spent repeating one P-frame
    int holdOutgoing = 0;        // Melt: extra frames A's last picture is held
};

struct Plan {
    int framesA = 0;          // A frames, then B frames
    int framesB = 0;
    int keyframeB = 0;        // index of B's first frame (removed)
    int recoveryKeyframe = -1;// kept keyframe ending the mosh, -1 = none
    int bloomFrames = 0;      // Bloom: slots fed with the same P-frame
    int holdFrames = 0;       // Melt: slots that repeat A's last picture
    int totalFrames() const { return framesA + framesB; }
};
Plan plan(const Request& request);

QString cacheKey(const Request& request);
QString cachePath(const Request& request);
QString cacheDir();

struct Result {
    bool ok = false;
    QString path;
    QString error;
    int frames = 0;
    int droppedPackets = 0;
    int repeatedPackets = 0;
    bool cancelled = false;
};

using ProgressCallback = std::function<void(double progress, const QString& stage)>;
// Blocking. Call from a worker thread.
Result render(const Request& request, const ProgressCallback& progress = {},
              const std::atomic_bool* cancel = nullptr);

} // namespace DatamoshTransition
