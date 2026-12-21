#pragma once

#include <array>
#include <functional>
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
    bool operator==(const DetectionBox&) const = default;
    std::string label;
    float confidence = 0.0f;
    float x = 0.0f; // normalized 0-1 (left)
    float y = 0.0f; // normalized 0-1 (top)
    float w = 0.0f; // normalized 0-1
    float h = 0.0f; // normalized 0-1
    int trackId = -1;
    struct TrailPoint {
        bool operator==(const TrailPoint&) const = default;
        float x = 0.0f; // normalized centre coordinate
        float y = 0.0f;
    };
    std::vector<TrailPoint> trail;
    // instance-segmentation contour from a -seg model; empty for plain boxes
    std::vector<TrailPoint> outline;
    bool outlineIsSemantic = false;
    bool recovered = false;
    bool estimatedOutline = false;
    bool interpolated = false;
};

class SubjectTracker {
public:
    static constexpr double maxGapSeconds = 0.35;
    static constexpr int maxGapSamples = 5;
    static constexpr double personBridgeSeconds = 0.45;
    static constexpr int personBridgeSamples = 36;
    static bool isPerson(const std::string& label);
    void reset(bool keepNextId = false);
    void update(std::vector<DetectionBox>& boxes, const DecodedVideoFrame& frame,
                float confidence, bool assist);
    bool hasTracks() const { return !tracks.empty(); }

private:
    struct Appearance {
        std::array<float, 6> mean{};
        std::array<float, 32> histogram{};
        bool valid = false;
        float distance(const Appearance& other) const;
        void blend(const Appearance& other);
    };
    static Appearance sampleAppearance(const DetectionBox& box, const DecodedVideoFrame& frame);
    struct Track {
        DetectionBox last;
        double time = 0, strongTime = 0, contourTime = 0;
        float vx = 0, vy = 0;
        bool moving = false;
        int misses = 0, weakRun = 0, contourAge = 0;
        Appearance appearance;
    };
    std::vector<Track> tracks;
    int nextId = 1;
};

// CPU-defined geometry used by the detector overlay and generated mask.
// it deliberately lives outside the glsl plugin system
enum class DetectionShape {
    Rectangle,
    Ellipse,
    Outline,
    Segmentation, // model instance contour; falls back to the box
    EspLine       // box outline plus a tracer line from the frame bottom-centre
};

class Detector {
public:
    static Detector& instance();

    Detector() = default;

    // indexed by class id. use numbered labels if metadata is missing
    std::vector<std::string> classNames() const;
    // where the names came from ("ONNX metadata (names)", "<model>.names"),
    // or empty when they are numbered placeholders
    std::string classSource() const;
    std::string modelTask() const;
    std::string modelPath() const;

    void setSensitivity(float sensitivity); // 0-1
    float sensitivity() const;

    void setMinArea(float minAreaNorm); // fraction of frame area, e.g. 0.01
    float minArea() const;

    void reset(bool keepNextId = false);

    void setTrackingAssist(bool enabled);
    bool setYoloModel(const std::string& modelPath, std::string* error = nullptr);
    // drops the network and its gpu session. the settings stay
    void unloadModel();
    bool yoloReady() const;
    std::string status() const;
    void setPreferOpenCL(bool enabled);
    void setYoloConfidence(float threshold); // 0-1
    float yoloConfidence() const;
    void setYoloNmsThreshold(float threshold); // 0-1
    float yoloNmsThreshold() const;
    // zero restores automatic sizing. fixed-shape models ignore overrides
    void setYoloInputSize(int pixels);
    int yoloInputSize() const;
    int yoloDefaultInputSize() const;
    bool yoloInputFixed() const;
    // the size setYoloInputSize applies for a request; pure, for tests
    static int resolveYoloInputSize(int requested, int modelDefault, bool fixedInput);
    void setAllowedClasses(std::unordered_set<std::string> classes, bool enabled);
    bool classFilterEnabled() const;
    // when a model is active, keep its named detections and append the
    // lightweight motion/contrast regions used by the fallback detector
    void setIncludeMotionRegions(bool enabled);
    bool includeMotionRegions() const;

    // decoder textures are bottom-up. synthetic and external images default
    // to top-down. results are always returned in the caller's row order
    std::vector<DetectionBox> detectFrame(const DecodedVideoFrame& frame, bool bottomUp = false,
        bool peopleDetail = false, const std::function<bool()>& cancelled = {});
    static bool inferenceSucceeded(const std::string& status);

    // build a single-channel (R) mask image from boxes: 255 inside, 0 outside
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
    std::string m_modelTask;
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

    SubjectTracker tracker;
    bool m_trackingAssist = true;

#ifdef Z_HAS_OPENCV_DNN
    std::vector<DetectionBox> detectYolo(const DecodedVideoFrame& frame, bool bottomUp = false,
        const cv::Rect& crop = {});
    bool refinePeople(const DecodedVideoFrame& frame, bool bottomUp, std::vector<DetectionBox>& results,
        const std::function<bool()>& cancelled);
    cv::dnn::Net m_yoloNet;
    std::shared_ptr<class YoloDirectML> m_directML;
    bool m_directMLFailed = false;
    void prepareDirectML();
    std::string m_preSelectionLayer;
#endif
};
