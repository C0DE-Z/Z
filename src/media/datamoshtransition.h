#pragma once

#include <QString>
#include <atomic>
#include <functional>
#include <string>

// Genuine datamosh transitions, rendered at the codec level.
//
// 1. The tail of the outgoing clip (A) and the head of the incoming clip (B)
//    are re-encoded together into one H.264 "bridge" stream with no B-frames,
//    one reference frame and keyframes only where Z puts them: the first
//    frame, B's first frame, and (optionally) a recovery frame later in B.
// 2. The bridge's packets are fed to a software H.264 decoder with B's
//    keyframe removed (Melt), optionally feeding one of B's P-frames many
//    times (Bloom). B's motion vectors and residuals are therefore applied to
//    A's last picture - real inter-frame prediction errors, not a shader.
// 3. The decoded pictures are encoded into a cache file that preview and
//    export both play, so they always match. Sources are only read.
//
// Rendering takes seconds, so callers run render() on a worker thread and
// show a plain cut until the cached clip is ready.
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

// Frame layout derived from a request (shared by render() and tests).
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

// Stable identity of the rendered result (sources, ranges, params, version).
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
// Renders (or reuses) the cached clip. Blocking; safe on any thread.
Result render(const Request& request, const ProgressCallback& progress = {},
              const std::atomic_bool* cancel = nullptr);

} // namespace DatamoshTransition
