#pragma once

#include "engine/videoframe.h"
#include "spatial/depthmap.h"
#include "spatial/scene.h"

#include <QImage>
#include <QSize>

#include <memory>
#include <optional>

namespace Spatial {

enum class ViewMode { Wire, Solid, Material, Rendered };

struct RenderRequest {
    const Scene* scene = nullptr;
    double time = 0.0;        // clip clock, drives the animation
    double footageTime = 0.0; // footage clock, drives tracks
    QSize size;
    QRectF footageRect{0, 0, 1, 1}; // where the footage sits on the canvas, y down
    std::shared_ptr<const DecodedVideoFrame> footage;
    std::shared_ptr<const DepthMap> depth;
    bool showFootage = false; // paint it behind the scene instead of leaving that see-through
    bool draft = false;       // smaller shadows, fewer samples
    bool patient = true;      // waits for models that arent loaded, or leaves them out for now

    // editing view
    ViewMode mode = ViewMode::Rendered;
    struct View {
        QMatrix4x4 pose;
        QMatrix4x4 projection;
    };
    std::optional<View> view; // looks from somewhere other than the scene camera
    bool grid = false;
    QStringList highlighted;
    QColor highlight = QColor("#FF8A3D");
    QColor backdrop; // invalid leaves it transparent
};

// draws scenes off screen with a context of its own. gui thread only
namespace Renderer {
bool available(QString* why = nullptr);
QString device();
// straight alpha, top row first. null when there is no graphics context
QImage render(const RenderRequest& request);
// the same picture the way the editor wants its layers
std::shared_ptr<const DecodedVideoFrame> renderLayer(const RenderRequest& request, double timestamp);
struct Stats {
    double lastMs = 0.0;
    size_t meshBytes = 0, textureBytes = 0, targetBytes = 0;
    int triangles = 0;
};
Stats stats();
// drops everything on the card, the next frame builds it again
void release();
} // namespace Renderer

// radiance .hdr, or any picture qt reads taken as linear light. null on failure
bool loadEnvironment(const QString& path, int& width, int& height, std::vector<float>& rgb, QString* error);

} // namespace Spatial
