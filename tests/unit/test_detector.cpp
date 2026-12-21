#include "engine/detector.h"
#include "engine/yolomodel.h"
#include "core/utf8path.h"

#include <cstdio>
#include <fstream>
#include <filesystem>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#ifdef Z_HAS_OPENCV_DNN
#include <QImage>
#include <QString>
#endif

namespace {

bool expect(bool condition, const std::string& message) {
    if (condition) return true;
    std::cerr << "[FAIL] " << message << '\n';
    return false;
}

size_t coveredPixels(const std::vector<uint8_t>& mask) {
    return static_cast<size_t>(std::count_if(mask.begin(), mask.end(), [](uint8_t value) {
        return value != 0;
    }));
}

DecodedVideoFrame makePatternFrame(int leftCell, bool inverted) {
    constexpr int kWidth = 128;
    constexpr int kHeight = 128;
    constexpr int kCellSize = 8;

    DecodedVideoFrame frame;
    frame.width = kWidth;
    frame.height = kHeight;
    frame.rgbData.assign(static_cast<size_t>(kWidth) * kHeight * 3, 0);

    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const int cellX = x / kCellSize;
            const int cellY = y / kCellSize;
            if (cellX < leftCell || cellX > leftCell + 1 || cellY < 6 || cellY > 7) continue;

            const bool bright = ((x + y + (inverted ? 1 : 0)) % 2) == 0;
            const uint8_t value = bright ? 255 : 0;
            const size_t index = (static_cast<size_t>(y) * kWidth + x) * 3;
            frame.rgbData[index] = value;
            frame.rgbData[index + 1] = value;
            frame.rgbData[index + 2] = value;
        }
    }
    return frame;
}

bool testMaskGeometry() {
    const DetectionBox box{.label = "person", .confidence = 0.9f, .x = 0.25f, .y = 0.25f, .w = 0.25f, .h = 0.25f};
    const std::vector<DetectionBox> boxes{box};

    const auto rectangle = Detector::buildMaskFromBoxes(64, 64, boxes, 0.0f, DetectionShape::Rectangle);
    const auto padded = Detector::buildMaskFromBoxes(64, 64, boxes, 0.0f, DetectionShape::Rectangle, 6.0f, 5.0f);
    if (!expect(rectangle.size() == 64u * 64u, "rectangle mask should match frame dimensions")) return false;
    if (!expect(coveredPixels(padded) > coveredPixels(rectangle), "padding should expand mask coverage")) return false;

    const auto ellipse = Detector::buildMaskFromBoxes(64, 64, boxes, 0.0f, DetectionShape::Ellipse);
    if (!expect(ellipse[24u * 64u + 24u] == 255, "ellipse mask should cover its centre")) return false;
    if (!expect(ellipse[16u * 64u + 16u] == 0, "ellipse mask should not cover the rectangle corner")) return false;

    const auto outline = Detector::buildMaskFromBoxes(64, 64, boxes, 0.0f, DetectionShape::Outline, 3.0f);
    if (!expect(outline[16u * 64u + 16u] == 255, "outline mask should cover the detection boundary")) return false;
    if (!expect(outline[24u * 64u + 24u] == 0, "outline mask should leave the detection centre clear")) return false;

    const auto esp = Detector::buildMaskFromBoxes(64, 64, boxes, 0.0f, DetectionShape::EspLine, 3.0f);
    if (!expect(esp[8u * 64u + 28u] == 255, "ESP mask should cover the tracer line")) return false;
    if (!expect(esp[16u * 64u + 16u] == 255, "ESP mask should include the box outline")) return false;
    if (!expect(esp[4u * 64u + 4u] == 0, "ESP mask should leave unrelated areas clear")) return false;

    std::cout << "[PASS] testMaskGeometry\n";
    return true;
}

// clip after padding so the frame edge does not become a border
bool testMaskGeometryEdges() {
    const auto at = [](const std::vector<uint8_t>& mask, int x, int y) { return int(mask[size_t(y) * 64u + size_t(x)]); };
    const DetectionBox centre{.label = "person", .confidence = 0.9f, .x = 0.25f, .y = 0.25f, .w = 0.25f, .h = 0.25f};

    // a 3 px border is exactly three pixels: columns 16, 17 and 18
    const auto border = Detector::buildMaskFromBoxes(64, 64, {centre}, 0.0f, DetectionShape::Outline, 3.0f);
    if (!expect(at(border, 16, 24) == 255 && at(border, 18, 24) == 255, "border covers its width")) return false;
    if (!expect(at(border, 19, 24) == 0 && at(border, 15, 24) == 0, "border is not one pixel too wide")) return false;

    // feather softens both sides of a border without fading the border itself
    const auto soft = Detector::buildMaskFromBoxes(64, 64, {centre}, 8.0f, DetectionShape::Outline, 2.0f);
    if (!expect(at(soft, 16, 24) == 255 && at(soft, 17, 24) == 255, "feathered border keeps a solid band")) return false;
    if (!expect(at(soft, 12, 24) > 100 && at(soft, 12, 24) < 180, "feather ramps outside the box")) return false;
    if (!expect(at(soft, 22, 24) > 100 && at(soft, 22, 24) < 180, "feather ramps inside the band")) return false;
    if (!expect(at(soft, 7, 24) == 0, "feather ends after its width")) return false;
    if (!expect(at(soft, 24, 24) < at(soft, 19, 24), "feather keeps falling towards the box centre")) return false;

    // padding pushes this box 5 px past the left frame edge: its left border is
    // off-frame, not redrawn along column 0
    const DetectionBox left{.label = "person", .confidence = 0.9f, .x = 0.0f, .y = 0.25f, .w = 0.25f, .h = 0.25f};
    const auto cut = Detector::buildMaskFromBoxes(64, 64, {left}, 0.0f, DetectionShape::Outline, 3.0f, 5.0f);
    if (!expect(at(cut, 0, 24) == 0 && at(cut, 1, 24) == 0, "off-frame border is not drawn at the frame edge")) return false;
    if (!expect(at(cut, 18, 24) == 255 && at(cut, 20, 24) == 255 && at(cut, 21, 24) == 0, "visible border kept")) return false;
    const auto filled = Detector::buildMaskFromBoxes(64, 64, {left}, 4.0f, DetectionShape::Rectangle, 3.0f, 5.0f);
    if (!expect(at(filled, 0, 24) == 255, "feathered box does not fade where it leaves the frame")) return false;
    const auto ellipse = Detector::buildMaskFromBoxes(64, 64, {left}, 0.0f, DetectionShape::Ellipse, 3.0f, 5.0f);
    // padded box spans x -5..21: the ellipse is centred at x=7.5 (not squeezed
    // into 0..21), so it still covers this pixel near the frame edge
    if (!expect(at(ellipse, 0, 30) == 255, "padded ellipse keeps its centre at the frame edge")) return false;

    // the tracer ends at the padded box, not inside it
    const auto tracer = Detector::buildMaskFromBoxes(64, 64, {centre}, 0.0f, DetectionShape::EspLine, 3.0f, 5.0f);
    if (!expect(at(tracer, 24, 15) == 0, "tracer stops at the padded border")) return false;
    if (!expect(at(tracer, 27, 6) == 255, "tracer still reaches the padded box")) return false;

    // padding also grows a silhouette
    DetectionBox silhouette = centre;
    silhouette.outlineIsSemantic = true;
    silhouette.outline = {{0.375f, 0.25f}, {0.5f, 0.375f}, {0.375f, 0.5f}, {0.25f, 0.375f}};
    const auto tight = Detector::buildMaskFromBoxes(64, 64, {silhouette}, 0.0f, DetectionShape::Segmentation);
    const auto grown = Detector::buildMaskFromBoxes(64, 64, {silhouette}, 0.0f, DetectionShape::Segmentation, 3.0f, 3.0f);
    if (!expect(at(tight, 18, 18) == 0 && at(grown, 18, 18) == 255, "padding dilates the silhouette")) return false;
    if (!expect(at(grown, 14, 14) == 0, "dilation is limited to the padding")) return false;

    std::cout << "[PASS] testMaskGeometryEdges\n";
    return true;
}

// compare against a direct per-pixel polygon and edge distance reference
bool testSilhouetteMatchesReference() {
    constexpr int kSize = 200;
    DetectionBox subject{.label = "person", .confidence = 0.9f, .x = 0.2f, .y = 0.15f, .w = 0.6f, .h = 0.7f};
    subject.outlineIsSemantic = true;
    // irregular, partly concave 14-point outline inside the box
    const float points[][2] = {{0.50f, 0.15f}, {0.58f, 0.30f}, {0.78f, 0.32f}, {0.64f, 0.46f}, {0.80f, 0.70f},
                               {0.60f, 0.62f}, {0.52f, 0.85f}, {0.44f, 0.63f}, {0.21f, 0.74f}, {0.36f, 0.50f},
                               {0.22f, 0.31f}, {0.41f, 0.33f}, {0.47f, 0.22f}, {0.49f, 0.18f}};
    for (const auto& p : points) subject.outline.push_back({p[0], p[1]});

    const auto insidePolygon = [&](float x, float y) {
        bool inside = false;
        const auto& poly = subject.outline;
        for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
            if ((poly[i].y > y) != (poly[j].y > y) &&
                x < (poly[j].x - poly[i].x) * (y - poly[i].y) / (poly[j].y - poly[i].y) + poly[i].x) inside = !inside;
        }
        return inside;
    };
    const auto edgeDistance = [&](float px, float py) {
        float best = 1e9f;
        const auto& poly = subject.outline;
        for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
            const float ax = poly[j].x * kSize, ay = poly[j].y * kSize;
            const float bx = poly[i].x * kSize, by = poly[i].y * kSize;
            const float dx = bx - ax, dy = by - ay;
            const float t = std::clamp(((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy), 0.0f, 1.0f);
            best = std::min(best, std::hypot(px - (ax + t * dx), py - (ay + t * dy)));
        }
        return best;
    };
    struct Case { float feather; float padding; };
    for (const Case c : {Case{0.0f, 0.0f}, Case{8.0f, 0.0f}, Case{0.0f, 6.0f}, Case{8.0f, 6.0f}}) {
        const auto mask = Detector::buildMaskFromBoxes(kSize, kSize, {subject}, c.feather, DetectionShape::Segmentation,
                                                       6.0f, c.padding);
        long covered = 0;
        long coverageMismatch = 0;
        double errorSum = 0.0;
        int worst = 0;
        for (int y = 0; y < kSize; ++y) {
            for (int x = 0; x < kSize; ++x) {
                const float px = x + 0.5f, py = y + 0.5f;
                const bool inside = insidePolygon(px / kSize, py / kSize);
                const float d = edgeDistance(px, py);
                const float depth = inside ? c.padding + d : c.padding - d;
                float alpha = 0.0f;
                if (inside || (c.padding > 0.0f && depth >= 0.0f)) {
                    alpha = c.feather > 0.0f ? std::clamp(depth / c.feather, 0.0f, 1.0f) : 1.0f;
                }
                const int expected = static_cast<int>(alpha * 255.0f);
                const int actual = mask[size_t(y) * kSize + x];
                if (expected > 0) ++covered;
                if ((expected > 0) != (actual > 0)) ++coverageMismatch;
                errorSum += std::abs(expected - actual);
                worst = std::max(worst, std::abs(expected - actual));
            }
        }
        const double meanError = errorSum / (kSize * kSize);
        std::cout << "  silhouette feather " << c.feather << " padding " << c.padding << ": mean error " << meanError
                  << " levels, worst " << worst << ", coverage mismatch " << coverageMismatch << " of " << covered << "\n";
        // distances to pixel centres differ from distances to the outline by
        // up to about a pixel at sub-pixel spikes; only ramp pixels may differ
        if (!expect(meanError <= 1.0, "silhouette matte matches the per-pixel reference")) return false;
        if (!expect(coverageMismatch <= covered / 50, "silhouette coverage matches the reference")) return false;
        const int tolerance = c.feather > 0.0f ? static_cast<int>(1.5f * 255.0f / c.feather) + 2 : 0;
        if (!expect(worst <= tolerance, "edge within 1.5 px of the reference (exact when hard-edged)")) return false;
    }
    std::cout << "[PASS] testSilhouetteMatchesReference\n";
    return true;
}

bool testSubjectTracking() {
    SubjectTracker tracker;
    const auto person = [](float x, float score = 0.91f, bool contour = true) {
        DetectionBox b;
        b.label = "person";
        b.x = x;
        b.y = 0.2f;
        b.w = 0.14f;
        b.h = 0.42f;
        b.confidence = score;
        b.outlineIsSemantic = contour;
        if (contour) b.outline = {{x + 0.07f, 0.20f}, {x, 0.62f}, {x + 0.14f, 0.62f}};
        return b;
    };
    const auto step = [&](double time, std::vector<DetectionBox> boxes, bool assist = true) {
        DecodedVideoFrame frame;
        frame.timestamp = time;
        tracker.update(boxes, frame, 0.25f, assist);
        return boxes;
    };
    if (!expect(step(0.0, {person(0.2f, 0.16f)}).empty(), "weak evidence must not start a track")) return false;
    const auto start = step(0.00, {person(0.21f), person(0.49f)});
    if (!expect(start.size() == 2 && start[0].trackId != start[1].trackId, "unique track IDs")) return false;
    const int rightward = start[0].trackId, leftward = start[1].trackId;
    step(0.05, {person(0.39f), person(0.31f)});
    const auto crossed = step(0.10, {person(0.29f), person(0.41f)});
    if (!expect(crossed.size() == 2 && crossed[0].trackId == leftward && crossed[1].trackId == rightward,
                "crossing trajectories follow velocity, not row order or last box")) return false;
    const auto weak = step(0.15, {person(0.51f, 0.15f, false), person(0.90f, 0.18f)});
    if (!expect(weak.size() == 1 && weak.front().trackId == rightward && weak.front().recovered &&
                weak.front().estimatedOutline && weak.front().outline.size() == 3 &&
                std::abs(weak.front().outline[0].x - 0.58f) < 1e-5,
                "recover the weak match and move its previous silhouette with the person")) return false;
    if (!expect(step(0.18, {}).empty(), "live tracking must not invent an unobserved person")) return false;
    const auto after = step(0.23, {person(0.67f)});
    if (!expect(after.size() == 1 && after.front().trackId == rightward && !after.front().estimatedOutline,
                "reappearance resumes the same ID and real outline")) return false;
    tracker.reset(true);
    const auto cut = step(0.24, {person(0.67f)});
    if (!expect(cut.size() == 1 && cut[0].trackId != rightward, "cut does not reuse identity")) return false;
    if (!expect(step(0.25, {person(0.67f, 0.18f)}, false).empty(), "strict mode ignores weak candidates")) return false;
    if (!expect(step(0.72, {person(0.67f, 0.18f)}).empty(), "weak matches expire by source time")) return false;
    const auto expired = step(0.73, {person(0.67f, 0.9f, false)});
    if (!expect(expired.size() == 1 && expired[0].outline.empty(), "stale contours expire")) return false;
    tracker.reset();
    step(1.0, {person(0.1f)});
    const auto priority = step(1.04, {person(0.1f, 0.18f), person(0.13f, 0.81f)});
    if (!expect(priority.size() == 1 && priority[0].trackId == 1 && !priority[0].recovered,
                "strong detections claim the track first")) return false;
    for (int i = 1; i <= SubjectTracker::maxGapSamples; ++i) {
        if (!expect(step(1.04 + 0.01 * i, {person(0.13f, 0.18f)}).size() == 1, "short weak run retained")) return false;
    }
    if (!expect(step(1.11, {person(0.13f, 0.18f)}).empty(), "no indefinite weak tracks")) return false;
    tracker.reset();
    const auto closePair = [&](double time, bool swap) {
        DecodedVideoFrame frame;
        frame.timestamp = time;
        frame.width = frame.height = 100;
        frame.rgbData.resize(30000);
        for (int y = 0; y < 100; ++y) {
            for (int x = 0; x < 100; ++x) {
                const bool red = (x < 38) != swap;
                frame.rgbData[(100 * y + x) * 3 + (red ? 0 : 2)] = 240;
            }
        }
        std::vector<DetectionBox> subjects{person(0.23f), person(0.39f)};
        tracker.update(subjects, frame, 0.25f, true);
        return subjects;
    };
    const auto initial = closePair(0.0, false);
    for (int i = 1; i <= 19; ++i) step(i / 60.0, {});
    const auto reunited = closePair(20.0 / 60.0, true);
    if (!expect(reunited.size() == 2 && reunited[1].trackId == initial[0].trackId &&
                reunited[0].trackId == initial[1].trackId,
                "shirt colours retain IDs after crossing while hidden for 19 frames")) return false;
    const auto again = closePair(2.0, true);
    if (!expect(again.size() == 2 && again[0].trackId > 2, "an expired track is not revived by colour")) return false;
    tracker.reset();
    std::vector<DetectionBox> crowd;
    for (int i = 0; i < 240; ++i) {
        auto b = person((i % 20) * 0.05f);
        b.y = (i / 20) * 0.08f;
        b.w = 0.03f;
        b.h = 0.06f;
        crowd.push_back(b);
    }
    step(0, crowd);
    std::reverse(crowd.begin(), crowd.end());
    const auto crowdAgain = step(0.04, crowd);
    if (!expect(crowdAgain.size() == crowd.size(), "no editor cap on tracked people")) return false;
    for (int i = 0; i < 240; ++i) {
        if (!expect(crowdAgain[i].trackId == 240 - i, "crowded frame retains IDs")) return false;
    }
    std::cout << "[PASS] testSubjectTracking\n";
    return true;
}

bool testFallbackTracksAndTrails() {
    Detector& detector = Detector::instance();
    detector.reset();
    detector.setSensitivity(0.45f);
    detector.setMinArea(0.01f);
    detector.setIncludeMotionRegions(true);
    if (!expect(detector.includeMotionRegions(), "motion-region option should be retained")) return false;
    detector.setIncludeMotionRegions(false);
    if (!expect(!detector.includeMotionRegions(), "motion-region option should be disableable")) return false;

    auto detections = detector.detectFrame(makePatternFrame(1, false));
    if (!expect(detections.size() == 1, "initial high-contrast region should be detected")) return false;
    const int trackId = detections.front().trackId;
    if (!expect(trackId > 0, "detected region should receive a track ID")) return false;

    int cell = 1;
    int direction = 1;
    for (int update = 0; update < 320; ++update) {
        cell += direction;
        if (cell >= 13 || cell <= 1) direction = -direction;
        detections = detector.detectFrame(makePatternFrame(cell, (update % 2) != 0));
        if (!expect(detections.size() == 1, "moving high-contrast region should remain a single detection")) return false;
        if (!expect(detections.front().trackId == trackId, "moving region should retain its track ID")) return false;
    }

    if (!expect(detections.front().trail.size() == 120, "trail history should be capped at 120 points")) return false;
    std::cout << "[PASS] testFallbackTracksAndTrails\n";
    return true;
}

#ifdef Z_HAS_OPENCV_DNN
DecodedVideoFrame loadRgbImage(const char* imagePath) {
    QImage image(QString::fromLocal8Bit(imagePath));
    if (image.isNull()) return {};

    image = image.convertToFormat(QImage::Format_RGB888);
    DecodedVideoFrame frame;
    frame.width = image.width();
    frame.height = image.height();
    frame.rgbData.resize(static_cast<size_t>(frame.width) * static_cast<size_t>(frame.height) * 3);
    for (int y = 0; y < frame.height; ++y) {
        const auto* source = image.constScanLine(y);
        auto* destination = frame.rgbData.data() + static_cast<size_t>(y) * static_cast<size_t>(frame.width) * 3;
        std::copy_n(source, static_cast<size_t>(frame.width) * 3, destination);
    }
    return frame;
}

bool testMissingYoloModelReportsActionableError() {
    Detector& detector = Detector::instance();
    detector.reset();

    std::string error;
    const bool loaded = detector.setYoloModel("missing-z-detector-model.onnx", &error);
    if (!expect(!loaded, "missing YOLO model should not load")) return false;
    if (!expect(error.find("not found") != std::string::npos,
            "missing YOLO model should report a file-not-found error, got: " + error)) {
        return false;
    }

    std::cout << "[PASS] testMissingYoloModelReportsActionableError\n";
    return true;
}

bool testOptionalYoloModel(
    const char* modelPath,
    const char* imagePath = nullptr,
    const char* expectedLabel = nullptr,
    int expectedAutomaticInputSize = 0,
    int inferenceInputSize = 0,
    int recoveryInputSize = 0) {
    Detector& detector = Detector::instance();
    detector.reset();
    detector.setPreferOpenCL(false);

    std::string error;
    const bool loaded = detector.setYoloModel(modelPath, &error);
    if (!expect(loaded, "YOLO model should load: " + error)) return false;
    const int automaticInputSize = detector.yoloInputSize();
    if (expectedAutomaticInputSize > 0 &&
        !expect(automaticInputSize == expectedAutomaticInputSize,
            "YOLO automatic compatibility input should be " + std::to_string(expectedAutomaticInputSize) +
                ", got " + std::to_string(automaticInputSize))) {
        return false;
    }
    const bool fixedInput = detector.yoloInputFixed();
    std::cout << "[INFO] YOLO automatic input: " << automaticInputSize
              << (fixedInput ? " (fixed by the model)" : " (dynamic)") << '\n';
    detector.setYoloInputSize(640);
    if (!expect(detector.yoloInputSize() == Detector::resolveYoloInputSize(640, automaticInputSize, fixedInput),
            "explicit YOLO input size should follow the model's input policy")) return false;
    detector.setYoloInputSize(0);
    if (!expect(detector.yoloInputSize() == automaticInputSize,
            "automatic YOLO input should be restored after an explicit override")) {
        return false;
    }
    if (inferenceInputSize > 0) {
        detector.setYoloInputSize(inferenceInputSize);
        const int expected = Detector::resolveYoloInputSize(inferenceInputSize, automaticInputSize, fixedInput);
        if (!expect(detector.yoloInputSize() == expected,
                "explicit YOLO inference input should resolve to " + std::to_string(expected) + ", got " +
                    std::to_string(detector.yoloInputSize()))) {
            return false;
        }
    }
    std::cout << "[INFO] YOLO inference input: " << detector.yoloInputSize() << '\n';
    detector.detectFrame(makePatternFrame(1, false));
    std::cout << "[INFO] " << detector.status() << '\n';
    if (!expect(detector.yoloReady(), "YOLO model should remain loaded")) return false;
    if (!expect(detector.status().rfind("YOLO CPU:", 0) == 0,
            "YOLO should complete a CPU inference pass (falling back to the automatic size if needed), got: " +
                detector.status())) {
        return false;
    }
    if (fixedInput && inferenceInputSize > 0 && inferenceInputSize != automaticInputSize &&
        !expect(detector.status().find("fixed at") != std::string::npos,
            "a size the fixed model cannot run should be reported, got: " + detector.status())) {
        return false;
    }
    if (recoveryInputSize > 0) {
        // the probe size failed on a dynamic model: the same call retried at
        // the automatic size and says so; the failing size is not retried
        if (!expect(detector.status().find("failed for this model") != std::string::npos &&
                    detector.yoloInputSize() == automaticInputSize,
                "a failing explicit size should fall back to the automatic size, got: " + detector.status())) {
            return false;
        }
        detector.setYoloInputSize(inferenceInputSize);
        if (!expect(detector.yoloInputSize() == automaticInputSize,
                "a remembered failing size should not be retried for the same request")) {
            return false;
        }
        detector.setYoloInputSize(recoveryInputSize);
        std::cout << "[INFO] YOLO recovery input: " << detector.yoloInputSize() << '\n';
        detector.detectFrame(makePatternFrame(1, false));
        if (!expect(detector.status().rfind("YOLO CPU:", 0) == 0,
                "YOLO model should run at the recovery input size, got: " + detector.status())) {
            return false;
        }
    }

    detector.setPreferOpenCL(true);
    detector.detectFrame(makePatternFrame(1, false));
    const std::string automaticBackendStatus = detector.status();
    if (!expect(detector.yoloReady(),
            "YOLO should remain usable when OpenCL is preferred and CPU fallback is needed")) {
        return false;
    }
    if (!expect(automaticBackendStatus.rfind("YOLO ", 0) == 0,
            "automatic OpenCL or CPU fallback inference should complete, got: " + automaticBackendStatus)) {
        return false;
    }
    std::cout << "[INFO] YOLO automatic backend: " << automaticBackendStatus << '\n';
    detector.setPreferOpenCL(false);

    if (imagePath) {
        const DecodedVideoFrame referenceFrame = loadRgbImage(imagePath);
        if (!expect(!referenceFrame.rgbData.empty(), "reference image should decode: " + std::string(imagePath))) return false;

        const auto info = YoloModel::inspect(modelPath);
        if (info.task == "segment" && expectedLabel) {
            // a successful forward pass can still return scrambled labels and
            // coefficients. check the expected object on both backend paths
            for (const bool accelerate : {true, false}) {
                detector.setPreferOpenCL(accelerate);
                const auto boxes = detector.detectFrame(referenceFrame);
                std::cout << "[INFO] " << detector.status() << " semantic outlines:";
                for (const auto& box : boxes) {
                    if (box.outlineIsSemantic) std::cout << ' ' << box.label << '(' << box.outline.size() << ')';
                }
                std::cout << '\n';
                const bool foundMask = std::any_of(boxes.begin(), boxes.end(), [&](const DetectionBox& box) {
                    return box.label == expectedLabel && box.outlineIsSemantic && box.outline.size() >= 3 &&
                        box.w > 0 && box.h > 0 && box.confidence >= 0.25f && box.confidence <= 1.0f;
                });
                if (!expect(foundMask, "expected a semantic outline for " + std::string(expectedLabel))) return false;
            }
        }

        const auto detections = detector.detectFrame(referenceFrame);
        if (!expect(!detections.empty(), "reference image should produce named YOLO detections")) return false;
        const bool hasNamedDetection = std::any_of(detections.begin(), detections.end(), [](const DetectionBox& box) {
            return !box.label.empty() && box.label.rfind("region_", 0) != 0 && box.label.rfind("object_", 0) != 0;
        });
        if (!expect(hasNamedDetection, "YOLO detections should expose class names")) return false;
        if (expectedLabel) {
            const bool foundExpectedLabel = std::any_of(detections.begin(), detections.end(), [expectedLabel](const DetectionBox& box) {
                return box.label == expectedLabel;
            });
            if (!expect(foundExpectedLabel, "reference image should contain the expected label: " + std::string(expectedLabel))) return false;
        }

        if (expectedLabel && SubjectTracker::isPerson(expectedLabel)) {
            detector.setPreferOpenCL(true);
            const auto count = [](const auto& boxes) {
                return std::count_if(boxes.begin(), boxes.end(), [](const auto& b) {
                    return SubjectTracker::isPerson(b.label);
                });
            };
            detector.reset();
            const auto full = detector.detectFrame(referenceFrame);
            detector.reset();
            const auto detail = detector.detectFrame(referenceFrame, false, true);
            std::cout << "[DETAIL] " << detector.status() << " · full " << count(full)
                      << " people, detail " << count(detail) << '\n';
            if (!expect(count(detail) >= count(full) && detector.status().find("people detail") != std::string::npos,
                        "detail passes preserve full-frame detections")) return false;
            for (const auto& b : detail) {
                if (!expect(b.x >= 0 && b.y >= 0 && b.x + b.w <= 1.001 && b.y + b.h <= 1.001,
                            "box projected into frame")) return false;
                for (const auto& p : b.outline) {
                    if (!expect(p.x >= 0 && p.y >= 0 && p.x <= 1 && p.y <= 1, "outline projected into frame")) return false;
                }
            }
            auto reversed = referenceFrame;
            for (int y = 0; y < reversed.height; ++y) {
                const size_t row = size_t(reversed.width) * 3;
                std::copy_n(referenceFrame.rgbData.data() + y * row, row,
                            reversed.rgbData.data() + (reversed.height - 1 - y) * row);
            }
            detector.reset();
            const auto mirrored = detector.detectFrame(reversed, true, true);
            if (!expect(mirrored.size() == detail.size(), "same detections in bottom-up video")) return false;
            for (size_t i = 0; i < detail.size(); ++i) {
                if (!expect(mirrored[i].label == detail[i].label && std::abs(mirrored[i].x - detail[i].x) < 0.01 &&
                    std::abs(1 - mirrored[i].y - mirrored[i].h - detail[i].y) < 0.01, "crop coordinates survive flip")) return false;
            }
            if (std::getenv("Z_SCAN_REFERENCE")) {
                QImage original(QString::fromUtf8(imagePath));
                for (int height : {90, 144, 216}) {
                    auto patch = original.scaledToHeight(height, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB888);
                    DecodedVideoFrame wide;
                    wide.width = 1920;
                    wide.height = 1080;
                    wide.rgbData.assign(size_t(wide.width) * wide.height * 3, 114);
                    for (int y = 0; y < height; ++y) {
                        std::copy_n(patch.constScanLine(y), patch.width() * 3,
                            wide.rgbData.data() + ((420 + y) * wide.width + 1550) * 3);
                    }
                    detector.reset();
                    const auto raw = detector.detectFrame(wide);
                    detector.reset();
                    const auto tiled = detector.detectFrame(wide, false, true);
                    std::cout << "[DETAIL] inset " << height << "px: " << count(raw) << " -> " << count(tiled) << " people\n";
                    if (!expect(count(tiled) >= count(raw), "no person lost to a detail crop")) return false;
                    for (const auto& b : tiled) {
                        if (!SubjectTracker::isPerson(b.label)) continue;
                        if (!expect(b.x > 0.78 && b.y > 0.35 && b.x < 0.92 && b.y < 0.62,
                                    "small people projected to the correct side of the frame")) return false;
                    }
                }
            }
        }
        std::cout << "[INFO] YOLO labels:";
        for (const auto& box : detections) std::cout << ' ' << box.label;
        std::cout << '\n';
    }

    std::cout << "[PASS] testOptionalYoloModel\n";
    return true;
}
#endif

bool testYoloInputSizePolicy() {
    // fixed-shape exports (images[1,3,640,640]) only run at their own size
    if (!expect(Detector::resolveYoloInputSize(0, 640, true) == 640, "automatic uses the fixed size")) return false;
    if (!expect(Detector::resolveYoloInputSize(1280, 640, true) == 640, "a fixed model ignores 1280 px")) return false;
    if (!expect(Detector::resolveYoloInputSize(960, 640, true) == 640, "a fixed model ignores 960 px")) return false;
    // dynamic exports accept 320-1536 px in multiples of 32
    if (!expect(Detector::resolveYoloInputSize(0, 640, false) == 640, "automatic dynamic size")) return false;
    if (!expect(Detector::resolveYoloInputSize(1280, 640, false) == 1280, "dynamic 1280 px")) return false;
    if (!expect(Detector::resolveYoloInputSize(1000, 640, false) == 992, "rounded down to a multiple of 32")) return false;
    if (!expect(Detector::resolveYoloInputSize(100, 640, false) == 320, "clamped to 320 px")) return false;
    if (!expect(Detector::resolveYoloInputSize(4000, 640, false) == 1536, "clamped to 1536 px")) return false;
    if (!expect(Detector::resolveYoloInputSize(0, 0, false) == 640, "no model defaults to 640 px")) return false;
    std::cout << "[PASS] testYoloInputSizePolicy\n";
    return true;
}

// protobuf helpers to write a minimal onnx ModelProto for metadata tests
void putVarint(std::string& out, uint64_t value) {
    while (value >= 0x80) {
        out += static_cast<char>((value & 0x7F) | 0x80);
        value >>= 7;
    }
    out += static_cast<char>(value);
}
void putBytes(std::string& out, int field, const std::string& bytes) {
    putVarint(out, (static_cast<uint64_t>(field) << 3) | 2);
    putVarint(out, bytes.size());
    out += bytes;
}
std::string metadataEntry(const std::string& key, const std::string& value) {
    std::string entry;
    putBytes(entry, 1, key);
    putBytes(entry, 2, value);
    return entry;
}
std::string writeFakeOnnx(const std::string& name, const std::vector<std::pair<std::string, std::string>>& metadata) {
    std::string model;
    putVarint(model, (1 << 3) | 0);  // ir_version
    putVarint(model, 8);
    putBytes(model, 2, "pytorch");
    putBytes(model, 7, std::string(200000, '\x01')); // stand-in graph, skipped by length
    for (const auto& [key, value] : metadata) putBytes(model, 14, metadataEntry(key, value));
    // the engine takes utf-8 paths, so hand one back whatever the code page is
    const std::filesystem::path file = std::filesystem::temp_directory_path() / utf8Path(name);
    std::ofstream(file, std::ios::binary) << model;
    return utf8String(file);
}

// models are kept under the user profile, and plenty of profiles arent ascii
bool testModelUnderNonAsciiFolder() {
    const std::string folderName = "z_t\xC3\xA9st_\xE6\xA8\xA1\xE5\x9E\x8B";
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / utf8Path(folderName);
    std::filesystem::create_directories(folder);
    const std::string model = writeFakeOnnx(folderName + "/mod\xC3\xA8le.onnx", {});
    {
        std::ofstream sidecar(folder / utf8Path("mod\xC3\xA8le.names"));
        sidecar << "gate\n";
    }
    const YoloModelInfo info = YoloModel::inspect(model);
    bool ok = expect(info.readable && info.validOnnx, "a model under a non-ASCII folder is read");
    ok = ok && expect(info.classNames == std::vector<std::string>({"gate"}) && info.classSource == "mod\xC3\xA8le.names",
                      "its .names sidecar is found and named in UTF-8");

#ifdef Z_HAS_OPENCV_DNN
    Detector& detector = Detector::instance();
    detector.reset();
    std::string error;
    detector.setYoloModel(model, &error);
    ok = ok && expect(error.find("not found") == std::string::npos && error.find("Could not access") == std::string::npos,
                      "the detector gets as far as reading that model, got: " + error);
    detector.reset();
#endif
    std::filesystem::remove_all(folder);
    if (ok) std::cout << "[PASS] testModelUnderNonAsciiFolder\n";
    return ok;
}

bool testModelMetadata() {
    const auto names = YoloModel::parseNames("{0: 'person', 1: \"traffic light\", 3: 'it\\'s'}");
    if (!expect(names.size() == 4 && names[0] == "person" && names[1] == "traffic light" && names[2] == "class 2" && names[3] == "it's",
                "Ultralytics names dict parses with sparse ids and quotes")) return false;
    if (!expect(YoloModel::parseNames("['cat', 'dog']") == std::vector<std::string>({"cat", "dog"}), "names list form parses")) return false;
    if (!expect(YoloModel::parseNames("not a dict").empty(), "garbage names are rejected")) return false;

    const std::string custom = writeFakeOnnx("z_test_custom.onnx", {{"task", "detect"}, {"names", "{0: 'drone', 1: 'gate', 2: 'pilot'}"}, {"imgsz", "[640, 640]"}});
    const YoloModelInfo info = YoloModel::inspect(custom);
    if (!expect(info.validOnnx, "fake ONNX is recognised")) return false;
    if (!expect(info.classNames == std::vector<std::string>({"drone", "gate", "pilot"}), "custom class names come from the model metadata")) return false;
    if (!expect(info.classSource == "ONNX metadata (names)" && info.task == "detect" && info.imageSize == 640, "metadata source/task/imgsz read")) return false;

    const std::string bare = writeFakeOnnx("z_test_bare.onnx", {});
    const YoloModelInfo bareInfo = YoloModel::inspect(bare);
    if (!expect(bareInfo.validOnnx && bareInfo.classNames.empty() && bareInfo.classSource.empty(),
                "a model without metadata reports no names (nothing guessed)")) return false;
    {
        std::ofstream sidecar((std::filesystem::temp_directory_path() / "z_test_bare.names").string());
        sidecar << "alpha\nbeta\n\n";
    }
    const YoloModelInfo sidecarInfo = YoloModel::inspect(bare);
    if (!expect(sidecarInfo.classNames == std::vector<std::string>({"alpha", "beta"}) && sidecarInfo.classSource == "z_test_bare.names",
                "Darknet .names sidecar is used when present")) return false;
    std::filesystem::remove(std::filesystem::temp_directory_path() / "z_test_bare.names");

    const std::string notOnnx = (std::filesystem::temp_directory_path() / "z_test_text.onnx").string();
    std::ofstream(notOnnx) << "hello, this is not a model";
    if (!expect(!YoloModel::inspect(notOnnx).validOnnx, "a non-ONNX file is reported as unsupported")) return false;
    if (!expect(!YoloModel::inspect("missing-z-model.onnx").readable, "a missing file is reported")) return false;
    std::filesystem::remove(custom);
    std::filesystem::remove(bare);
    std::filesystem::remove(notOnnx);

    // real installed models (optional): Z_TEST_YOLO_MODELS=path1;path2
    if (const char* list = std::getenv("Z_TEST_YOLO_MODELS")) {
        std::string paths = list;
        size_t start = 0;
        while (start <= paths.size()) {
            const size_t end = paths.find(';', start);
            const std::string path = paths.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (!path.empty()) {
                const YoloModelInfo real = YoloModel::inspect(path);
                std::cout << "[INFO] " << path << ": valid=" << real.validOnnx << " classes=" << real.classNames.size()
                          << " source='" << real.classSource << "' task='" << real.task << "' producer='" << real.producer << "'"
                          << real.tensorSummary();
                if (!real.classNames.empty()) std::cout << " first='" << real.classNames.front() << "' last='" << real.classNames.back() << "'";
                std::cout << '\n';
            }
            if (end == std::string::npos) break;
            start = end + 1;
        }
    }
    std::cout << "[PASS] testModelMetadata\n";
    return true;
}

} // namespace

int main(int argc, char* argv[]) {
    std::cout << "=== Running Detector Unit Tests ===\n";
    const bool passed = testMaskGeometry() && testMaskGeometryEdges() && testSilhouetteMatchesReference() &&
        testSubjectTracking() && testFallbackTracksAndTrails() && testModelMetadata() && testModelUnderNonAsciiFolder() &&
        testYoloInputSizePolicy();
    if (!passed) return 1;
#ifdef Z_HAS_OPENCV_DNN
    if (!testMissingYoloModelReportsActionableError()) return 1;
    // pass "-" to skip the image or expected label when testing input sizes
    const auto optionalArg = [argc, argv](int index) -> const char* {
        return argc > index && std::string(argv[index]) != "-" ? argv[index] : nullptr;
    };
    if (argc > 1 && !testOptionalYoloModel(argv[1], optionalArg(2),
                                            optionalArg(3),
                                            argc > 4 ? std::atoi(argv[4]) : 0,
                                            argc > 5 ? std::atoi(argv[5]) : 0,
                                            argc > 6 ? std::atoi(argv[6]) : 0)) return 1;
#else
    (void)argc;
    (void)argv;
#endif
    std::cout << "=== All Detector Tests Passed ===\n";
    return 0;
}
