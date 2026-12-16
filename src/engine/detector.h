#pragma once

#include <string>
#include <vector>
#include <cstdint>
#include <mutex>
#include <memory>
#include <unordered_set>
#include "engine/videoframe.h"

#ifdef Z_HAS_OPENCV_DNN
#include <opencv2/dnn.hpp>
#endif

struct DetectionBox {
    std::string label;
    float confidence = 0.0f;
    float x = 0.0f; // normalized 0-1 (left)
    float y = 0.0f; // normalized 0-1 (top)
    float w = 0.0f; // normalized 0-1
    float h = 0.0f; // normalized 0-1
    int trackId = -1;
    struct TrailPoint {
        float x = 0.0f; // normalized centre coordinate
        float y = 0.0f;
    };
    std::vector<TrailPoint> trail;
    // Instance-segmentation contour from a -seg model; empty for plain boxes.
    std::vector<TrailPoint> outline;
    bool outlineIsSemantic = false;
};

// CPU-defined geometry used by the detector overlay and generated mask.
// It deliberately lives outside the GLSL plugin system.
enum class DetectionShape {
    Rectangle,
    Ellipse,
    Outline,
    Segmentation, // model instance contour; falls back to the box
    EspLine       // box outline plus a tracer line from the frame bottom-centre
};

// Lightweight CPU region detector (motion / contrast blobs).
// Pluggable foundation — replace detectFrame body later with ONNX YOLO/etc.
class Detector {
public:
    static Detector& instance();

    Detector() = default;

    // Class names of the loaded model, index = class id, from the model's own
    // metadata (see YoloModel::inspect) or numbered ("class 3") when the model
    // carries none. Empty when no model is loaded.
    std::vector<std::string> classNames() const;
    // Where the names came from ("ONNX metadata (names)", "<model>.names"),
    // or empty when they are numbered placeholders.
    std::string classSource() const;
    std::string modelPath() const;

    void setSensitivity(float sensitivity); // 0-1
    float sensitivity() const;

    void setMinArea(float minAreaNorm); // fraction of frame area, e.g. 0.01
    float minArea() const;

    void reset(bool keepNextId = false);

    // YOLO is loaded lazily from an ONNX model. The recommended YOLOv5x6 COCO
    // export is verified at a 640px automatic compatibility input with this
    // OpenCV DNN backend; unsupported graphs return an actionable load error
    // and detectFrame falls back to motion regions.
    bool setYoloModel(const std::string& modelPath, std::string* error = nullptr);
    bool yoloReady() const;
    std::string status() const;
    void setPreferOpenCL(bool enabled);
    void setYoloConfidence(float threshold); // 0-1
    float yoloConfidence() const;
    void setYoloNmsThreshold(float threshold); // 0-1
    float yoloNmsThreshold() const;
    // 0 restores the automatic input size. A model exported with a fixed
    // input shape (for example images[1,3,640,640]) only runs at that size,
    // so an explicit request for another size is not applied; the status
    // says so. Dynamic-shape models accept 320-1536 px, rounded down to a
    // multiple of 32. If inference fails at an explicit size, the detector
    // retries once at the automatic size and keeps using it until another
    // size is requested.
    void setYoloInputSize(int pixels);
    int yoloInputSize() const;
    int yoloDefaultInputSize() const;
    bool yoloInputFixed() const;
    // The size setYoloInputSize applies for a request; pure, for tests.
    static int resolveYoloInputSize(int requested, int modelDefault, bool fixedInput);
    void setAllowedClasses(std::unordered_set<std::string> classes, bool enabled);
    bool classFilterEnabled() const;
    // When a model is active, keep its named detections and append the
    // lightweight motion/contrast regions used by the fallback detector.
    void setIncludeMotionRegions(bool enabled);
    bool includeMotionRegions() const;

    // Decoder textures are bottom-up. Synthetic and external images default
    // to top-down. Results are always returned in the caller's row order.
    std::vector<DetectionBox> detectFrame(const DecodedVideoFrame& frame, bool bottomUp = false);

    // Build a single-channel (R) mask image from boxes: 255 inside, 0 outside.
    static std::vector<uint8_t> buildMaskFromBoxes(
        int width,
        int height,
        const std::vector<DetectionBox>& boxes,
        float featherPx = 4.0f,
        DetectionShape shape = DetectionShape::Rectangle,
        float outlineWidthPx = 6.0f,
        float paddingPx = 0.0f);

private:
    mutable std::mutex mutex;
    float m_sensitivity = 0.45f;
    float m_minArea = 0.012f;

    int prevW = 0;
    int prevH = 0;
    std::vector<uint8_t> prevGray;
    std::string m_modelPath;
    std::vector<std::string> m_classNames;
    std::string m_classSource;
    bool m_classCountKnown = false;
    std::string m_status = "Motion region fallback";
    bool m_preferOpenCL = true;
    bool m_openClFallbackActive = false;
    bool m_yoloReady = false;
    float m_yoloConfidence = 0.25f;
    float m_yoloNmsThreshold = 0.45f;
    int m_defaultYoloInputSize = 640;
    int m_yoloInputSize = 640;
    bool m_yoloInputFixed = false;
    int m_requestedYoloInputSize = 0;
    int m_failedYoloInputSize = 0; // explicit size that failed on a dynamic model
    std::string inputSizeNoteLocked() const;
    bool m_classFilterEnabled = false;
    std::unordered_set<std::string> m_allowedClasses;
    bool m_includeMotionRegions = false;

    struct TrackedObject {
        int id = -1;
        std::string label;
        float x = 0.0f;
        float y = 0.0f;
        float w = 0.0f;
        float h = 0.0f;
        float confidence = 0.0f;
        int missedUpdates = 0;
        std::vector<DetectionBox::TrailPoint> trail;
    };
    std::vector<TrackedObject> m_tracks;
    int m_nextTrackId = 1;

    void updateTracksLocked(std::vector<DetectionBox>& detections);
    void resetTracksLocked();

#ifdef Z_HAS_OPENCV_DNN
    std::vector<DetectionBox> detectYolo(const DecodedVideoFrame& frame, bool bottomUp = false);
    cv::dnn::Net m_yoloNet;
    std::shared_ptr<class YoloDirectML> m_directML;
    bool m_directMLFailed = false;
    void prepareDirectML();
    std::string m_preSelectionLayer;
#endif
};
