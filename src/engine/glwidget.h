#ifndef GLWIDGET_H
#define GLWIDGET_H

#include <QOpenGLWidget>
#include <QByteArray>
#include <QTimer>
#include "engine/colourspace.h"
#include <limits>
#include <functional>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLFramebufferObject>
#include <map>
#include <QOpenGLBuffer>
#include <QOpenGLVertexArrayObject>
#include <QElapsedTimer>
#include <QLabel>
#include <QPaintEvent>
#include <QMouseEvent>
#include <QImage>
#include <mutex>
#include <vector>
#include <cstdint>
#include "utils/profiler.h"
#include <unordered_map>
#include <array>
#include <memory>
#include <optional>
#include "engine/pluginmanager.h"
#include "engine/videoengine.h"
#include "engine/detector.h"
#include "engine/renderbackend.h"
#include "core/project.h"
#include "engine/maskgenerator.h"

enum class DetectionOverlayStyle {
    Rectangle,
    CornerBrackets,
    RoundedRectangle,
    Ellipse,
    Silhouette
};

enum class DetectionColorMode {
    ByTrack,
    ByClass,
    Fixed
};

// interpolate sparse detections without changing stored tracks
enum class DetectionTrackMotion {
    Stepped,
    Smooth,
    NearestSample
};

struct DetectionOverlayOptions {
    DetectionOverlayStyle style = DetectionOverlayStyle::CornerBrackets;
    DetectionColorMode colorMode = DetectionColorMode::ByTrack;
    bool showLabels = true;
    bool showConfidence = true;
    bool showTrackIds = false;
    bool showTrails = true;
    bool showLinks = false;
    bool showCenters = false;
    bool showEspLines = false;
    int lineWidth = 2;
    int labelPointSize = 15;
    int maxDetections = 64;
    int fillOpacity = 0;
    int trailLength = 30;
    int trailWidth = 2;
    int trailOpacity = 180;
    float linkDistance = 0.25f;
    // mask padding as a fraction of the frame, added to drawn boxes so a
    // "Match mask" guide sits on the padded effect mask
    float padX = 0.0f;
    float padY = 0.0f;
};

class GLWidget : public QOpenGLWidget, protected QOpenGLExtraFunctions {
    Q_OBJECT
public:
    enum class GuideOverlay {
        None,
        Center,
        RuleOfThirds,
        SafeAreas,
        Grid
    };

    explicit GLWidget(QWidget* parent = nullptr);
    ~GLWidget();

    void updateFrame(const DecodedVideoFrame& frame);
    void updateFrame(DecodedVideoFrame&& frame);
    void updateFrame(std::shared_ptr<const DecodedVideoFrame> frame);
    // transition parameters are bound as float uniforms by name (each
    // transition shader declares the uniforms listed in its @param lines)
    void updateTransitionFrames(const DecodedVideoFrame& frame1, const DecodedVideoFrame& frame2, double progress,
                                const std::string& transitionPluginId,
                                const std::vector<std::pair<std::string, float>>& transitionParameters = {});
    void clearFrame();
    // previews store the composited picture only. guides stay live, and
    // export still evaluates the original layers through renderPipeline
    bool renderStackPreview(QSize size, QByteArray& rgba);
    void showStackPreview(QByteArray rgba, QSize size, double sourcePts, double time);
    bool showingStackPreview() const { return !m_stackPixels.isEmpty(); }
    void invalidatePluginShaders();

    void setPlaybackTime(double time);

    // effects from index layerEffectStart on belong to the layer (track);
    // they are limited by layer masks instead of clip masks
    void setActiveEffects(const std::vector<AppliedEffect>& effects, size_t layerEffectStart = SIZE_MAX,
                          const std::string& sourceId = {});
    // the first applicable mask gates the baked frame. layer effects start at layerEffectStart
    void setDecoderEffects(const std::vector<AppliedEffect>& effects, size_t layerEffectStart = SIZE_MAX) {
        m_decoderEffects = effects;
        m_decoderLayerEffectStart = layerEffectStart;
    }
    // each layer keeps independent feedback history before compositing
    struct LayerComposite {
        ClipTransform::Sample transform;
        bool premultiplied = false;
        bool secondPremultiplied = false;
        bool sourceMayHaveAlpha = true;
        // the footage's own size, for its aspect ratio (0: fill the frame)
        int sourceWidth = 0;
        int sourceHeight = 0;
        QSizeF fittedSize(QSize canvas) const;
        bool fillsCanvas(QSize canvas) const;
    };
    struct SubjectMask {
        bool enabled = false, inverted = false;
        int width = 0, height = 0;
        float feather = 0, stroke = 0, padding = 0;
        DetectionShape shape = DetectionShape::Segmentation;
        std::vector<DetectionBox> boxes;
        bool operator==(const SubjectMask&) const = default;
    };
    struct UnderlayLayer {
        SubjectMask subjects;
        std::string key;
        std::string sourceId;
        LayerComposite composite;
        std::shared_ptr<const DecodedVideoFrame> frame;
        bool transition = false;
        DecodedVideoFrame transitionA;
        DecodedVideoFrame transitionB;
        double transitionProgress = 0.0;
        std::string transitionPlugin;
        std::vector<std::pair<std::string, float>> transitionUniforms;
        std::vector<AppliedEffect> effects;
        size_t layerEffectStart = SIZE_MAX;
        std::vector<AppliedEffect> decoderEffects;
        size_t decoderLayerEffectStart = SIZE_MAX;
        std::vector<ClipMask> clipMasks;
        double clipMaskTime = 0.0;
        std::vector<ClipMask> layerMasks;
        double layerMaskTime = 0.0;
        double effectTime = 0.0; // the effects' animation clock (clip time)
        // adjustment layer: no picture of its own; its effects (and opacity)
        // apply to everything composited below it
        bool adjustment = false;
    };
    // the layers under the top one, bottom first. the top layer is the one
    // set through updateFrame / setActiveEffects / setClipMasks
    void setUnderlays(std::vector<UnderlayLayer> layers);
    // layers above the top one (adjustment layers), bottom first
    void setOverlays(std::vector<UnderlayLayer> layers);
    size_t overlayCount() const { return m_overlays.size(); }
    void setTimelineDragActive(bool active);
    void setTopComposite(const LayerComposite& composite);
    size_t underlayCount() const { return m_underlays.size(); }
    const LayerComposite& topComposite() const { return m_topComposite; }

    void setShowOverlay(bool show);
    // an invalid resolution cap uses the widget size
    void setPreviewRenderLimit(const QSize& limit);
    void setPreviewDivisor(int divisor);
    QSize previewRenderSize() const;
    void setAsyncTextureUploads(bool enabled);
    bool asyncTextureUploads() const { return m_asyncTextureUploads; }
    void setRendererBackend(RenderBackendKind backend);
    RenderBackendKind rendererBackend() const { return m_rendererBackend; }

    void setDetections(const std::vector<DetectionBox>& boxes);
    void setShowDetections(bool show);
    bool showDetections() const { return m_showDetections; }
    void setDetectionOverlayOptions(const DetectionOverlayOptions& options);
    void setDetectionShape(DetectionShape shape);
    void setGuideOverlay(GuideOverlay guide);

    void setMaskEnabled(bool enabled);
    bool maskEnabled() const { return m_maskEnabled; }
    void setMaskInverted(bool inverted);
    bool maskInverted() const { return m_maskInverted; }
    void setMaskData(int width, int height, const std::vector<uint8_t>& maskR);
    void setMaskData(int width, int height, std::vector<uint8_t>&& maskR);
    void setClipMasks(const std::vector<ClipMask>& masks, double clipLocalTime);
    void setLayerMasks(const std::vector<ClipMask>& masks, double layerTime);
    // draw the current timeline/effect state immediately. export uses this to
    // avoid capturing a queued, stale QOpenGLWidget paint
    void renderFrameNow();
    QImage grabRenderedFrame();
    // the frame on screen at most `maxWidth` wide (top-down rgba, straight
    // alpha), for the scopes. cheap: a small blit and readback
    QImage grabScopeFrame(int maxWidth);
    // counts finished preview paints (new pictures for the scopes)
    quint64 presentedFrames() const { return m_presentedFrames; }
    bool renderExportFrame(int targetW, int targetH, std::vector<uint8_t>& outRgbaBuffer);
    // i420 requires even dimensions. on failure, fall back to renderExportFrame
    bool renderExportFrameYuv420(int targetW, int targetH, std::vector<uint8_t>& outYuv);
    // readback returns the previous frame. drain before switching paths or finishing; reset on cancel
    bool renderExportFrameYuv420Pipelined(int targetW, int targetH, std::vector<uint8_t>& outYuv, bool& hasOutput);
    bool finishExportYuv420Pipeline(std::vector<uint8_t>& outYuv, bool& hasOutput);
    void resetExportYuv420Pipeline();
    // frees the export's intermediate render targets (call when an export
    // ends; the next export starts from cleared targets)
    void releaseExportTargets();
    bool exportNeedsCpuOverlay() const { return m_showDetections && !detections.empty(); }
    // delay the loading indicator to avoid flashing on fast decodes
    void setFrameLoading(bool loading);
    bool frameLoadingShown() const;
    // matrix used by the yuv export conversions (default bt.601)
    void setExportYuvMatrix(YuvMatrix matrix) { m_exportYuvMatrix = matrix; }
    YuvMatrix exportYuvMatrix() const { return m_exportYuvMatrix; }

    void setActiveEditMask(const ClipMask* mask);
    // polygon: click corners. bezier (pen): click for corners, drag for smooth
    // points. freehand: drag a stroke. rectangle/ellipse: drag a box
    void beginMaskDrawing(MaskShapeType shape, bool freehand = false);
    void cancelMaskDrawing();
    bool isDrawingMask() const { return m_maskDrawing; }
    const ClipMask* activeEditMask() const { return m_editMask ? &*m_editMask : nullptr; }
    int selectedMaskVertex() const { return m_selectedPointIndex; }
    void setEditMaskClipTime(double localTime) {
        if (localTime == m_editMaskClipTime) return;
        m_editMaskClipTime = localTime;
        if (m_editMask || m_maskDrawing) update();
    }

signals:
    // whole-path edits: vertex/handle moves, insert, delete, corner/smooth.
    // `curved` asks the owner to store the mask as a bezier path
    void maskPathEdited(const std::vector<MaskPoint>& points, bool closed, bool curved);
    void maskTransformChanged(double posX, double posY, double scaleX, double scaleY, double rotation);
    void maskDrawn(MaskShapeType shape, double posX, double posY, double scaleX, double scaleY);
    void maskPathDrawn(const std::vector<MaskPoint>& points, MaskShapeType shape);
    // topology edits are separate so the owner can apply them to every path
    // keyframe and keep the animation interpolable
    void maskVertexInserted(int segment, float t);
    void maskVertexRemoved(int index);
    void maskConvertToPathRequested();
    void maskEditStarted();
    void maskEditHint(const QString& message);
    void maskFeatherChanged(double feather);
    // a double-click on the picture while no mask is being edited, in widget pixels
    void pictureDoubleClicked(const QPointF& position);
    // a sandboxed plugin crashed or ran out of time and won't run until the library reloads
    void sandboxPluginStopped(const QString& message);

public:

    // report the displayed source timestamp (NaN if absent) and the requested timeline time
    using PresentObserver = std::function<void(double sourceTimestamp, double timelineTime)>;
    void setPresentObserver(PresentObserver observer) { m_presentObserver = std::move(observer); }
    double displayedSourceTimestamp() const { return m_displayedSourceTimestamp; }

    double getCurrentFps() const { return currentFps; }
    double getLastRenderTimeMs() const { return m_lastRenderTimeMs; }
    double getAvgRenderTimeMs() const { return m_renderTimeHistory.average(); }
    int getLastFrameWidth() const { return lastFrameWidth; }
    int getLastFrameHeight() const { return lastFrameHeight; }

protected:
    void initializeGL() override;
    void resizeGL(int w, int h) override;
    void paintGL() override;
    void paintEvent(QPaintEvent* event) override;
    bool event(QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    double m_time = 0.0;
    bool hasNewFrame = false;
    quint64 m_presentedFrames = 0;
    QOpenGLFramebufferObject* scopeFbo = nullptr;
    // 3d textures of the .cube files used by apply lut, by path (reloaded
    // when the file changes)
    struct LutTexture {
        GLuint texture = 0;
        int size = 0;
        float domainMin[3] = {0.0f, 0.0f, 0.0f};
        float domainMax[3] = {1.0f, 1.0f, 1.0f};
        qint64 modified = 0;
        bool failed = false;
    };
    std::map<std::string, LutTexture> m_luts;
    const LutTexture* lutTexture(const std::string& path);
    bool m_timelineDrag = false;
    bool m_paintDeferred = false;
    QSize m_previewRenderLimit;
    int m_previewDivisor = 1;
    PresentObserver m_presentObserver;
    YuvMatrix m_exportYuvMatrix = YuvMatrix::Bt601;
    void setYuvExportUniforms();
    double m_displayedSourceTimestamp = std::numeric_limits<double>::quiet_NaN();
    DecodedVideoFrame currentFrame;
    std::shared_ptr<const DecodedVideoFrame> sharedCurrentFrame;
    struct SourceHistory {
        struct Smear {
            std::vector<uint8_t> prior;
            std::vector<uint8_t> current;
        };
        std::map<std::string, Smear> smears;
        std::shared_ptr<const DecodedVideoFrame> last;
        std::shared_ptr<const DecodedVideoFrame> previous;
        std::string sourceId;
        double time = 0;
    };
    std::array<SourceHistory, 2> m_sourceHistory;
    std::string m_sourceId;
    bool m_uploadedLogic = false;
    void prepareSourceEffects(const DecodedVideoFrame& frame, bool cpuLogic, bool usePreviousTexture);
    void applyTemporalLogic(std::vector<uint8_t>& pixels, const DecodedVideoFrame& frame,
                            const std::vector<uint8_t>& previous);
    const std::vector<uint8_t>& selectionRaster(uint64_t signature, int width, int height,
        const std::vector<MaskGenerator::Use>& uses, double time, double pixelScale);
    QElapsedTimer fpsTimer;
    int frameCount = 0;
    double currentFps = 0.0;
    double m_lastRenderTimeMs = 0.0;
    FrameTimeWindow<30> m_renderTimeHistory;
    bool showOverlay = true;
    QLabel* overlayLabel = nullptr;
    QLabel* loadingLabel = nullptr;
    QTimer* loadingDelayTimer = nullptr;

    std::mutex m_frameMutex;
    bool isTransitioning = false;
    DecodedVideoFrame transitionFrame1;
    DecodedVideoFrame transitionFrame2;
    double transitionProgress = 0.0;
    std::vector<std::pair<std::string, float>> transitionUniforms;
    std::string currentTransitionPlugin;

    GLuint videoTexture = 0;
    GLuint videoTexture2 = 0;
    GLuint baseTexture = 0;
    bool hasBaseTexture = false;
    std::vector<AppliedEffect> m_decoderEffects;
    size_t m_decoderLayerEffectStart = SIZE_MAX;
    GLuint maskTexture = 0;
    std::array<GLuint, 3> uploadPbos{};
    unsigned int nextUploadPbo = 0;
    bool m_asyncTextureUploads = true;
    RenderBackendKind m_rendererBackend = RenderBackendKind::OpenGLPipelined;
    int lastFrameWidth = 0;
    int lastFrameHeight = 0;
    bool lastFrameHasAlpha = false;
    int lastMaskWidth = 0;
    int lastMaskHeight = 0;
    bool hasMaskTexture = false;
    bool m_maskEnabled = false;
    bool m_maskInverted = false;
    std::vector<uint8_t> pendingMask;
    int pendingMaskW = 0;
    int pendingMaskH = 0;
    std::vector<ClipMask> m_clipMasks;
    double m_clipMaskLocalTime = 0.0;
    std::vector<ClipMask> m_layerMasks;
    double m_layerMaskTime = 0.0;
    size_t m_layerEffectStart = SIZE_MAX;
    void refreshEditMaskFrom(const std::vector<ClipMask>& masks);
    std::unordered_map<uint64_t, std::vector<uint8_t>> m_maskRasterCache;
    uint64_t m_uploadedMaskSignature = 0;

    bool m_showDetections = true;
    DetectionShape m_detectionShape = DetectionShape::Rectangle;
    DetectionOverlayOptions m_detectionOverlayOptions;
    GuideOverlay m_guideOverlay = GuideOverlay::None;
    std::vector<DetectionBox> detections;

    QOpenGLFramebufferObject* fboPing = nullptr;
    QOpenGLFramebufferObject* fboPong = nullptr;
    QOpenGLFramebufferObject* fboFeedback = nullptr;
    QOpenGLFramebufferObject* fboMask = nullptr;
    QOpenGLFramebufferObject* exportFbo = nullptr;
    // keep feedback textures separate so preview repaints cannot change export history
    struct PipelineTargets {
        QOpenGLFramebufferObject* ping = nullptr;
        QOpenGLFramebufferObject* pong = nullptr;
        QOpenGLFramebufferObject* feedback = nullptr;
        QOpenGLFramebufferObject* mask = nullptr;
        QOpenGLFramebufferObject* exportFbo = nullptr;
        QOpenGLFramebufferObject* accumA = nullptr;
        QOpenGLFramebufferObject* accumB = nullptr;
    };
    PipelineTargets parkedTargets;
    bool exportTargetsActive = false;
    void usePipelineTargets(bool forExport);
    bool readCompositeRgba(int targetW, int targetH, void* pixels);
    void paintStackPreview();
    GLuint renderedTexture = 0;
    GLuint m_stackTexture = 0;
    QSize m_stackSize;
    QSize m_stackUploaded;
    QByteArray m_stackPixels;
    bool m_stackDirty = false;

    QOpenGLShaderProgram* passthroughShader = nullptr;
    QOpenGLShaderProgram* transparencyGridShader = nullptr;
    QOpenGLShaderProgram* maskCompositeShader = nullptr;
    QOpenGLShaderProgram* alphaGuardShader = nullptr;
    QOpenGLShaderProgram* clipAlphaMaskShader = nullptr;
    QOpenGLShaderProgram* yuvExportShader = nullptr;
    QOpenGLFramebufferObject* yuvExportFbo = nullptr;
    std::array<GLuint, 2> yuvReadbackPbos{};
    size_t yuvReadbackBytes = 0;
    int yuvReadbackNext = 0;          // pbo receiving the next readback
    bool yuvReadbackPending = false;  // the other pbo holds an unread frame
    bool collectPendingYuvLocked(std::vector<uint8_t>& outYuv);
    QOpenGLShaderProgram* exportBlitShader = nullptr;
    void renderPipeline(int w, int h, bool toScreen, bool isExport);
    GLuint renderLayerChain(int w, int h);
    void presentRenderedFrame(GLuint currentTex, int w, int h, bool toScreen, bool isExport, const QElapsedTimer& renderTimer);

    // compositing state (see setUnderlays)
    struct UnderlaySlot {
        UnderlayLayer layer;
        bool hasNewFrame = true;
        DecodedVideoFrame plainFrame;
        GLuint videoTexture = 0;
        GLuint videoTexture2 = 0;
        GLuint baseTexture = 0;
        bool hasBaseTexture = false;
        int lastFrameWidth = 0;
        int lastFrameHeight = 0;
        bool lastFrameHasAlpha = false;
        std::vector<uint8_t> subjectPixels;
        std::array<SourceHistory, 2> sourceHistory;
        bool uploadedLogic = false;
        QOpenGLFramebufferObject* feedback[2] = {nullptr, nullptr}; // preview, export
        QOpenGLFramebufferObject* currentFeedback = nullptr;
    };
    std::vector<std::unique_ptr<UnderlaySlot>> m_underlays;
    std::vector<std::unique_ptr<UnderlaySlot>> m_overlays;
    void assignLayerSlots(std::vector<std::unique_ptr<UnderlaySlot>>& slotsOut, std::vector<UnderlayLayer> layers);
    void renderStackSlot(UnderlaySlot& slot, int w, int h, bool forExport,
                         QOpenGLFramebufferObject*& readAccum, QOpenGLFramebufferObject*& writeAccum);
    std::vector<std::unique_ptr<UnderlaySlot>> m_retiredUnderlays; // gl objects freed with the context current
    LayerComposite m_topComposite;
    QOpenGLShaderProgram* layerCompositeShader = nullptr;
    QOpenGLFramebufferObject* fboAccumA = nullptr;
    QOpenGLFramebufferObject* fboAccumB = nullptr;
    bool topLayerPassesThrough(int w, int h) const;
    GLuint renderCompositeStack(int w, int h, bool forExport);
    void compositeLayer(GLuint layerTexture, const LayerComposite& composite, int w, int h, int sourceWidth,
                        int sourceHeight, QOpenGLFramebufferObject*& readAccum, QOpenGLFramebufferObject*& writeAccum);
    void prepareUnderlayGL(UnderlaySlot& slot, int w, int h, bool forExport);
    void swapUnderlayState(UnderlaySlot& slot);
    void releaseUnderlayGL(UnderlaySlot& slot);
    void releaseRetiredUnderlays();
    void uploadMaskPixels(const std::vector<uint8_t>& pixels, int width, int height, bool flipVertical = false);
    void drawDetectionExportOverlay(QPainter& painter, int targetW, int targetH) const;

    std::optional<ClipMask> m_editMask;
    double m_editMaskClipTime = 0.0;
    int m_hoveredPointIndex = -1;
    int m_selectedPointIndex = -1;
    int m_draggedPointIndex = -1;
    int m_draggedHandlePointIndex = -1;
    bool m_draggingIncomingHandle = false;
    bool m_draggingMaskCenter = false;
    bool m_draggingMaskRotate = false;
    bool m_draggingMaskScale = false;
    bool m_maskDrawing = false;
    bool m_maskDrawInProgress = false;
    bool m_maskFreehand = false;
    MaskShapeType m_maskDrawingShape = MaskShapeType::Rectangle;
    QPointF m_maskDrawStart;
    QPointF m_maskDrawCurrent;
    std::vector<MaskPoint> m_maskDrawPath;
    std::vector<MaskPoint> m_editPoints; // evaluated path being edited
    QPointF m_dragStartPos;
    double m_dragStartPosX = 0.5;
    double m_dragStartPosY = 0.5;
    double m_dragStartScaleX = 1.0;
    double m_dragStartScaleY = 1.0;
    double m_dragStartRotation = 0.0;
    QPointF m_dragScaleAnchor;      // mask-local corner grabbed by the scale handle
    bool m_draggingFeather = false;
    double m_featherDragTop = 0.0;  // view y of the outline top when feather drag began
    void finishMaskPath();
    void renderMaskDirectOverlay(QPainter& painter);
    void renderSiblingMaskOutlines(QPainter& painter);
    void renderMaskDrawingPreview(QPainter& painter);
    void resetMaskDragState();
    MaskGenerator::Sample editMaskSample() const;
    QSize maskRasterSize(int targetW, int targetH) const;
    // maps mask-local pixels (MaskGenerator::localPath space) to widget pixels
    QTransform maskLocalToView(const MaskGenerator::Sample& sample) const;
    QPointF viewToMaskRaster(const QPointF& viewPoint) const;
    QPointF vertexToView(const MaskGenerator::Sample& sample, float x, float y) const;
    bool viewToVertex(const MaskGenerator::Sample& sample, const QPointF& viewPoint, float& x, float& y) const;

    std::vector<AppliedEffect> activeEffects;

    QOpenGLBuffer quadVbo;
    QOpenGLVertexArrayObject quadVao;
    void initShaders();
    void allocateFBOs(int w, int h);
    void renderQuad();
    QObject pluginPrograms{this};
    void compileCustomPluginShader(ShaderPlugin& plugin);
    GLuint runSandboxEffect(const AppliedEffect& effect, const ShaderPlugin& plugin, GLuint sourceTex,
                            QOpenGLFramebufferObject* target, int w, int h);
    std::vector<uint8_t> m_sandboxPixels;
    void uploadPrimaryVideoTexture(const DecodedVideoFrame& frame, const uint8_t* processed = nullptr);
    GLint uniformLocation(GLuint program, const char* name);
    std::unordered_map<GLuint, std::unordered_map<std::string, GLint>> uniformLocations;
};

#endif
