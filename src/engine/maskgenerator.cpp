#include "maskgenerator.h"
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPainterPathStroker>
#include <cmath>
#include <algorithm>
#include <latch>
#include "core/parallel.h"
#include <cstdlib>
#ifdef Z_HAS_OPENCV_DNN
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#if __has_include(<opencv2/geometry.hpp>)
// OpenCV 5 moved contourArea/approxPolyDP/arcLength out of imgproc.
#include <opencv2/geometry.hpp>
#endif
#endif

MaskGenerator::Sample MaskGenerator::sample(const ClipMask& mask, double t) {
    Sample s;
    s.posX = mask.evalProp(mask.posXCurve, mask.posX, t);
    s.posY = mask.evalProp(mask.posYCurve, mask.posY, t);
    s.scaleX = mask.evalProp(mask.scaleXCurve, mask.scaleX, t);
    s.scaleY = mask.evalProp(mask.scaleYCurve, mask.scaleY, t);
    s.rotation = mask.evalProp(mask.rotationCurve, mask.rotation, t);
    s.feather = std::max(0.0, mask.evalProp(mask.featherCurve, mask.feather, t));
    s.opacity = std::clamp(mask.evalProp(mask.opacityCurve, mask.opacity, t), 0.0, 1.0);
    s.expansion = mask.evalProp(mask.expansionCurve, mask.expansion, t);
    if (mask.hasEditablePath()) s.points = mask.evalPoints(t, &s.topologyHeld);
    return s;
}

QTransform MaskGenerator::transformFor(const Sample& s, int width, int height) {
    QTransform transform;
    transform.translate(s.posX * width, s.posY * height);
    transform.rotate(s.rotation);
    transform.scale(s.scaleX, s.scaleY);
    return transform;
}

QPainterPath MaskGenerator::localPath(const ClipMask& mask, const Sample& s, int width, int height) {
    QPainterPath path;
    if (mask.shapeType == MaskShapeType::Rectangle) {
        path.addRect(-0.25 * width, -0.25 * height, 0.5 * width, 0.5 * height);
        return path;
    }
    if (mask.shapeType == MaskShapeType::Ellipse) {
        path.addEllipse(QPointF(0.0, 0.0), 0.25 * width, 0.25 * height);
        return path;
    }
    const auto& points = s.points;
    if (points.empty()) return path;
    const auto toLocal = [width, height](float x, float y) {
        return QPointF((x - 0.5) * width, (y - 0.5) * height);
    };
    const bool curves = mask.shapeType == MaskShapeType::Bezier;
    const auto segmentTo = [&](const MaskPoint& prev, const MaskPoint& curr) {
        if (curves && (MaskPath::isSmooth(prev) || MaskPath::isSmooth(curr))) {
            path.cubicTo(toLocal(prev.x + prev.outHandleX, prev.y + prev.outHandleY),
                toLocal(curr.x + curr.inHandleX, curr.y + curr.inHandleY),
                toLocal(curr.x, curr.y));
        } else {
            path.lineTo(toLocal(curr.x, curr.y));
        }
    };
    path.moveTo(toLocal(points[0].x, points[0].y));
    for (size_t i = 1; i < points.size(); ++i) segmentTo(points[i - 1], points[i]);
    if (mask.closed && points.size() > 2) {
        segmentTo(points.back(), points.front());
        path.closeSubpath();
    }
    return path;
}

bool MaskGenerator::coversArea(const ClipMask& mask, const Sample& s) {
    if (!mask.hasEditablePath()) return true;
    return mask.closed && s.points.size() >= 3;
}

QPainterPath MaskGenerator::outlinePath(const ClipMask& mask, const Sample& s, int width, int height, double pixelScale) {
    if (width <= 0 || height <= 0 || !coversArea(mask, s)) return {};
    QPainterPath path = transformFor(s, width, height).map(localPath(mask, s, width, height));
    const double expansionPx = s.expansion * pixelScale;
    if (std::abs(expansionPx) > 0.01) {
        QPainterPathStroker stroker;
        stroker.setWidth(std::abs(expansionPx) * 2.0);
        stroker.setJoinStyle(Qt::RoundJoin);
        const QPainterPath border = stroker.createStroke(path);
        path = expansionPx > 0.0 ? path.united(border) : path.subtracted(border);
    }
    return path;
}

QSize MaskGenerator::rasterSize(int targetWidth, int targetHeight, int sourceWidth, int sourceHeight) {
    if (targetWidth <= 0 || targetHeight <= 0) return {};
    if (sourceWidth <= 0 || sourceHeight <= 0) return {targetWidth, targetHeight};
    const double aspect = static_cast<double>(sourceWidth) / sourceHeight;
    const int width = std::max(1, static_cast<int>(std::lround(targetHeight * aspect)));
    return {width, targetHeight};
}

std::vector<MaskGenerator::Use> MaskGenerator::clipUses(const std::vector<ClipMask>& masks) {
    std::vector<Use> uses;
    for (const auto& m : masks) {
        if (m.enabled && m.maskSourceClip) uses.push_back({&m, m.excludeRegion});
    }
    return uses;
}

std::vector<MaskGenerator::Use> MaskGenerator::effectUses(const std::vector<ClipMask>& masks,
    const std::vector<EffectMaskRef>& refs) {
    std::vector<Use> uses;
    if (refs.empty()) return uses;
    for (const auto& m : masks) {
        if (!m.enabled || m.maskSourceClip) continue;
        const auto ref = std::find_if(refs.begin(), refs.end(), [&m](const EffectMaskRef& r) { return r.maskId == m.id; });
        if (ref != refs.end()) uses.push_back({&m, ref->outside});
    }
    return uses;
}

namespace {
std::vector<MaskGenerator::Use> usesOfKind(const std::vector<ClipMask>& masks, bool clipMasks) {
    std::vector<MaskGenerator::Use> uses;
    for (const auto& m : masks) {
        if (m.enabled && m.maskSourceClip == clipMasks) uses.push_back({&m, m.excludeRegion});
    }
    return uses;
}
} // namespace

uint64_t MaskGenerator::signature(int width, int height, const std::vector<ClipMask>& masks,
    double clipLocalTime, bool clipMasks, double pixelScale) {
    return selectionSignature(width, height, usesOfKind(masks, clipMasks), clipLocalTime, pixelScale);
}

std::vector<uint8_t> MaskGenerator::renderMask(int width, int height, const std::vector<ClipMask>& masks,
    double clipLocalTime, bool clipMasks, double pixelScale) {
    return renderSelection(width, height, usesOfKind(masks, clipMasks), clipLocalTime, pixelScale);
}

uint64_t MaskGenerator::selectionSignature(
    int width,
    int height,
    const std::vector<Use>& uses,
    double clipLocalTime,
    double pixelScale
) {
    if (width <= 0 || height <= 0 || uses.empty()) return 0;
    uint64_t hash = 1469598103934665603ull;
    const auto mix = [&hash](const void* data, size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 1099511628211ull;
    };
    const auto mixValue = [&mix](auto value) { mix(&value, sizeof(value)); };

    mixValue(width);
    mixValue(height);
    mixValue(pixelScale);
    // The raster depends only on which masks take part and how, not on which
    // effect asks, so effects sharing the same masks share one cached raster.
    for (const auto& use : uses) {
        const ClipMask& m = *use.mask;
        mix(m.id.data(), m.id.size());
        const Sample s = sample(m, clipLocalTime);
        mixValue(static_cast<int>(m.shapeType));
        mixValue(static_cast<int>(m.mode));
        mixValue(m.inverted);
        mixValue(use.exclude);
        mixValue(m.closed);
        mixValue(s.posX);
        mixValue(s.posY);
        mixValue(s.scaleX);
        mixValue(s.scaleY);
        mixValue(s.rotation);
        mixValue(s.feather);
        mixValue(s.opacity);
        mixValue(s.expansion);
        for (const auto& p : s.points) {
            mixValue(p.x);
            mixValue(p.y);
            mixValue(p.inHandleX);
            mixValue(p.inHandleY);
            mixValue(p.outHandleX);
            mixValue(p.outHandleY);
        }
        mixValue(s.points.size());
    }
    return hash | 1ull;
}

std::vector<uint8_t> MaskGenerator::renderSelection(
    int width,
    int height,
    const std::vector<Use>& uses,
    double clipLocalTime,
    double pixelScale
) {
    if (width <= 0 || height <= 0 || uses.empty()) return {};

    // "Keep" masks select where the effect/clip shows; "exclude" masks remove
    // their area from that selection (or from everything when there are no
    // keep masks). Each group combines with its own list order and modes.
    std::vector<const ClipMask*> keepMasks;
    std::vector<const ClipMask*> excludeMasks;
    for (const auto& use : uses) {
        (use.exclude ? excludeMasks : keepMasks).push_back(use.mask);
    }
    if (keepMasks.empty() && excludeMasks.empty()) return {};

    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    std::vector<uint8_t> layerData(pixelCount);

    const auto combineGroup = [&](const std::vector<const ClipMask*>& group) {
        // Subtract/Intersect as the first operation act on the whole frame.
        const MaskMode firstMode = group.front()->mode;
        const uint8_t initial = (firstMode == MaskMode::Subtract || firstMode == MaskMode::Intersect) ? 255 : 0;
        std::vector<uint8_t> composite(pixelCount, initial);

        for (const auto* mask : group) {
            const Sample s = sample(*mask, clipLocalTime);
            const QPainterPath path = outlinePath(*mask, s, width, height, pixelScale);

            QImage layer(width, height, QImage::Format_Grayscale8);
            layer.fill(0);
            if (!path.isEmpty()) {
                QPainter painter(&layer);
                painter.setRenderHint(QPainter::Antialiasing, true);
                painter.setPen(Qt::NoPen);
                painter.setBrush(QColor(255, 255, 255));
                painter.drawPath(path);
            }

            // QImage scanlines are padded to a 4-byte boundary for odd widths.
            // Copy rows into packed storage before applying full-frame operations;
            // treating constBits() as width*height contiguous bytes corrupts masks.
            for (int y = 0; y < height; ++y) {
                std::copy_n(layer.constScanLine(y), width,
                    layerData.begin() + static_cast<size_t>(y) * static_cast<size_t>(width));
            }

            const double featherPx = s.feather * pixelScale;
            if (featherPx > 0.5) {
                applyFeather(layerData.data(), width, height, static_cast<float>(featherPx));
            }
            if (mask->inverted) {
                for (auto& value : layerData) value = static_cast<uint8_t>(255 - value);
            }
            if (s.opacity < 0.999) {
                const float op = static_cast<float>(s.opacity);
                for (auto& value : layerData) value = static_cast<uint8_t>(value * op);
            }

            // The first mask combines with an empty (Add/Difference) or full
            // (Subtract/Intersect) selection, which reduces to a copy.
            if (mask == group.front()) {
                if (mask->mode == MaskMode::Subtract) {
                    for (size_t i = 0; i < pixelCount; ++i) composite[i] = static_cast<uint8_t>(255 - layerData[i]);
                } else {
                    composite = layerData;
                }
                continue;
            }

            switch (mask->mode) {
                case MaskMode::Add:
                    for (size_t i = 0; i < pixelCount; ++i) {
                        const int a = composite[i];
                        const int b = layerData[i];
                        composite[i] = static_cast<uint8_t>(a + b - (a * b + 127) / 255);
                    }
                    break;
                case MaskMode::Subtract:
                    for (size_t i = 0; i < pixelCount; ++i) {
                        composite[i] = static_cast<uint8_t>((composite[i] * (255 - layerData[i]) + 127) / 255);
                    }
                    break;
                case MaskMode::Intersect:
                    for (size_t i = 0; i < pixelCount; ++i) {
                        composite[i] = static_cast<uint8_t>((composite[i] * layerData[i] + 127) / 255);
                    }
                    break;
                case MaskMode::Difference:
                    for (size_t i = 0; i < pixelCount; ++i) {
                        const int a = composite[i];
                        const int b = layerData[i];
                        composite[i] = static_cast<uint8_t>((a * (255 - b) + b * (255 - a) + 127) / 255);
                    }
                    break;
            }
        }
        return composite;
    };

    std::vector<uint8_t> result = keepMasks.empty()
        ? std::vector<uint8_t>(pixelCount, 255)
        : combineGroup(keepMasks);
    if (!excludeMasks.empty()) {
        const std::vector<uint8_t> excluded = combineGroup(excludeMasks);
        for (size_t i = 0; i < pixelCount; ++i) {
            result[i] = static_cast<uint8_t>((result[i] * (255 - excluded[i]) + 127) / 255);
        }
    }
    return result;
}

ClipMask MaskGenerator::createRectangleMask(const std::string& id, const std::string& name) {
    ClipMask m;
    m.id = id;
    m.name = name;
    m.shapeType = MaskShapeType::Rectangle;
    m.feather = 6.0;
    m.closed = true;
    m.points = MaskPath::rectanglePoints();
    return m;
}

ClipMask MaskGenerator::createEllipseMask(const std::string& id, const std::string& name) {
    ClipMask m;
    m.id = id;
    m.name = name;
    m.shapeType = MaskShapeType::Ellipse;
    m.feather = 8.0;
    m.closed = true;
    return m;
}

ClipMask MaskGenerator::createPolygonMask(const std::string& id, const std::vector<MaskPoint>& points, const std::string& name) {
    ClipMask m;
    m.id = id;
    m.name = name;
    m.shapeType = MaskShapeType::Polygon;
    m.feather = 4.0;
    m.points = points;
    m.closed = true;
    return m;
}

void MaskGenerator::convertToPath(ClipMask& mask) {
    if (mask.shapeType == MaskShapeType::Rectangle) {
        mask.points = MaskPath::rectanglePoints();
        mask.shapeType = MaskShapeType::Polygon;
    } else if (mask.shapeType == MaskShapeType::Ellipse) {
        mask.points = MaskPath::ellipsePoints();
        mask.shapeType = MaskShapeType::Bezier;
    } else {
        return;
    }
    mask.closed = true;
    mask.pathKeyframes.clear();
}

std::vector<MaskPoint> MaskGenerator::subjectPath(const DetectionBox& box) {
    if (!box.outlineIsSemantic || box.outline.size() < 3 || box.w <= 0 || box.h <= 0) return {};
    std::vector<MaskPoint> path;
    path.reserve(box.outline.size());
    const float scaleX = std::max(0.01f, box.w * 2.0f);
    const float scaleY = std::max(0.01f, box.h * 2.0f);
    for (const auto& point : box.outline) {
        path.push_back({0.5f + (point.x - box.x - box.w * 0.5f) / scaleX,
                        0.5f - (point.y - box.y - box.h * 0.5f) / scaleY});
    }
    return path;
}

std::vector<MaskPoint> MaskGenerator::traceObjectOutline(
    const DecodedVideoFrame& frame,
    const DetectionBox& box,
    bool* usedComputerVision) {
    if (usedComputerVision) *usedComputerVision = false;
#ifdef Z_HAS_OPENCV_DNN
    const size_t expectedRgbBytes = static_cast<size_t>(std::max(0, frame.width)) *
        static_cast<size_t>(std::max(0, frame.height)) * 3;
    if (frame.width > 2 && frame.height > 2 && frame.rgbData.size() == expectedRgbBytes &&
        box.w > 0.0f && box.h > 0.0f) {
        try {
            cv::Mat image(frame.height, frame.width, CV_8UC3,
                const_cast<uint8_t*>(frame.rgbData.data()), static_cast<size_t>(frame.width) * 3);
            const int x0 = std::clamp(static_cast<int>(std::floor(box.x * frame.width)), 0, frame.width - 1);
            const int y0 = std::clamp(static_cast<int>(std::floor(box.y * frame.height)), 0, frame.height - 1);
            const int x1 = std::clamp(static_cast<int>(std::ceil((box.x + box.w) * frame.width)), x0 + 1, frame.width);
            const int y1 = std::clamp(static_cast<int>(std::ceil((box.y + box.h) * frame.height)), y0 + 1, frame.height);
            const cv::Rect roi(x0, y0, x1 - x0, y1 - y0);
            if (roi.width > 2 && roi.height > 2) {
                cv::Mat labels(frame.height, frame.width, CV_8UC1, cv::Scalar(cv::GC_BGD));
                cv::Mat backgroundModel, foregroundModel;
                cv::grabCut(image, labels, roi, backgroundModel, foregroundModel, 3, cv::GC_INIT_WITH_RECT);
                cv::Mat foreground = (labels == cv::GC_FGD) | (labels == cv::GC_PR_FGD);
                std::vector<std::vector<cv::Point>> contours;
                cv::findContours(foreground, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
                if (!contours.empty()) {
                    const auto largest = std::max_element(contours.begin(), contours.end(), [](const auto& a, const auto& b) {
                        return cv::contourArea(a) < cv::contourArea(b);
                    });
                    if (cv::contourArea(*largest) >= std::max(4.0, roi.area() * 0.01)) {
                        std::vector<cv::Point> simplified;
                        cv::approxPolyDP(*largest, simplified,
                            std::max(1.0, cv::arcLength(*largest, true) * 0.01), true);
                        if (simplified.size() >= 3) {
                            constexpr size_t maxPoints = 128;
                            std::vector<MaskPoint> points;
                            const size_t stride = std::max<size_t>(1, (simplified.size() + maxPoints - 1) / maxPoints);
                            for (size_t i = 0; i < simplified.size(); i += stride) {
                                points.push_back({
                                    std::clamp(static_cast<float>(simplified[i].x) / frame.width, 0.0f, 1.0f),
                                    std::clamp(static_cast<float>(simplified[i].y) / frame.height, 0.0f, 1.0f),
                                    0, 0, 0, 0
                                });
                            }
                            if (points.size() >= 3) {
                                if (usedComputerVision) *usedComputerVision = true;
                                return points;
                            }
                        }
                    }
                }
            }
        } catch (const cv::Exception&) {
            // Segmentation may fail on low-texture or degenerate selections;
            // the editable detector geometry below is the deliberate fallback.
        }
    }
#else
    Q_UNUSED(frame);
#endif

    std::vector<MaskPoint> fallback;
    if (box.outline.size() >= 3) {
        fallback.reserve(box.outline.size());
        for (const auto& point : box.outline) {
            fallback.push_back({point.x, point.y, 0, 0, 0, 0});
        }
        return fallback;
    }
    const float x0 = std::clamp(box.x, 0.0f, 1.0f);
    const float y0 = std::clamp(box.y, 0.0f, 1.0f);
    const float x1 = std::clamp(box.x + box.w, 0.0f, 1.0f);
    const float y1 = std::clamp(box.y + box.h, 0.0f, 1.0f);
    return {{x0, y0, 0, 0, 0, 0}, {x1, y0, 0, 0, 0, 0},
            {x1, y1, 0, 0, 0, 0}, {x0, y1, 0, 0, 0, 0}};
}

namespace {
// Row/column split for the feather passes (see core/parallel.h).
template <typename Body>
void parallelRanges(int count, size_t workPerItem, const Body& body) {
    Parallel::forRanges(static_cast<size_t>(std::max(count, 0)), workPerItem,
        [&body](size_t begin, size_t end) {
            body(static_cast<int>(begin), static_cast<int>(end));
        });
}
} // namespace

void MaskGenerator::applyFeather(uint8_t* data, int width, int height, float featherPx) {
    int radius = static_cast<int>(std::round(featherPx));
    if (radius <= 0 || width <= 0 || height <= 0) return;
    radius = std::min(radius, std::min(width, height) / 2);
    const int count = 2 * radius + 1;
    // Exact floor(sum / count) via a 64-bit reciprocal: sums never exceed
    // 255 * count, far below the 2^40 / count bound where this stays exact.
    // Integer division per pixel was the dominant cost of feathering.
    const uint64_t reciprocal = ((uint64_t{1} << 40) + static_cast<uint64_t>(count) - 1) / static_cast<uint64_t>(count);
    const auto average = [reciprocal](int sum) {
        return static_cast<uint8_t>((static_cast<uint64_t>(sum) * reciprocal) >> 40);
    };
    const size_t stride = static_cast<size_t>(width);
    std::vector<uint8_t> temp(stride * static_cast<size_t>(height));

    // Horizontal box pass (clamped edges); rows are independent.
    parallelRanges(height, stride, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            const uint8_t* row = data + static_cast<size_t>(y) * stride;
            uint8_t* out = temp.data() + static_cast<size_t>(y) * stride;
            int sum = 0;
            for (int k = -radius; k <= radius; ++k) sum += row[std::clamp(k, 0, width - 1)];
            for (int x = 0; x < width; ++x) {
                out[x] = average(sum);
                sum += row[std::min(x + radius + 1, width - 1)] - row[std::max(x - radius, 0)];
            }
        }
    });

    // Vertical box pass. Running sums are kept per column and updated a whole
    // row at a time, so memory is read sequentially (the column-by-column
    // version thrashed the cache and dominated mask time). Same result.
    // Column ranges are independent, so each thread keeps its own sums.
    parallelRanges(width, static_cast<size_t>(height), [&](int firstColumn, int lastColumn) {
        const int span = lastColumn - firstColumn;
        std::vector<int> sums(static_cast<size_t>(span), 0);
        for (int k = -radius; k <= radius; ++k) {
            const uint8_t* row = temp.data() + static_cast<size_t>(std::clamp(k, 0, height - 1)) * stride + firstColumn;
            for (int x = 0; x < span; ++x) sums[x] += row[x];
        }
        for (int y = 0; y < height; ++y) {
            uint8_t* out = data + static_cast<size_t>(y) * stride + firstColumn;
            for (int x = 0; x < span; ++x) out[x] = average(sums[x]);
            const uint8_t* add = temp.data() + static_cast<size_t>(std::min(y + radius + 1, height - 1)) * stride + firstColumn;
            const uint8_t* remove = temp.data() + static_cast<size_t>(std::max(y - radius, 0)) * stride + firstColumn;
            for (int x = 0; x < span; ++x) sums[x] += add[x] - remove[x];
        }
    });
}
