#ifndef MASKGENERATOR_H
#define MASKGENERATOR_H

#include <vector>
#include <cstdint>
#include <string>
#include <QPainterPath>
#include <QSize>
#include <QTransform>
#include "core/project.h"
#include "engine/detector.h"

// Start full for Subtract or Intersect, empty otherwise. Subtract exclusions last.
class MaskGenerator {
public:
    // Feather and expansion use pixels at this reference height.
    static constexpr double kReferenceHeight = 1080.0;

    struct Sample {
        double posX = 0.5;
        double posY = 0.5;
        double scaleX = 1.0;
        double scaleY = 1.0;
        double rotation = 0.0;
        double feather = 0.0;
        double opacity = 1.0;
        double expansion = 0.0;
        std::vector<MaskPoint> points;
        bool topologyHeld = false;
    };

    static Sample sample(const ClipMask& mask, double clipLocalTime);
    static QTransform transformFor(const Sample& sample, int width, int height);
    // Shape in mask-local pixels (centre of the frame at the origin).
    static QPainterPath localPath(const ClipMask& mask, const Sample& sample, int width, int height);
    // Final outline in raster pixels: transform plus expansion. Open or
    // degenerate paths return an empty path (they select nothing).
    static QPainterPath outlinePath(const ClipMask& mask, const Sample& sample, int width, int height, double pixelScale);
    static bool coversArea(const ClipMask& mask, const Sample& sample);

    // Preserve the source aspect ratio at the target height.
    static QSize rasterSize(int targetWidth, int targetHeight, int sourceWidth, int sourceHeight);

    // Combine exclusions separately and subtract them last.
    struct Use {
        const ClipMask* mask = nullptr;
        bool exclude = false;
    };
    // Clip masks (maskSourceClip) that cut the clip: cut-outs keep their
    // area, "remove inside" masks are excluded.
    static std::vector<Use> clipUses(const std::vector<ClipMask>& masks);
    // The masks an effect references, in mask-list order (the combination
    // order). Disabled, missing and clip masks do not limit effects.
    static std::vector<Use> effectUses(const std::vector<ClipMask>& masks, const std::vector<EffectMaskRef>& refs);

    // Rasterizes a selection (255 = selected). Empty when nothing is used.
    static std::vector<uint8_t> renderSelection(int width, int height, const std::vector<Use>& uses,
        double localTime, double pixelScale = 1.0);
    // Changes whenever the selection's raster would; 0 when nothing is used.
    static uint64_t selectionSignature(int width, int height, const std::vector<Use>& uses,
        double localTime, double pixelScale = 1.0);

    // Every enabled mask of one kind as a single selection: effect masks
    // (excludeRegion marks removal masks) or, with clipMasks, the clip masks.
    static std::vector<uint8_t> renderMask(
        int width,
        int height,
        const std::vector<ClipMask>& masks,
        double clipLocalTime,
        bool clipMasks = false,
        double pixelScale = 1.0
    );

    static uint64_t signature(
        int width,
        int height,
        const std::vector<ClipMask>& masks,
        double clipLocalTime,
        bool clipMasks = false,
        double pixelScale = 1.0
    );
    // Effects no longer pick masks by id here (use effectUses); keep an old
    // effect-id argument from silently converting to `clipMasks`.
    static std::vector<uint8_t> renderMask(int, int, const std::vector<ClipMask>&, double, const char*, ...) = delete;
    static uint64_t signature(int, int, const std::vector<ClipMask>&, double, const char*, ...) = delete;

    // Converts a bottom-up video contour to an editable polygon relative
    // to its bounding box in the editor's top-down mask space.
    static std::vector<MaskPoint> subjectPath(const DetectionBox& box);
    static ClipMask createRectangleMask(const std::string& id, const std::string& name = "Mask 1");
    static ClipMask createEllipseMask(const std::string& id, const std::string& name = "Mask 1");
    static ClipMask createPolygonMask(const std::string& id, const std::vector<MaskPoint>& points, const std::string& name = "Mask 1");
    // Converts a rectangle/ellipse into an equivalent editable path, keeping
    // its transform, animation and settings.
    static void convertToPath(ClipMask& mask);
    // Use GrabCut if available, otherwise the detector outline or box.
    static std::vector<MaskPoint> traceObjectOutline(
        const DecodedVideoFrame& frame,
        const DetectionBox& box,
        bool* usedComputerVision = nullptr);

    static void applyFeather(uint8_t* data, int width, int height, float featherPx);
};

#endif // MASKGENERATOR_H
