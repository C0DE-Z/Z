#include "engine/detector.h"
#include "engine/yolomodel.h"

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
    std::cout << "[INFO] YOLO automatic compatibility input: " << automaticInputSize << '\n';
    detector.setYoloInputSize(640);
    if (!expect(detector.yoloInputSize() == 640, "explicit YOLO input size should be applied")) return false;
    detector.setYoloInputSize(0);
        if (!expect(detector.yoloInputSize() == automaticInputSize,
            "automatic YOLO compatibility input should be restored after an explicit override")) {
        return false;
    }
    if (inferenceInputSize > 0) {
        detector.setYoloInputSize(inferenceInputSize);
        if (!expect(detector.yoloInputSize() == inferenceInputSize,
                "explicit YOLO inference input size should be applied")) {
            return false;
        }
    }
    std::cout << "[INFO] YOLO inference input: " << detector.yoloInputSize() << '\n';
    detector.detectFrame(makePatternFrame(1, false));
    if (recoveryInputSize > 0) {
        if (!expect(detector.yoloReady(),
                "YOLO model should remain loaded after a recoverable inference failure")) {
            return false;
        }
        if (!expect(detector.status().rfind("YOLO inference failed at", 0) == 0,
                "advanced-resolution probe should report an actionable inference failure, got: " + detector.status())) {
            return false;
        }
        detector.setYoloInputSize(recoveryInputSize);
        std::cout << "[INFO] YOLO recovery input: " << detector.yoloInputSize() << '\n';
        detector.detectFrame(makePatternFrame(1, false));
        if (!expect(detector.status().rfind("YOLO CPU:", 0) == 0,
                "YOLO model should recover at the safe input size, got: " + detector.status())) {
            return false;
        }
    } else if (!expect(detector.status().rfind("YOLO CPU:", 0) == 0,
                   "YOLO model should complete a CPU inference pass, got: " + detector.status())) {
        return false;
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
            // A successful forward pass can still return scrambled labels and
            // coefficients. Check the expected object on both backend paths.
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

        std::cout << "[INFO] YOLO labels:";
        for (const auto& box : detections) std::cout << ' ' << box.label;
        std::cout << '\n';
    }

    std::cout << "[PASS] testOptionalYoloModel\n";
    return true;
}
#endif

// Protobuf helpers to write a minimal ONNX ModelProto for metadata tests.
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
    const std::string path = (std::filesystem::temp_directory_path() / name).string();
    std::ofstream(path, std::ios::binary) << model;
    return path;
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

    // Real installed models (optional): Z_TEST_YOLO_MODELS=path1;path2
    if (const char* list = std::getenv("Z_TEST_YOLO_MODELS")) {
        std::string paths = list;
        size_t start = 0;
        while (start <= paths.size()) {
            const size_t end = paths.find(';', start);
            const std::string path = paths.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (!path.empty()) {
                const YoloModelInfo real = YoloModel::inspect(path);
                std::cout << "[INFO] " << path << ": valid=" << real.validOnnx << " classes=" << real.classNames.size()
                          << " source='" << real.classSource << "' task='" << real.task << "' producer='" << real.producer << "'";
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
    const bool passed = testMaskGeometry() && testFallbackTracksAndTrails() && testModelMetadata();
#ifdef Z_HAS_OPENCV_DNN
    if (!passed) return 1;
    if (!testMissingYoloModelReportsActionableError()) return 1;
    // Optional arguments: model, image, expected label, expected automatic
    // input, explicit probe input, then recovery input after a failed probe.
    if (argc > 1 && !testOptionalYoloModel(argv[1], argc > 2 ? argv[2] : nullptr,
                                            argc > 3 ? argv[3] : nullptr,
                                            argc > 4 ? std::atoi(argv[4]) : 0,
                                            argc > 5 ? std::atoi(argv[5]) : 0,
                                            argc > 6 ? std::atoi(argv[6]) : 0)) return 1;
#else
    (void)argc;
    (void)argv;
#endif
    if (!passed) return 1;
    std::cout << "=== All Detector Tests Passed ===\n";
    return 0;
}
