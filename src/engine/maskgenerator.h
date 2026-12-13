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

// Rasterizes clip masks. Preview, effect masking and export all go through
// renderMask(), and the preview overlay/hit-testing use the same path
// builders, so what is drawn while editing is what renders.
//
// Combination order is the list order. The first enabled mask combines with
// an empty selection for Add/Difference and with a full selection for
// Subtract/Intersect (so "Subtract" alone cuts a hole, as in After Effects).
// Each mask is feathered, then inverted, then scaled by its opacity before it
// is combined. Masks marked excludeRegion form a second group whose combined
// area is removed from the result (or from the whole frame if no other masks
// apply), so they block effects / punch holes in the clip.
class MaskGenerator {
public:
    // Feather and expansion values are pixels at this frame height. Masks
    // scale with the output so a 6 px feather looks the same in a small
    // preview and in a 4K export.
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

    // Mask raster size for a render target: the source's aspect ratio at the
    // target's height. Sampling this through texture coordinates keeps mask
    // geometry identical for any preview widget shape or export size.
    static QSize rasterSize(int targetWidth, int targetHeight, int sourceWidth, int sourceHeight);

    static bool appliesTo(const ClipMask& mask, const std::string& targetEffectId,
        bool targetSourceClip, const std::string& targetPluginId);

    static std::vector<uint8_t> renderMask(
        int width,
        int height,
        const std::vector<ClipMask>& masks,
        double clipLocalTime,
        const std::string& targetEffectId = "",
        bool targetSourceClip = false,
        const std::string& targetPluginId = "",
        double pixelScale = 1.0
    );

    static uint64_t signature(
        int width,
        int height,
        const std::vector<ClipMask>& masks,
        double clipLocalTime,
        const std::string& targetEffectId = "",
        bool targetSourceClip = false,
        const std::string& targetPluginId = "",
        double pixelScale = 1.0
    );

    static ClipMask createRectangleMask(const std::string& id, const std::string& name = "Mask 1");
    static ClipMask createEllipseMask(const std::string& id, const std::string& name = "Mask 1");
    static ClipMask createPolygonMask(const std::string& id, const std::vector<MaskPoint>& points, const std::string& name = "Mask 1");
    // Converts a rectangle/ellipse into an equivalent editable path, keeping
    // its transform, animation and settings.
    static void convertToPath(ClipMask& mask);
    // Trace an editable polygon from a detected box. Uses GrabCut when OpenCV
    // is available and falls back to the detector's guide or box rectangle.
    static std::vector<MaskPoint> traceObjectOutline(
        const DecodedVideoFrame& frame,
        const DetectionBox& box,
        bool* usedComputerVision = nullptr);

    static void applyFeather(uint8_t* data, int width, int height, float featherPx);
};

#endif // MASKGENERATOR_H
