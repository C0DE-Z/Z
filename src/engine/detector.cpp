#include "detector.h"
#include "yolomodel.h"

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <numeric>
#include <sstream>

#ifdef Z_HAS_OPENCV_DNN
#ifdef Z_DIRECTML
#include "yolodirectml.h"
#endif
#include <opencv2/core/ocl.hpp>
#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>
#if __has_include(<opencv2/geometry.hpp>)
// OpenCV 5 moved contourArea/approxPolyDP/arcLength out of imgproc.
#include <opencv2/geometry.hpp>
#endif
#endif

Detector& Detector::instance() {
    static Detector inst;
    return inst;
}

namespace {
constexpr size_t kMaxTrackTrailPoints = 120;
constexpr int kMaxMissedTrackUpdates = 12;
constexpr size_t kMaxYoloResults = 128;

float intersectionOverUnion(const DetectionBox& box, float trackX, float trackY, float trackW, float trackH) {
    const float left = std::max(box.x, trackX);
    const float top = std::max(box.y, trackY);
    const float right = std::min(box.x + box.w, trackX + trackW);
    const float bottom = std::min(box.y + box.h, trackY + trackH);
    const float intersection = std::max(0.0f, right - left) * std::max(0.0f, bottom - top);
    const float unionArea = box.w * box.h + trackW * trackH - intersection;
    return unionArea > 0.000001f ? intersection / unionArea : 0.0f;
}

bool isGenericRegionLabel(const std::string& label) {
    return label.empty() || label.rfind("region_", 0) == 0 ||
        label.rfind("motion_region_", 0) == 0 || label.rfind("object_", 0) == 0;
}

std::string lowerAscii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

std::string compactErrorDetail(std::string detail) {
    std::replace(detail.begin(), detail.end(), '\n', ' ');
    std::replace(detail.begin(), detail.end(), '\r', ' ');
    constexpr size_t kMaxDetailLength = 360;
    if (detail.size() > kMaxDetailLength) {
        detail.resize(kMaxDetailLength);
        detail += "...";
    }
    return detail;
}

std::string describeYoloLoadFailure(const std::string& modelPath, const std::string& detail) {
    const size_t separator = modelPath.find_last_of("\\/");
    const std::string fileName = lowerAscii(separator == std::string::npos
        ? modelPath : modelPath.substr(separator + 1));
    std::string message;
    if (fileName.find("yolo26") != std::string::npos) {
        message = "This YOLO26 ONNX export could not be imported by OpenCV DNN. Re-export it without the "
                  "end-to-end head: run tools\\export_yolo26x_seg.py (uses end2end=False, opset 12).";
    } else if (fileName.find("yolo11") != std::string::npos) {
        message = "This YOLO11 ONNX export is not supported by this OpenCV DNN importer. "
                  "Use 'Download Recommended YOLO26x-seg Model' instead.";
    } else {
        message = "OpenCV DNN could not import this ONNX model. Use a static YOLOv5-style COCO ONNX model "
                  "or 'Download Recommended YOLO26x-seg Model'.";
    }
    if (!detail.empty()) {
        message += " Details: " + compactErrorDetail(detail);
    }
    return message;
}

int automaticInputSizeForModel(const std::filesystem::path&) {
    // Most supported YOLO exports use 640px. The recommended P6/x6 checkpoint
    // is physically trained for 1280px, but OpenCV 4.12's ONNX importer cannot
    // evaluate that graph at 1280 (its Reshape node fails). It is verified at
    // 640px, so this is the automatic compatibility input for all models.
    return 640;
}

float distanceToSegmentPixels(
    float px, float py,
    const DetectionBox::TrailPoint& a,
    const DetectionBox::TrailPoint& b,
    int width, int height) {
    const float ax = a.x * width;
    const float ay = a.y * height;
    const float bx = b.x * width;
    const float by = b.y * height;
    const float dx = bx - ax;
    const float dy = by - ay;
    const float lengthSquared = dx * dx + dy * dy;
    const float projection = lengthSquared > 0.000001f
        ? std::clamp(((px - ax) * dx + (py - ay) * dy) / lengthSquared, 0.0f, 1.0f)
        : 0.0f;
    return std::hypot(px - (ax + projection * dx), py - (ay + projection * dy));
}

// Squared distance from every cell to the nearest cell where `seed` is set:
// exact Euclidean distance transform (Felzenszwalb & Huttenlocher), linear in
// the number of cells. Cells with no seed in the grid stay at kFar.
std::vector<float> squaredDistanceToSeeds(const std::vector<uint8_t>& seed, int columns, int rows) {
    constexpr double kFar = 1e12;
    std::vector<double> grid(seed.size());
    for (size_t i = 0; i < seed.size(); ++i) grid[i] = seed[i] ? 0.0 : kFar;
    const int longest = std::max(columns, rows);
    std::vector<double> f(static_cast<size_t>(longest));
    std::vector<double> d(static_cast<size_t>(longest));
    std::vector<double> z(static_cast<size_t>(longest) + 1);
    std::vector<int> v(static_cast<size_t>(longest));
    const auto transform = [&](int count) {
        int k = 0;
        v[0] = 0;
        z[0] = -kFar;
        z[1] = kFar;
        for (int q = 1; q < count; ++q) {
            const auto intersection = [&](int p) {
                return ((f[q] + double(q) * q) - (f[p] + double(p) * p)) / (2.0 * q - 2.0 * p);
            };
            double s = intersection(v[k]);
            while (k > 0 && s <= z[k]) {
                --k;
                s = intersection(v[k]);
            }
            ++k;
            v[k] = q;
            z[k] = s;
            z[k + 1] = kFar;
        }
        k = 0;
        for (int q = 0; q < count; ++q) {
            while (z[k + 1] < q) ++k;
            d[q] = double(q - v[k]) * double(q - v[k]) + f[v[k]];
        }
    };
    for (int x = 0; x < columns; ++x) {
        for (int y = 0; y < rows; ++y) f[y] = grid[static_cast<size_t>(y) * columns + x];
        transform(rows);
        for (int y = 0; y < rows; ++y) grid[static_cast<size_t>(y) * columns + x] = d[y];
    }
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < columns; ++x) f[x] = grid[static_cast<size_t>(y) * columns + x];
        transform(columns);
        for (int x = 0; x < columns; ++x) grid[static_cast<size_t>(y) * columns + x] = d[x];
    }
    std::vector<float> squared(grid.size());
    for (size_t i = 0; i < grid.size(); ++i) squared[i] = static_cast<float>(grid[i]);
    return squared;
}

// Silhouette matte for one box: even-odd scanline fill of the outline at pixel
// centres, grown by `padding` and feathered inwards
// from that grown edge. Distances come from a distance transform over a local
// grid around the padded box [bx0, bx1) x [by0, by1), so the cost no longer
// scales with the number of outline points.
template <typename Store>
void rasterizeSilhouette(const DetectionBox& box, int width, int height, int bx0, int by0, int bx1, int by1,
                         float feather, float padding, Store&& store) {
    const int gx0 = bx0 - 1;
    const int gy0 = by0 - 1;
    const int columns = bx1 - bx0 + 2;
    const int rows = by1 - by0 + 2;
    if (columns <= 0 || rows <= 0) return;
    const auto& outline = box.outline;
    std::vector<uint8_t> inside(static_cast<size_t>(columns) * static_cast<size_t>(rows), 0);
    std::vector<float> crossings;
    for (int row = 0; row < rows; ++row) {
        const float py = (static_cast<float>(gy0 + row) + 0.5f) / static_cast<float>(height);
        crossings.clear();
        for (size_t current = 0, previous = outline.size() - 1; current < outline.size(); previous = current++) {
            const auto& a = outline[current];
            const auto& b = outline[previous];
            if ((a.y > py) != (b.y > py)) crossings.push_back((b.x - a.x) * (py - a.y) / (b.y - a.y) + a.x);
        }
        std::sort(crossings.begin(), crossings.end());
        for (size_t i = 0; i + 1 < crossings.size(); i += 2) {
            const int from = std::max(0, static_cast<int>(std::ceil(crossings[i] * width - 0.5f)) - gx0);
            const int to = std::min(columns, static_cast<int>(std::ceil(crossings[i + 1] * width - 0.5f)) - gx0);
            for (int column = from; column < to; ++column) inside[static_cast<size_t>(row) * columns + column] = 1;
        }
    }
    std::vector<float> toOutside;
    std::vector<float> toInside;
    if (feather > 0.0f) {
        std::vector<uint8_t> outside(inside.size());
        for (size_t i = 0; i < inside.size(); ++i) outside[i] = inside[i] ? 0 : 1;
        toOutside = squaredDistanceToSeeds(outside, columns, rows);
    }
    if (padding > 0.0f) toInside = squaredDistanceToSeeds(inside, columns, rows);
    const int firstRow = std::max(by0, 0);
    const int lastRow = std::min(by1, height);
    const int firstColumn = std::max(bx0, 0);
    const int lastColumn = std::min(bx1, width);
    for (int y = firstRow; y < lastRow; ++y) {
        for (int x = firstColumn; x < lastColumn; ++x) {
            const size_t cell = static_cast<size_t>(y - gy0) * columns + static_cast<size_t>(x - gx0);
            float depth = 0.0f;
            if (inside[cell]) {
                // Nearest outside pixel centre is about half a pixel past the edge.
                const float edge = feather > 0.0f ? std::max(0.0f, std::sqrt(toOutside[cell]) - 0.5f) : 0.0f;
                depth = padding + edge;
            } else {
                if (padding <= 0.0f) continue;
                float distance = std::max(0.0f, std::sqrt(toInside[cell]) - 0.5f);
                // A hard grown edge is decided by the exact distance to the
                // outline; only the thin ring of pixels near it needs that.
                if (feather <= 0.0f && std::abs(padding - distance) < 1.0f) {
                    distance = std::numeric_limits<float>::max();
                    for (size_t current = 0, previous = outline.size() - 1; current < outline.size(); previous = current++) {
                        distance = std::min(distance, distanceToSegmentPixels(static_cast<float>(x) + 0.5f,
                            static_cast<float>(y) + 0.5f, outline[previous], outline[current], width, height));
                    }
                }
                depth = padding - distance;
                if (depth < 0.0f) continue;
            }
            store(x, y, feather > 0.0f ? std::clamp(depth / feather, 0.0f, 1.0f) : 1.0f);
        }
    }
}
}

std::vector<std::string> Detector::classNames() const {
    std::lock_guard<std::mutex> lock(mutex);
    return m_classNames;
}

std::string Detector::classSource() const {
    std::lock_guard<std::mutex> lock(mutex);
    return m_classSource;
}

std::string Detector::modelPath() const {
    std::lock_guard<std::mutex> lock(mutex);
    return m_modelPath;
}

void Detector::setSensitivity(float sensitivity) {
    std::lock_guard<std::mutex> lock(mutex);
    m_sensitivity = std::clamp(sensitivity, 0.05f, 0.95f);
}

float Detector::sensitivity() const {
    std::lock_guard<std::mutex> lock(mutex);
    return m_sensitivity;
}

void Detector::setMinArea(float minAreaNorm) {
    std::lock_guard<std::mutex> lock(mutex);
    m_minArea = std::clamp(minAreaNorm, 0.001f, 0.5f);
}

float Detector::minArea() const {
    std::lock_guard<std::mutex> lock(mutex);
    return m_minArea;
}

void Detector::reset(bool keepNextId) {
    std::lock_guard<std::mutex> lock(mutex);
    prevW = 0;
    prevH = 0;
    prevGray.clear();
    if (keepNextId) m_tracks.clear();
    else resetTracksLocked();
}

bool Detector::setYoloModel(const std::string& modelPath, std::string* error) {
    std::lock_guard<std::mutex> lock(mutex);
    m_modelPath.clear();
    m_classNames.clear();
    m_classSource.clear();
    m_classCountKnown = false;
    m_yoloReady = false;
    m_openClFallbackActive = false;
    m_yoloInputFixed = false;
    m_requestedYoloInputSize = 0;
    m_failedYoloInputSize = 0;
    resetTracksLocked();
#ifdef Z_HAS_OPENCV_DNN
    m_yoloNet = cv::dnn::Net();
    m_preSelectionLayer.clear();
    m_directML.reset();
    m_directMLFailed = false;
    if (modelPath.empty()) {
        m_status = "YOLO ONNX model path is empty.";
        if (error) *error = m_status;
        return false;
    }

    const std::filesystem::path modelFile(modelPath);
    std::error_code filesystemError;
    const bool modelExists = std::filesystem::exists(modelFile, filesystemError);
    if (filesystemError) {
        m_status = "Could not access the YOLO ONNX model: " + filesystemError.message();
        if (error) *error = m_status;
        return false;
    }
    if (!modelExists) {
        m_status = "YOLO ONNX model file was not found: " + modelPath;
        if (error) *error = m_status;
        return false;
    }
    if (!std::filesystem::is_regular_file(modelFile, filesystemError)) {
        m_status = filesystemError
            ? "Could not access the YOLO ONNX model: " + filesystemError.message()
            : "YOLO ONNX model path is not a regular file: " + modelPath;
        if (error) *error = m_status;
        return false;
    }
    try {
        const YoloModelInfo info = YoloModel::inspect(modelPath);
        const std::string reason = info.incompatibility();
        if (!reason.empty()) {
            m_status = reason + info.tensorSummary();
            if (error) *error = m_status;
            return false;
        }
        m_defaultYoloInputSize = automaticInputSizeForModel(modelFile);
        if (!info.inputs.empty() && info.inputs.front().dimensions.size() == 4) {
            // A numeric height and width mean the graph was exported for one
            // input size: its reshapes and anchor grids are constants, so any
            // other size fails inside OpenCV (reshape_layer: total == maskTotal).
            const auto& dims = info.inputs.front().dimensions;
            const auto numericSide = [](const std::string& dim) {
                if (dim.empty() || dim.size() > 4 || dim.find_first_not_of("0123456789") != std::string::npos) return 0;
                const int side = std::stoi(dim);
                return side >= 32 && side <= 2048 ? side : 0;
            };
            const int height = numericSide(dims[2]);
            const int width = numericSide(dims[3]);
            if (height > 0) m_defaultYoloInputSize = height;
            m_yoloInputFixed = height > 0 && width > 0;
        }
        m_yoloInputSize = m_defaultYoloInputSize;
        m_yoloNet = cv::dnn::readNetFromONNX(modelPath);
        if (m_yoloNet.empty()) {
            m_status = "OpenCV DNN imported an empty YOLO network. Use 'Download Recommended YOLO26x-seg Model'.";
            if (error) *error = m_status;
            return false;
        }
        // Class names come from the model itself, never from a built-in list.
        m_classNames = info.classNames;
        m_classSource = info.classSource;
        m_classCountKnown = !m_classNames.empty();
        // OpenCV DNN can silently mis-gather YOLO26's TopK indices, returning
        // mixed coordinates, identical scores and class zero for every row.
        // Only bypass this exact Ultralytics end-to-end segmentation head.
        if (info.endToEnd && info.task == "segment" && m_classCountKnown) {
            const auto outputs = m_yoloNet.getUnconnectedOutLayersNames();
            if (outputs.size() == 2 && std::find(outputs.begin(), outputs.end(), "output0") != outputs.end() &&
                std::find(outputs.begin(), outputs.end(), "output1") != outputs.end()) {
                for (const auto& layer : m_yoloNet.getLayerNames()) {
                    if (!layer.ends_with("/TopK")) continue;
                    const auto head = layer.substr(0, layer.rfind('/') + 1);
                    if (m_yoloNet.getLayerId(head + "Transpose") > 0 &&
                        m_yoloNet.getLayerId(head + "Split") > 0 &&
                        m_yoloNet.getLayerId(head + "TopK_1") > 0 &&
                        m_yoloNet.getLayerId(head + "GatherElements_2") > 0) {
                        m_preSelectionLayer = head + "Transpose";
                        break;
                    }
                }
            }
        }
        if (!m_classCountKnown) {
            // No metadata: learn the class count from one probe inference on
            // a blank frame and number the classes. Names are not invented.
            DecodedVideoFrame probe;
            probe.width = m_yoloInputSize;
            probe.height = m_yoloInputSize;
            probe.rgbData.assign(static_cast<size_t>(probe.width) * probe.height * 3, 114);
            m_yoloReady = true;
            detectYolo(probe);
            m_yoloReady = false;
        }
        m_modelPath = modelPath;
        prepareDirectML();
        m_yoloReady = true;
        m_status = "YOLO ONNX ready: " + modelFile.filename().string() + "; " +
            (m_classSource.empty()
                ? (m_classNames.empty() ? std::string("class names unavailable")
                                        : std::to_string(m_classNames.size()) + " unnamed classes (the model has no class metadata)")
                : std::to_string(m_classNames.size()) + " classes from " + m_classSource) +
            "; input " + std::to_string(m_yoloInputSize) + " px" +
            (m_yoloInputFixed ? " (fixed by the model export)." : " (dynamic; 320-1536 px selectable).") +
            (m_directML ? " DirectML GPU ready." : (m_directMLFailed ? " DirectML unavailable; using OpenCV." : ""));
        m_status += info.tensorSummary();
        resetTracksLocked();
        return true;
    } catch (const cv::Exception& e) {
        m_status = describeYoloLoadFailure(modelPath, e.what());
    } catch (const std::exception& e) {
        m_status = describeYoloLoadFailure(modelPath, e.what());
    }
#else
    m_status = "YOLO unavailable: build Z with OpenCV DNN support";
#endif
    if (error) *error = m_status;
    return false;
}

bool Detector::yoloReady() const { std::lock_guard<std::mutex> lock(mutex); return m_yoloReady; }
std::string Detector::status() const { std::lock_guard<std::mutex> lock(mutex); return m_status; }
void Detector::setPreferOpenCL(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex);
    if (enabled && !m_preferOpenCL) m_openClFallbackActive = false;
    m_preferOpenCL = enabled;
}

void Detector::setYoloConfidence(float threshold) {
    std::lock_guard<std::mutex> lock(mutex);
    m_yoloConfidence = std::clamp(threshold, 0.05f, 0.95f);
}

float Detector::yoloConfidence() const {
    std::lock_guard<std::mutex> lock(mutex);
    return m_yoloConfidence;
}

void Detector::setYoloNmsThreshold(float threshold) {
    std::lock_guard<std::mutex> lock(mutex);
    m_yoloNmsThreshold = std::clamp(threshold, 0.05f, 0.95f);
}

float Detector::yoloNmsThreshold() const {
    std::lock_guard<std::mutex> lock(mutex);
    return m_yoloNmsThreshold;
}

int Detector::resolveYoloInputSize(int requested, int modelDefault, bool fixedInput) {
    const int automatic = modelDefault > 0 ? modelDefault : 640;
    if (requested <= 0 || fixedInput) return automatic;
    const int clamped = std::clamp(requested, 320, 1536);
    return std::max(320, (clamped / 32) * 32);
}

void Detector::setYoloInputSize(int pixels) {
    std::lock_guard<std::mutex> lock(mutex);
    // The worker re-applies its settings for every request. Only a different
    // request clears a remembered failure, so a failing size is not retried
    // (and does not throw) on every frame of a scan.
    if (pixels != m_requestedYoloInputSize) m_failedYoloInputSize = 0;
    m_requestedYoloInputSize = pixels;
    int resolved = resolveYoloInputSize(pixels, m_defaultYoloInputSize, m_yoloInputFixed);
    if (m_failedYoloInputSize > 0 && resolved == m_failedYoloInputSize) resolved = m_defaultYoloInputSize;
    m_yoloInputSize = resolved;
}

int Detector::yoloInputSize() const {
    std::lock_guard<std::mutex> lock(mutex);
    return m_yoloInputSize;
}

int Detector::yoloDefaultInputSize() const {
    std::lock_guard<std::mutex> lock(mutex);
    return m_defaultYoloInputSize;
}

bool Detector::yoloInputFixed() const {
    std::lock_guard<std::mutex> lock(mutex);
    return m_yoloInputFixed;
}

std::string Detector::inputSizeNoteLocked() const {
    const int requested = resolveYoloInputSize(m_requestedYoloInputSize, m_defaultYoloInputSize, false);
    if (m_requestedYoloInputSize <= 0 || requested == m_yoloInputSize) return {};
    const std::string actual = std::to_string(m_yoloInputSize);
    if (m_yoloInputFixed) {
        return " · " + std::to_string(requested) + " px unavailable: this model's input is fixed at " + actual +
            " px (re-export it with dynamic=True or imgsz=" + std::to_string(requested) + ")";
    }
    if (m_failedYoloInputSize > 0) {
        return " · " + std::to_string(m_failedYoloInputSize) + " px failed for this model; using " + actual + " px";
    }
    return {};
}

void Detector::setAllowedClasses(std::unordered_set<std::string> classes, bool enabled) {
    std::lock_guard<std::mutex> lock(mutex);
    m_allowedClasses = std::move(classes);
    m_classFilterEnabled = enabled;
}

bool Detector::classFilterEnabled() const {
    std::lock_guard<std::mutex> lock(mutex);
    return m_classFilterEnabled;
}

void Detector::setIncludeMotionRegions(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex);
    m_includeMotionRegions = enabled;
}

bool Detector::includeMotionRegions() const {
    std::lock_guard<std::mutex> lock(mutex);
    return m_includeMotionRegions;
}

std::vector<DetectionBox> Detector::detectFrame(const DecodedVideoFrame& frame, bool bottomUp) {
    std::lock_guard<std::mutex> lock(mutex);

    std::vector<DetectionBox> modelDetections;
    bool appendMotionRegions = false;

#ifdef Z_HAS_OPENCV_DNN
    if (m_yoloReady) {
        modelDetections = detectYolo(frame, bottomUp);
        if (bottomUp) {
            for (auto& box : modelDetections) {
                box.y = 1.0f - box.y - box.h;
                for (auto& p : box.outline) p.y = 1.0f - p.y;
            }
        }
        appendMotionRegions = m_includeMotionRegions;
        if (!appendMotionRegions) {
            // Do not silently substitute contrast blobs for an active YOLO
            // model. It made inference failures look like unlabelled regions,
            // hiding the actual class-label problem from the editor.
            updateTracksLocked(modelDetections);
            return modelDetections;
        }
    }
#endif

    std::vector<DetectionBox> results;
    if (frame.width <= 0 || frame.height <= 0 || frame.rgbData.empty()) {
        updateTracksLocked(results);
        return results;
    }

    const int w = frame.width;
    const int h = frame.height;
    const size_t pxCount = static_cast<size_t>(w) * static_cast<size_t>(h);
    if (frame.rgbData.size() < pxCount * 3) {
        updateTracksLocked(results);
        return results;
    }

    std::vector<uint8_t> gray(pxCount);
    for (size_t i = 0; i < pxCount; ++i) {
        const size_t o = i * 3;
        gray[i] = static_cast<uint8_t>(
            (77 * frame.rgbData[o] + 150 * frame.rgbData[o + 1] + 29 * frame.rgbData[o + 2]) >> 8);
    }

    const int cell = std::max(8, std::min(w, h) / 48);
    const int gw = (w + cell - 1) / cell;
    const int gh = (h + cell - 1) / cell;
    std::vector<uint8_t> active(static_cast<size_t>(gw * gh), 0);

    const bool hasPrev = (prevW == w && prevH == h && prevGray.size() == gray.size());
    const int motionThresh = static_cast<int>(8.0f + (1.0f - m_sensitivity) * 40.0f);
    const int contrastThresh = static_cast<int>(18.0f + (1.0f - m_sensitivity) * 50.0f);

    for (int cy = 0; cy < gh; ++cy) {
        for (int cx = 0; cx < gw; ++cx) {
            int x0 = cx * cell;
            int y0 = cy * cell;
            int x1 = std::min(w, x0 + cell);
            int y1 = std::min(h, y0 + cell);

            int sum = 0;
            int sumSq = 0;
            int motionSum = 0;
            int count = 0;
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    const int idx = y * w + x;
                    const int g = gray[static_cast<size_t>(idx)];
                    sum += g;
                    sumSq += g * g;
                    if (hasPrev) {
                        motionSum += std::abs(g - static_cast<int>(prevGray[static_cast<size_t>(idx)]));
                    }
                    ++count;
                }
            }
            if (count <= 0) continue;

            const float mean = static_cast<float>(sum) / static_cast<float>(count);
            const float var = static_cast<float>(sumSq) / static_cast<float>(count) - mean * mean;
            const float motion = hasPrev ? (static_cast<float>(motionSum) / static_cast<float>(count)) : 0.0f;

            const bool motionHit = hasPrev && motion >= static_cast<float>(motionThresh);
            const bool contrastHit = var >= static_cast<float>(contrastThresh * contrastThresh);
            // A static high-contrast object should remain detectable when a
            // user adjusts a detection or mask control on the same frame.
            // The former motion-gated condition made a second manual pass
            // erase otherwise valid fallback regions.
            if (motionHit || contrastHit) {
                active[static_cast<size_t>(cy * gw + cx)] = 1;
            }
        }
    }

    prevGray = std::move(gray);
    prevW = w;
    prevH = h;

    // Connected components on the grid
    std::vector<int> labels(static_cast<size_t>(gw * gh), -1);
    int nextLabel = 0;
    struct Comp {
        int minX = 0, minY = 0, maxX = 0, maxY = 0;
        int cells = 0;
        float score = 0.0f;
    };
    std::vector<Comp> comps;

    auto flood = [&](int startX, int startY, int labelId) {
        Comp comp;
        comp.minX = startX;
        comp.maxX = startX;
        comp.minY = startY;
        comp.maxY = startY;
        std::vector<std::pair<int, int>> stack;
        stack.emplace_back(startX, startY);
        labels[static_cast<size_t>(startY * gw + startX)] = labelId;

        while (!stack.empty()) {
            auto [x, y] = stack.back();
            stack.pop_back();
            comp.minX = std::min(comp.minX, x);
            comp.maxX = std::max(comp.maxX, x);
            comp.minY = std::min(comp.minY, y);
            comp.maxY = std::max(comp.maxY, y);
            ++comp.cells;

            const int nbs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (const auto& d : nbs) {
                const int nx = x + d[0];
                const int ny = y + d[1];
                if (nx < 0 || ny < 0 || nx >= gw || ny >= gh) continue;
                const size_t ni = static_cast<size_t>(ny * gw + nx);
                if (!active[ni] || labels[ni] >= 0) continue;
                labels[ni] = labelId;
                stack.emplace_back(nx, ny);
            }
        }
        comp.score = static_cast<float>(comp.cells);
        comps.push_back(comp);
    };

    for (int y = 0; y < gh; ++y) {
        for (int x = 0; x < gw; ++x) {
            const size_t i = static_cast<size_t>(y * gw + x);
            if (active[i] && labels[i] < 0) {
                flood(x, y, nextLabel++);
            }
        }
    }

    const float frameArea = static_cast<float>(w * h);
    int objIndex = 1;
    for (const auto& c : comps) {
        const int px0 = c.minX * cell;
        const int py0 = c.minY * cell;
        const int px1 = std::min(w, (c.maxX + 1) * cell);
        const int py1 = std::min(h, (c.maxY + 1) * cell);
        const float area = static_cast<float>((px1 - px0) * (py1 - py0));
        if (area / frameArea < m_minArea) continue;

        DetectionBox box;
        box.x = static_cast<float>(px0) / static_cast<float>(w);
        box.y = static_cast<float>(py0) / static_cast<float>(h);
        box.w = static_cast<float>(px1 - px0) / static_cast<float>(w);
        box.h = static_cast<float>(py1 - py0) / static_cast<float>(h);
        box.confidence = std::clamp(0.35f + c.score / static_cast<float>(gw * gh) * 2.0f, 0.0f, 0.99f);
        box.label = "motion_region_" + std::to_string(objIndex++);
        
        results.push_back(box);
    }

    std::sort(results.begin(), results.end(), [](const DetectionBox& a, const DetectionBox& b) {
        return (a.w * a.h) > (b.w * b.h);
    });
    if (m_classFilterEnabled) {
        std::erase_if(results, [this](const DetectionBox& box) {
            // Motion regions are geometric rather than semantic classes, so
            // a COCO class selection must not hide an explicitly enabled
            // motion layer.
            return !isGenericRegionLabel(box.label) && !m_allowedClasses.contains(box.label);
        });
    }
    if (results.size() > 12) {
        results.resize(12);
    }
    const size_t motionRegionCount = results.size();
    if (appendMotionRegions) {
        modelDetections.insert(modelDetections.end(),
            std::make_move_iterator(results.begin()), std::make_move_iterator(results.end()));
        results = std::move(modelDetections);
        m_status += " + " + std::to_string(motionRegionCount) +
            (motionRegionCount == 1 ? " motion region" : " motion regions");
    } else {
        m_status = "Motion regions: " + std::to_string(motionRegionCount);
    }
    updateTracksLocked(results);
    return results;
}

void Detector::resetTracksLocked() {
    m_tracks.clear();
    m_nextTrackId = 1;
}

void Detector::updateTracksLocked(std::vector<DetectionBox>& detections) {
    std::vector<bool> trackMatched(m_tracks.size(), false);

    for (auto& detection : detections) {
        const float centerX = detection.x + detection.w * 0.5f;
        const float centerY = detection.y + detection.h * 0.5f;
        int bestTrack = -1;
        float bestScore = -1.0f;
        const bool detectionIsRegion = isGenericRegionLabel(detection.label);

        for (size_t index = 0; index < m_tracks.size(); ++index) {
            const auto& track = m_tracks[index];
            if (trackMatched[index]) continue;
            const bool trackIsRegion = isGenericRegionLabel(track.label);
            // A supplementary motion region may overlap a named YOLO box,
            // but it represents a separate visual layer and must not inherit
            // the object's label or track ID.
            if (detectionIsRegion != trackIsRegion) continue;
            if (!detectionIsRegion && detection.label != track.label) {
                continue;
            }

            const float trackCenterX = track.x + track.w * 0.5f;
            const float trackCenterY = track.y + track.h * 0.5f;
            const float centerDistance = std::hypot(centerX - trackCenterX, centerY - trackCenterY);
            const float iou = intersectionOverUnion(detection, track.x, track.y, track.w, track.h);
            const float allowedDistance = std::max(0.12f, 0.75f * std::max(track.w, track.h));
            if (iou < 0.08f && centerDistance > allowedDistance) continue;

            const float score = iou + std::max(0.0f, 1.0f - centerDistance / allowedDistance) * 0.2f;
            if (score > bestScore) {
                bestScore = score;
                bestTrack = static_cast<int>(index);
            }
        }

        if (bestTrack < 0) {
            TrackedObject track;
            track.id = m_nextTrackId++;
            track.label = detection.label;
            track.x = detection.x;
            track.y = detection.y;
            track.w = detection.w;
            track.h = detection.h;
            track.confidence = detection.confidence;
            track.trail.push_back({centerX, centerY});
            m_tracks.push_back(std::move(track));
            bestTrack = static_cast<int>(m_tracks.size() - 1);
            trackMatched.push_back(true);
        } else {
            auto& track = m_tracks[static_cast<size_t>(bestTrack)];
            trackMatched[static_cast<size_t>(bestTrack)] = true;
            track.label = detectionIsRegion && !track.label.empty()
                ? track.label : detection.label;
            track.x = detection.x;
            track.y = detection.y;
            track.w = detection.w;
            track.h = detection.h;
            track.confidence = detection.confidence;
            track.missedUpdates = 0;
            if (track.trail.empty() || std::hypot(track.trail.back().x - centerX, track.trail.back().y - centerY) > 0.002f) {
                track.trail.push_back({centerX, centerY});
                if (track.trail.size() > kMaxTrackTrailPoints) {
                    track.trail.erase(track.trail.begin(), track.trail.begin() +
                        static_cast<std::ptrdiff_t>(track.trail.size() - kMaxTrackTrailPoints));
                }
            }
        }

        const auto& matchedTrack = m_tracks[static_cast<size_t>(bestTrack)];
        detection.trackId = matchedTrack.id;
        detection.label = matchedTrack.label.empty() ? detection.label : matchedTrack.label;
        detection.trail = matchedTrack.trail;
    }

    for (size_t index = 0; index < m_tracks.size(); ++index) {
        if (!trackMatched[index]) {
            ++m_tracks[index].missedUpdates;
        }
    }
    std::erase_if(m_tracks, [](const TrackedObject& track) {
        return track.missedUpdates > kMaxMissedTrackUpdates;
    });
}

#ifdef Z_HAS_OPENCV_DNN
namespace {
// The one-to-one head already predicts corners, not center/size boxes. Rank
// anchor/class pairs, not individual columns. Taking the top K pairs directly
// is equivalent to first shortlisting K anchors by their best score. Keep the
// coefficients from the very same anchor; this head does not require NMS.
cv::Mat selectSegmentationRows(const cv::Mat& predictions, int classes, int masks, float threshold) {
    struct Hit { float score; int row; int id; };
    std::vector<Hit> hits;
    for (int row = 0; row < predictions.rows; ++row) {
        const float* scores = predictions.ptr<float>(row) + 4;
        for (int id = 0; id < classes; ++id) {
            if (scores[id] >= threshold && scores[id] <= 1.0f) hits.push_back({scores[id], row, id});
        }
    }
    const size_t count = std::min<size_t>(300, hits.size()); // YOLO26 default max_det
    std::partial_sort(hits.begin(), hits.begin() + count, hits.end(), [](const Hit& a, const Hit& b) {
        return a.score > b.score;
    });
    cv::Mat rows(static_cast<int>(count), 6 + masks, CV_32F);
    for (int i = 0; i < rows.rows; ++i) {
        const auto& hit = hits[i];
        const float* anchor = predictions.ptr<float>(hit.row);
        float* target = rows.ptr<float>(i);
        std::copy_n(anchor, 4, target);
        target[4] = hit.score;
        target[5] = static_cast<float>(hit.id);
        std::copy_n(anchor + 4 + classes, masks, target + 6);
    }
    return rows;
}

// Decodes one instance mask (coefficients x prototypes) inside its letterbox
// box and returns the outer contour in normalized frame coordinates.
std::vector<DetectionBox::TrailPoint> segmentationContour(
    const cv::Mat& protoMatrix, int protoH, int protoW, const float* coefficients,
    const cv::Rect2f& box, int input, int padX, int padY, float scale, int frameW, int frameH) {
    const cv::Mat coefRow(1, protoMatrix.rows, CV_32F, const_cast<float*>(coefficients));
    const cv::Mat flat = coefRow * protoMatrix;
    cv::Mat logits = flat.reshape(1, protoH);

    const float sx = static_cast<float>(protoW) / input;
    const float sy = static_cast<float>(protoH) / input;
    const cv::Rect boxPx(cvFloor(box.x), cvFloor(box.y), cvCeil(box.width), cvCeil(box.height));
    const cv::Rect clipped = boxPx & cv::Rect(0, 0, input, input);
    if (clipped.width < 2 || clipped.height < 2) return {};
    cv::Rect protoRoi(cvFloor(clipped.x * sx), cvFloor(clipped.y * sy),
        std::max(1, cvCeil(clipped.width * sx)), std::max(1, cvCeil(clipped.height * sy)));
    protoRoi &= cv::Rect(0, 0, protoW, protoH);
    if (protoRoi.empty()) return {};

    // Logits > 0 is sigmoid > 0.5; resizing logits keeps edges smooth.
    cv::Mat roiMask;
    cv::resize(logits(protoRoi), roiMask, clipped.size(), 0.0, 0.0, cv::INTER_LINEAR);
    cv::Mat binary = roiMask > 0.0f;

    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(binary, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
    if (contours.empty()) return {};
    const auto largest = std::max_element(contours.begin(), contours.end(), [](const auto& a, const auto& b) {
        return cv::contourArea(a) < cv::contourArea(b);
    });
    if (cv::contourArea(*largest) < 4.0) return {};
    std::vector<cv::Point> simplified;
    cv::approxPolyDP(*largest, simplified, 1.5, true);
    if (simplified.size() < 3) simplified = *largest;
    if (simplified.size() < 3) return {};

    std::vector<DetectionBox::TrailPoint> points;
    points.reserve(simplified.size());
    for (const cv::Point& p : simplified) {
        const float fx = (static_cast<float>(p.x + clipped.x) - padX) / scale;
        const float fy = (static_cast<float>(p.y + clipped.y) - padY) / scale;
        points.push_back({std::clamp(fx / frameW, 0.0f, 1.0f), std::clamp(fy / frameH, 0.0f, 1.0f)});
    }
    return points;
}
} // namespace

void Detector::prepareDirectML() {
#ifdef Z_DIRECTML
    if (!m_preferOpenCL || m_directML || m_directMLFailed || m_modelPath.empty()) return;
    try {
        m_directML = std::make_shared<YoloDirectML>(m_modelPath);
    } catch (const std::exception& error) {
        m_directMLFailed = true;
        std::fprintf(stderr, "[YOLO] DirectML initialization failed; using OpenCV: %s\n", error.what());
    }
#endif
}

std::vector<DetectionBox> Detector::detectYolo(const DecodedVideoFrame& frame, bool bottomUp) {
    try {
        cv::dnn::Net& net = m_yoloNet;
        bool usedOpenCL = false;
        bool fellBackToCpu = false;
        bool usedDirectML = false;
        if (frame.width <= 0 || frame.height <= 0 || frame.rgbData.size() <
            static_cast<size_t>(frame.width) * static_cast<size_t>(frame.height) * 3) {
            m_status = "YOLO: no usable RGB frame";
            return {};
        }

        const int input = m_yoloInputSize;
        cv::Mat rgb(frame.height, frame.width, CV_8UC3, const_cast<uint8_t*>(frame.rgbData.data()));
        const float scale = std::min(
            static_cast<float>(input) / static_cast<float>(frame.width),
            static_cast<float>(input) / static_cast<float>(frame.height));
        const int resizedW = std::max(1, static_cast<int>(std::round(frame.width * scale)));
        const int resizedH = std::max(1, static_cast<int>(std::round(frame.height * scale)));
        const int padX = (input - resizedW) / 2;
        const int padY = (input - resizedH) / 2;
        cv::Mat letterboxed(input, input, CV_8UC3, cv::Scalar(114, 114, 114));
        cv::Mat resized;
        cv::resize(rgb, resized, cv::Size(resizedW, resizedH), 0.0, 0.0, cv::INTER_LINEAR);
        // Flip at model scale, before padding, not the full source texture.
        auto content = letterboxed(cv::Rect(padX, padY, resizedW, resizedH));
        if (bottomUp) cv::flip(resized, content, 0);
        else resized.copyTo(content);

        // DecodedVideoFrame is RGB already. Passing swapRB=true would turn it
        // into BGR and weaken classification for both YOLOv5 and YOLO11 models.
        cv::Mat blob = cv::dnn::blobFromImage(letterboxed, 1.0 / 255.0, cv::Size(), cv::Scalar(), false, false);
        cv::Mat out, protos;
#ifdef Z_DIRECTML
        prepareDirectML();
        if (m_preferOpenCL && m_directML && input == m_defaultYoloInputSize) {
            try {
                m_directML->forward(blob, out, protos);
                usedDirectML = true;
            } catch (const std::exception& error) {
                std::fprintf(stderr, "[YOLO] DirectML inference failed; retrying in OpenCV: %s\n", error.what());
                out.release();
                protos.release();
                m_directML.reset();
                m_directMLFailed = true;
            }
        }
#endif
        if (!usedDirectML) {
            if (m_preferOpenCL && !m_openClFallbackActive && cv::ocl::haveOpenCL()) {
                cv::ocl::setUseOpenCL(true);
                net.setPreferableTarget(cv::dnn::DNN_TARGET_OPENCL);
                usedOpenCL = true;
            } else {
                net.setPreferableTarget(cv::dnn::DNN_TARGET_CPU);
            }
            net.setInput(blob);
            const auto runNet = [&]() {
                std::vector<cv::Mat> outputs;
                if (m_preSelectionLayer.empty()) {
                    net.forward(outputs, net.getUnconnectedOutLayersNames());
                } else {
                    net.forward(outputs, std::vector<cv::String>{m_preSelectionLayer, "output1"});
                }
                for (cv::Mat& output : outputs) {
                    if (output.dims == 4) protos = output;
                    else if (out.empty()) out = output;
                }
            };
            try {
                runNet();
            } catch (const cv::Exception&) {
                if (!usedOpenCL) throw;

                // A model that renders no boxes because an OpenCL driver or layer
                // fails is worse than a slower CPU pass. Remember the fallback so
                // subsequent live detections do not repeatedly throw on the GPU.
                cv::ocl::setUseOpenCL(false);
                net.setPreferableTarget(cv::dnn::DNN_TARGET_CPU);
                net.setInput(blob);
                out = cv::Mat();
                protos = cv::Mat();
                runNet();
                usedOpenCL = false;
                fellBackToCpu = true;
                m_openClFallbackActive = true;
            }
        }

        if (out.type() != CV_32F) { m_status = "YOLO output is not float data"; return {}; }
        if (!out.isContinuous()) out = out.clone();
        if (!protos.empty() && !protos.isContinuous()) protos = protos.clone();

        cv::Mat rows;
        if (!usedDirectML && !m_preSelectionLayer.empty()) {
            const int classes = static_cast<int>(m_classNames.size());
            if (protos.dims != 4 || protos.type() != CV_32F || protos.size[0] != 1 ||
                out.dims != 3 || out.size[0] != 1 || out.size[2] != 4 + classes + protos.size[1]) {
                m_status = "YOLO inference failed: unexpected segmentation prediction or mask dimensions.";
                return {};
            }
            rows = selectSegmentationRows(out.reshape(1, out.size[1]), classes, protos.size[1], m_yoloConfidence);
        } else if (out.dims == 3) {
            const int first = out.size[1];
            const int second = out.size[2];
            if (first < 5 || second < 1) { m_status = "YOLO output has no classes"; return {}; }

            // YOLO11 commonly returns [1, 84, 8400], while some OpenCV and
            // ONNX variants return [1, 8400, 84]. Normalize both to one
            // candidate per row before reading classes.
            if (first <= second && first <= 256) {
                rows = cv::Mat(first, second, CV_32F, out.ptr<float>()).t();
            } else {
                rows = cv::Mat(first, second, CV_32F, out.ptr<float>()).clone();
            }
        } else if (out.dims == 2 && out.rows > 0 && out.cols >= 5) {
            rows = out;
        } else {
            m_status = "YOLO output format is not supported";
            return {};
        }

        const int attributes = rows.cols;
        if (attributes < 5) { m_status = "YOLO output has no classes"; return {}; }

        // Segmentation models (YOLO26-seg / YOLO11-seg) add `nm` mask
        // coefficients to each candidate and a second prototype output.
        const int maskChannels = protos.empty() ? 0 : protos.size[1];
        const bool segmentation = maskChannels > 0 && protos.dims == 4;
        // YOLO26 exports end-to-end by default: x1,y1,x2,y2,score,class,coefs.
        const bool endToEnd = segmentation && attributes == 6 + maskChannels;
        // Class count: from the model's metadata when present; otherwise from
        // the output shape (v8+ heads: 4 box values + classes [+ mask coefs];
        // the classic 85-wide v5 head has an objectness column).
        int numClasses = static_cast<int>(m_classNames.size());
        bool hasObjectness = false;
        if (!segmentation) {
            if (m_classCountKnown) hasObjectness = attributes == numClasses + 5;
            else hasObjectness = attributes == 85;
        }
        const int inferredClasses = endToEnd ? 0 : attributes - (hasObjectness ? 5 : 4) - (segmentation ? maskChannels : 0);
        if (!m_classCountKnown) {
            if (!endToEnd && inferredClasses > 0 && static_cast<int>(m_classNames.size()) != inferredClasses) {
                m_classNames = YoloModel::numberedClassNames(inferredClasses);
                m_classSource.clear();
            }
            numClasses = static_cast<int>(m_classNames.size());
        } else if (!endToEnd && inferredClasses > 0 && inferredClasses != numClasses) {
            m_status = "Model metadata lists " + std::to_string(numClasses) + " classes but the network outputs " +
                std::to_string(inferredClasses) + "; extra classes are shown by number.";
            numClasses = inferredClasses;
        }
        const int classOffset = hasObjectness ? 5 : 4;
        if (!endToEnd && attributes <= classOffset) { m_status = "YOLO output has no class scores"; return {}; }
        const int classEnd = segmentation ? attributes - maskChannels : attributes;
        const auto labelFor = [this](int classId) {
            return classId >= 0 && classId < static_cast<int>(m_classNames.size())
                ? m_classNames[static_cast<size_t>(classId)] : "class " + std::to_string(classId);
        };

        std::vector<cv::Rect> rects; std::vector<float> scores; std::vector<int> classIds;
        std::vector<cv::Rect2f> inputBoxes; // letterbox-space boxes for mask cropping
        std::vector<int> candidateRows;
        for (int i = 0; i < rows.rows; ++i) {
            const float* d = rows.ptr<float>(i);
            if (endToEnd) {
                if (d[4] < m_yoloConfidence) continue;
                const float bw = (d[2] - d[0]) / scale;
                const float bh = (d[3] - d[1]) / scale;
                if (bw <= 1.0f || bh <= 1.0f) continue;
                rects.emplace_back(static_cast<int>((d[0] - padX) / scale), static_cast<int>((d[1] - padY) / scale),
                    static_cast<int>(bw), static_cast<int>(bh));
                scores.push_back(d[4]); classIds.push_back(static_cast<int>(d[5]));
                inputBoxes.emplace_back(d[0], d[1], d[2] - d[0], d[3] - d[1]);
                candidateRows.push_back(i);
                continue;
            }
            const float objectness = hasObjectness ? d[4] : 1.0f;
            if (objectness < m_yoloConfidence) continue;
            int bestClass = -1; float bestScore = 0.0f;
            for (int c = classOffset; c < classEnd; ++c) {
                const float score = d[c];
                if (score > bestScore) { bestScore = score; bestClass = c - classOffset; }
            }
            const float score = objectness * bestScore;
            if (bestClass < 0 || score < m_yoloConfidence) continue;
            const float cx = (d[0] - padX) / scale;
            const float cy = (d[1] - padY) / scale;
            const float bw = d[2] / scale;
            const float bh = d[3] / scale;
            if (bw <= 1.0f || bh <= 1.0f) continue;
            rects.emplace_back(static_cast<int>(cx - bw / 2), static_cast<int>(cy - bh / 2), static_cast<int>(bw), static_cast<int>(bh));
            scores.push_back(score); classIds.push_back(bestClass);
            inputBoxes.emplace_back(d[0] - d[2] / 2, d[1] - d[3] / 2, d[2], d[3]);
            candidateRows.push_back(i);
        }
        std::vector<int> kept;
        if (endToEnd) {
            kept.resize(rects.size());
            std::iota(kept.begin(), kept.end(), 0);
        } else {
            // NMSBoxes is present in older Ubuntu-packaged OpenCV DNN headers;
            // NMSBoxesBatched is not. Class IDs still accompany every candidate.
            cv::dnn::NMSBoxes(rects, scores, m_yoloConfidence, m_yoloNmsThreshold, kept);
        }

        cv::Mat protoMatrix;
        if (segmentation) {
            protoMatrix = cv::Mat(maskChannels, protos.size[2] * protos.size[3], CV_32F, protos.ptr<float>());
        }
        std::vector<DetectionBox> results;
        for (int i : kept) {
            const cv::Rect r = rects[i] & cv::Rect(0, 0, frame.width, frame.height);
            if (r.empty()) continue;
            DetectionBox b; b.x = float(r.x) / frame.width; b.y = float(r.y) / frame.height;
            b.w = float(r.width) / frame.width; b.h = float(r.height) / frame.height; b.confidence = scores[i];
            b.label = labelFor(classIds[i]);
            if (m_classFilterEnabled && !m_allowedClasses.contains(b.label)) continue;
            if (segmentation) {
                const float* d = rows.ptr<float>(candidateRows[i]);
                b.outline = segmentationContour(protoMatrix, protos.size[2], protos.size[3],
                    d + (attributes - maskChannels), inputBoxes[i], input, padX, padY, scale,
                    frame.width, frame.height);
                b.outlineIsSemantic = !b.outline.empty();
            }
            results.push_back(b);
        }
        std::sort(results.begin(), results.end(), [](const DetectionBox& a, const DetectionBox& b) {
            return a.confidence > b.confidence;
        });
        if (results.size() > kMaxYoloResults) results.resize(kMaxYoloResults);
        std::ostringstream status;
        status << "YOLO " << (usedDirectML ? "DirectML" : (usedOpenCL ? "OpenCL" : "CPU"))
             << (m_preferOpenCL && m_directMLFailed ? " (DirectML fallback)" : "")
             << (fellBackToCpu ? " (OpenCL fallback)" : (m_openClFallbackActive ? " (OpenCL unavailable)" : ""))
               << ": " << results.size() << (results.size() == 1 ? " object" : " objects")
               << inputSizeNoteLocked();
        m_status = status.str();
        return results;
    } catch (const cv::Exception& e) {
        if (!m_yoloInputFixed && m_failedYoloInputSize == 0 && m_yoloInputSize != m_defaultYoloInputSize) {
            // Dynamic-shape exports can still contain size-specific nodes.
            // Retry this frame once at the model's automatic size and keep
            // that size until the user picks another one; the status notes it.
            std::fprintf(stderr, "[YOLO] inference failed at %d px; retrying at %d px: %s\n",
                m_yoloInputSize, m_defaultYoloInputSize, compactErrorDetail(e.what()).c_str());
            m_failedYoloInputSize = m_yoloInputSize;
            m_yoloInputSize = m_defaultYoloInputSize;
            return detectYolo(frame, bottomUp);
        }
        m_status = "YOLO inference failed at " + std::to_string(m_yoloInputSize) +
            " px; the model remains loaded. " +
            (m_yoloInputFixed ? std::string() : "Choose Automatic resolution or re-export the model. ") +
            "Details: " + compactErrorDetail(e.what());
        return {};
    }
}
#endif

std::vector<uint8_t> Detector::buildMaskFromBoxes(
    int width,
    int height,
    const std::vector<DetectionBox>& boxes,
    float featherPx,
    DetectionShape shape,
    float outlineWidthPx,
    float paddingPx) {
    std::vector<uint8_t> mask(static_cast<size_t>(std::max(0, width) * std::max(0, height)), 0);
    if (width <= 0 || height <= 0 || boxes.empty()) return mask;

    const float feather = std::max(0.0f, featherPx);
    const float padding = std::max(0.0f, paddingPx);
    // Borders and tracers are whole pixels wide: "6 px" covers exactly six
    // rows and columns, with any feather added outside that solid band.
    const int borderWidth = std::max(1, static_cast<int>(std::lround(outlineWidthPx)));
    const bool border = shape == DetectionShape::Outline || shape == DetectionShape::EspLine;
    const auto store = [&](int x, int y, float alpha) {
        if (alpha <= 0.0f) return;
        const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x);
        const int value = static_cast<int>(std::min(alpha, 1.0f) * 255.0f);
        mask[idx] = static_cast<uint8_t>(std::max<int>(mask[idx], value));
    };

    for (const auto& box : boxes) {
        // Pixel-snapped padded bounds [bx0, bx1) x [by0, by1), deliberately not
        // clamped: geometry comes from the real box and only its visible part is
        // rasterized, so a box that leaves the frame (often because of padding)
        // is cut by the frame edge instead of being squeezed or redrawn along it.
        const int bx0 = static_cast<int>(std::floor(box.x * width - padding));
        const int by0 = static_cast<int>(std::floor(box.y * height - padding));
        const int bx1 = static_cast<int>(std::ceil((box.x + box.w) * width + padding));
        const int by1 = static_cast<int>(std::ceil((box.y + box.h) * height + padding));
        if (bx1 <= bx0 || by1 <= by0) continue;
        // A border's feather also softens its outer side, beyond the box.
        const int reach = border ? static_cast<int>(std::ceil(feather)) : 0;
        const int x0 = std::clamp(bx0 - reach, 0, width);
        const int y0 = std::clamp(by0 - reach, 0, height);
        const int x1 = std::clamp(bx1 + reach, 0, width);
        const int y1 = std::clamp(by1 + reach, 0, height);
        const float centerX = (bx0 + bx1 - 1) * 0.5f;
        const float centerY = (by0 + by1 - 1) * 0.5f;
        const float radiusX = std::max(0.5f, (bx1 - bx0) * 0.5f);
        const float radiusY = std::max(0.5f, (by1 - by0) * 0.5f);
        const bool hasPersonOutline = shape == DetectionShape::Segmentation &&
            box.outlineIsSemantic && box.outline.size() >= 3;
        if (x1 <= x0 || y1 <= y0) continue; // entirely outside the frame
        if (hasPersonOutline) {
            rasterizeSilhouette(box, width, height, bx0, by0, bx1, by1, feather, padding, store);
            continue;
        }

        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                // Whole pixels between this pixel and the nearest edge of the
                // padded box: 0 on its outermost ring, negative outside it.
                const int inside = std::min(std::min(x - bx0, bx1 - 1 - x), std::min(y - by0, by1 - 1 - y));
                float alpha = 1.0f;
                if (border) {
                    if (inside >= borderWidth) {
                        alpha = feather > 0.0f
                            ? 1.0f - static_cast<float>(inside - borderWidth + 1) / (feather + 1.0f) : 0.0f;
                    } else if (inside < 0) {
                        const int dx = std::max({bx0 - x, 0, x - (bx1 - 1)});
                        const int dy = std::max({by0 - y, 0, y - (by1 - 1)});
                        const float distance = std::sqrt(static_cast<float>(dx * dx + dy * dy));
                        alpha = feather > 0.0f ? 1.0f - distance / (feather + 1.0f) : 0.0f;
                    }
                } else {
                    if (shape == DetectionShape::Ellipse) {
                        const float dx = (x - centerX) / radiusX;
                        const float dy = (y - centerY) / radiusY;
                        const float distance = std::sqrt(dx * dx + dy * dy);
                        if (distance > 1.0f) continue;
                        if (feather > 0.0f) {
                            const float featherNorm = feather / std::min(radiusX, radiusY);
                            alpha = std::clamp((1.0f - distance) / std::max(0.0001f, featherNorm), 0.0f, 1.0f);
                        }
                    }
                    if (feather > 0.0f) {
                        alpha = std::min(alpha, std::clamp(static_cast<float>(inside) / feather, 0.0f, 1.0f));
                    }
                }
                store(x, y, alpha);
            }
        }

        if (shape == DetectionShape::EspLine) {
            // Tracer from the bottom-centre of the frame (detector y=0) to the
            // bottom-centre of the padded box, as wide as the border.
            const DetectionBox::TrailPoint from {0.5f, 0.0f};
            const DetectionBox::TrailPoint to {
                std::clamp(box.x + box.w * 0.5f, 0.0f, 1.0f),
                std::clamp(box.y - padding / static_cast<float>(height), 0.0f, 1.0f)};
            const float halfWidth = std::max(0.5f, borderWidth * 0.5f);
            const float lineReach = halfWidth + feather + 1.0f;
            const int lx0 = std::clamp(static_cast<int>(std::floor(std::min(from.x, to.x) * width - lineReach)), 0, width);
            const int lx1 = std::clamp(static_cast<int>(std::ceil(std::max(from.x, to.x) * width + lineReach)), 0, width);
            const int ly0 = std::clamp(static_cast<int>(std::floor(std::min(from.y, to.y) * height - lineReach)), 0, height);
            const int ly1 = std::clamp(static_cast<int>(std::ceil(std::max(from.y, to.y) * height + lineReach)), 0, height);
            for (int y = ly0; y < ly1; ++y) {
                for (int x = lx0; x < lx1; ++x) {
                    const float distance = distanceToSegmentPixels(
                        static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, from, to, width, height);
                    float alpha = 1.0f;
                    if (distance > halfWidth) {
                        alpha = feather > 0.0f ? 1.0f - (distance - halfWidth) / (feather + 1.0f) : 0.0f;
                    }
                    store(x, y, alpha);
                }
            }
        }
    }
    return mask;
}
