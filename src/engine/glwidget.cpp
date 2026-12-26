#include "glwidget.h"
#include "core/parallel.h"
#include "engine/builtineffects.h"
#include "engine/cpueffects.h"
#include "engine/sandboxplugins.h"
#include <QRegularExpression>
#include "engine/lut.h"
#include <QFileInfo>
#include <QVector2D>
#include "core/effectmasks.h"
#include "core/labels.h"
#include <QOpenGLFramebufferObjectFormat>
#include <QApplication>
#include <QCursor>
#include <QPainter>
#include <QPaintEvent>
#include <QPainterPath>
#include <QPainterPathStroker>
#include <QKeyEvent>
#include <QStringList>
#include <cmath>
#include <algorithm>
#include <numbers>
#include <QDebug>
#include <QFile>
#include <QIODevice>
#include <cstring>
#include "engine/audioengine.h"

#include "engine/shaders.h"
#include "engine/maskgenerator.h"

GLWidget::GLWidget(QWidget* parent) : QOpenGLWidget(parent) {
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setStyleSheet("background: transparent;");
    setFocusPolicy(Qt::StrongFocus);

    QSurfaceFormat format;
    format.setVersion(3, 3);
    format.setProfile(QSurfaceFormat::NoProfile);
    format.setAlphaBufferSize(8);
    format.setSwapBehavior(QSurfaceFormat::DoubleBuffer);
    setFormat(format);
    fpsTimer.start();
    setAutoFillBackground(false);
    setMouseTracking(true);
    overlayLabel = new QLabel(this);
    overlayLabel->setStyleSheet(
        "QLabel {"
        "  color: #FFB8D2;"
        "  background-color: rgba(8, 8, 10, 220);"
        "  border: 1px solid #80324F;"
        "  font-family: 'JetBrains Mono', Consolas, monospace;"
        "  font-size: 11px;"
        "  font-weight: bold;"
        "  padding: 4px 8px;"
        "  border-radius: 4px;"
        "}"
    );
    overlayLabel->move(8, 8);
    overlayLabel->setText("FPS: --\nRes: --");
    overlayLabel->adjustSize();
    overlayLabel->show();

    loadingLabel = new QLabel(QStringLiteral("Loading frame\u2026"), this);
    loadingLabel->setStyleSheet(overlayLabel->styleSheet());
    loadingLabel->adjustSize();
    loadingLabel->hide();
    loadingDelayTimer = new QTimer(this);
    loadingDelayTimer->setSingleShot(true);
    loadingDelayTimer->setInterval(150);
    connect(loadingDelayTimer, &QTimer::timeout, this, [this] {
        loadingLabel->move(8, std::max(8, height() - loadingLabel->height() - 8));
        loadingLabel->show();
        loadingLabel->raise();
    });
}

void GLWidget::setFrameLoading(bool loading) {
    if (loading) {
        if (!loadingLabel->isVisible() && !loadingDelayTimer->isActive()) loadingDelayTimer->start();
    } else {
        loadingDelayTimer->stop();
        loadingLabel->hide();
    }
}

bool GLWidget::frameLoadingShown() const {
    return loadingLabel && loadingLabel->isVisible();
}

GLWidget::~GLWidget() {
    const bool hasContext = context() && context()->isValid();
    if (hasContext) makeCurrent();
    const bool current = hasContext && QOpenGLContext::currentContext() == context();
    if (current) {
        if (m_stackTexture) glDeleteTextures(1, &m_stackTexture);
    if (videoTexture) glDeleteTextures(1, &videoTexture);
        if (videoTexture2) glDeleteTextures(1, &videoTexture2);
        if (baseTexture) glDeleteTextures(1, &baseTexture);
        if (maskTexture) glDeleteTextures(1, &maskTexture);
        for (auto* slotList : {&m_underlays, &m_overlays, &m_retiredUnderlays}) {
            for (auto& slot : *slotList) releaseUnderlayGL(*slot);
        }
        glDeleteBuffers(static_cast<GLsizei>(uploadPbos.size()), uploadPbos.data());
        for (auto& [path, lut] : m_luts) {
            if (lut.texture) glDeleteTextures(1, &lut.texture);
        }
        if (yuvReadbackPbos[0]) glDeleteBuffers(static_cast<GLsizei>(yuvReadbackPbos.size()), yuvReadbackPbos.data());
        quadVao.destroy();
        quadVbo.destroy();
    }
    delete passthroughShader;
    delete transparencyGridShader;
    delete maskCompositeShader;
    delete alphaGuardShader;
    delete clipAlphaMaskShader;
    delete yuvExportShader;
    delete yuvExportFbo;
    delete exportBlitShader;
    delete fboPing;
    delete fboPong;
    delete fboFeedback;
    delete fboMask;
    delete exportFbo;
    delete scopeFbo;
    delete parkedTargets.ping;
    delete parkedTargets.pong;
    delete parkedTargets.feedback;
    delete parkedTargets.mask;
    delete parkedTargets.exportFbo;
    delete fboAccumA;
    delete fboAccumB;
    delete parkedTargets.accumA;
    delete parkedTargets.accumB;
    if (current) doneCurrent();
}

void GLWidget::invalidatePluginShaders() {
    // the library can replace its metadata before the next paint. gl objects
    // belong to this context, not to those temporary records
    const bool bind = isValid() && QOpenGLContext::currentContext() != context();
    if (bind) makeCurrent();
    const auto programs = pluginPrograms.children();
    qDeleteAll(programs);
    if (bind) doneCurrent();
    uniformLocations.clear();
    for (auto& plugin : PluginManager::instance().getPlugins()) {
        plugin.compileAttempted = false;
        plugin.isCompiled = false;
        plugin.shaderProgram = 0;
    }
}

void GLWidget::initializeGL() {
    initializeOpenGLFunctions();
    m_stackTexture = 0;

    // program IDs are invalid after qt recreates the gl context
    for (auto* shader : findChildren<QOpenGLShaderProgram*>(Qt::FindDirectChildrenOnly)) {
        delete shader;
    }
    passthroughShader = nullptr;
    transparencyGridShader = nullptr;
    maskCompositeShader = nullptr;
    alphaGuardShader = nullptr;
    clipAlphaMaskShader = nullptr;
    yuvExportShader = nullptr;
    exportBlitShader = nullptr;
    layerCompositeShader = nullptr;
    invalidatePluginShaders();

    glClearColor(0.04f, 0.04f, 0.06f, 0.0f);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    initShaders();

    static GLfloat vertices[] = {
        -1.0f, -1.0f,
         1.0f, -1.0f,
        -1.0f,  1.0f,
         1.0f,  1.0f
    };
    quadVbo.create();
    quadVbo.bind();
    quadVbo.allocate(vertices, sizeof(vertices));

    quadVao.create();
    quadVao.bind();
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    quadVao.release();

    quadVbo.release();

    glGenTextures(1, &videoTexture);
    glBindTexture(GL_TEXTURE_2D, videoTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenTextures(1, &baseTexture);
    glBindTexture(GL_TEXTURE_2D, baseTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenTextures(1, &videoTexture2);
    glBindTexture(GL_TEXTURE_2D, videoTexture2);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    unsigned char blackPixel[4] = { 0, 0, 0, 255 };
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, blackPixel);
    glBindTexture(GL_TEXTURE_2D, videoTexture2);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, blackPixel);

    glGenTextures(1, &maskTexture);
    glBindTexture(GL_TEXTURE_2D, maskTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    unsigned char whitePixel = 255;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, 1, 1, 0, GL_RED, GL_UNSIGNED_BYTE, &whitePixel);
    hasMaskTexture = false;

    // overlap texture uploads with cpu frame preparation
    glGenBuffers(static_cast<GLsizei>(uploadPbos.size()), uploadPbos.data());
}

void GLWidget::initShaders() {
    passthroughShader = new QOpenGLShaderProgram(this);
    passthroughShader->addCacheableShaderFromSourceCode(QOpenGLShader::Vertex, vertexShaderSource);
    passthroughShader->addCacheableShaderFromSourceCode(QOpenGLShader::Fragment, passthroughShaderSource);
    if (!passthroughShader->link()) {
        qWarning() << "Failed to link passthrough shader:" << passthroughShader->log();
    }

    transparencyGridShader = new QOpenGLShaderProgram(this);
    transparencyGridShader->addCacheableShaderFromSourceCode(QOpenGLShader::Vertex, vertexShaderSource);
    transparencyGridShader->addCacheableShaderFromSourceCode(QOpenGLShader::Fragment, transparencyGridShaderSource);
    if (!transparencyGridShader->link()) {
        qWarning() << "Failed to link transparency grid shader:" << transparencyGridShader->log();
    }

    maskCompositeShader = new QOpenGLShaderProgram(this);
    maskCompositeShader->addCacheableShaderFromSourceCode(QOpenGLShader::Vertex, vertexShaderSource);
    maskCompositeShader->addCacheableShaderFromSourceCode(QOpenGLShader::Fragment, maskCompositeShaderSource);
    if (!maskCompositeShader->link()) {
        qWarning() << "Failed to link mask composite shader:" << maskCompositeShader->log();
    }

    alphaGuardShader = new QOpenGLShaderProgram(this);
    alphaGuardShader->addCacheableShaderFromSourceCode(QOpenGLShader::Vertex, vertexShaderSource);
    alphaGuardShader->addCacheableShaderFromSourceCode(QOpenGLShader::Fragment, alphaGuardShaderSource);
    if (!alphaGuardShader->link()) {
        qWarning() << "Failed to link alpha guard shader:" << alphaGuardShader->log();
    }

    clipAlphaMaskShader = new QOpenGLShaderProgram(this);
    clipAlphaMaskShader->addCacheableShaderFromSourceCode(QOpenGLShader::Vertex, vertexShaderSource);
    clipAlphaMaskShader->addCacheableShaderFromSourceCode(QOpenGLShader::Fragment, clipAlphaMaskShaderSource);
    if (!clipAlphaMaskShader->link()) {
        qWarning() << "Failed to link clip alpha mask shader:" << clipAlphaMaskShader->log();
    }

    yuvExportShader = new QOpenGLShaderProgram(this);
    yuvExportShader->addCacheableShaderFromSourceCode(QOpenGLShader::Vertex, vertexShaderSource);
    yuvExportShader->addCacheableShaderFromSourceCode(QOpenGLShader::Fragment, yuvExportShaderSource);
    if (!yuvExportShader->link()) {
        qWarning() << "Failed to link YUV export shader:" << yuvExportShader->log();
    }

    exportBlitShader = new QOpenGLShaderProgram(this);
    exportBlitShader->addCacheableShaderFromSourceCode(QOpenGLShader::Vertex, exportVertexShaderSource);
    exportBlitShader->addCacheableShaderFromSourceCode(QOpenGLShader::Fragment, passthroughShaderSource);
    if (!exportBlitShader->link()) {
        qWarning() << "Failed to link export blit shader:" << exportBlitShader->log();
    }

    layerCompositeShader = new QOpenGLShaderProgram(this);
    layerCompositeShader->addCacheableShaderFromSourceCode(QOpenGLShader::Vertex, vertexShaderSource);
    layerCompositeShader->addCacheableShaderFromSourceCode(QOpenGLShader::Fragment, layerCompositeShaderSource);
    if (!layerCompositeShader->link()) {
        qWarning() << "Failed to link layer composite shader:" << layerCompositeShader->log();
    }

}

void GLWidget::usePipelineTargets(bool forExport) {
    if (forExport == exportTargetsActive) return;
    std::swap(fboPing, parkedTargets.ping);
    std::swap(fboPong, parkedTargets.pong);
    std::swap(fboFeedback, parkedTargets.feedback);
    std::swap(fboMask, parkedTargets.mask);
    std::swap(exportFbo, parkedTargets.exportFbo);
    std::swap(fboAccumA, parkedTargets.accumA);
    std::swap(fboAccumB, parkedTargets.accumB);
    exportTargetsActive = forExport;
}

void GLWidget::releaseExportTargets() {
    if (!context()) return;
    makeCurrent();
    if (exportTargetsActive) renderedTexture = 0;
    usePipelineTargets(false);
    delete parkedTargets.ping;
    delete parkedTargets.pong;
    delete parkedTargets.feedback;
    delete parkedTargets.mask;
    delete parkedTargets.exportFbo;
    delete parkedTargets.accumA;
    delete parkedTargets.accumB;
    parkedTargets = PipelineTargets{};
    m_sourceHistory[1] = {};
    // underlays keep a feedback history per target set; the export's goes
    for (auto* slotList : {&m_underlays, &m_overlays, &m_retiredUnderlays}) {
        for (auto& slot : *slotList) {
            slot->sourceHistory[1] = {};
            delete slot->feedback[1];
            slot->feedback[1] = nullptr;
        }
    }
    doneCurrent();
}

void GLWidget::allocateFBOs(int w, int h) {
    if (w <= 0 || h <= 0) return;

    if (fboPing && fboPing->width() == w && fboPing->height() == h) {
        return;
    }

    delete fboPing;
    delete fboPong;
    delete fboFeedback;
    delete fboMask;
    delete exportFbo;
    // created on demand by the compositor at the new size
    delete fboAccumA;
    delete fboAccumB;
    fboAccumA = nullptr;
    fboAccumB = nullptr;

    QOpenGLFramebufferObjectFormat format;
    format.setAttachment(QOpenGLFramebufferObject::NoAttachment);
    format.setInternalTextureFormat(GL_RGBA);

    fboPing = new QOpenGLFramebufferObject(w, h, format);
    fboPong = new QOpenGLFramebufferObject(w, h, format);
    fboFeedback = new QOpenGLFramebufferObject(w, h, format);
    fboMask = new QOpenGLFramebufferObject(w, h, format);
    exportFbo = new QOpenGLFramebufferObject(w, h, format);

    for (QOpenGLFramebufferObject* fbo : { fboPing, fboPong, fboFeedback, fboMask, exportFbo }) {
        if (!fbo) continue;
        fbo->bind();
        glViewport(0, 0, w, h);
        glDisable(GL_BLEND);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        fbo->release();
    }
}

QImage GLWidget::grabRenderedFrame() {
    if (!renderedTexture || width() <= 0 || height() <= 0) {
        return {};
    }

    makeCurrent();
    usePipelineTargets(false); // a preview-side grab: never resize the export's targets
    if (!exportFbo || exportFbo->width() != width() || exportFbo->height() != height()) {
        delete exportFbo;
        QOpenGLFramebufferObjectFormat format;
        format.setAttachment(QOpenGLFramebufferObject::NoAttachment);
        format.setInternalTextureFormat(GL_RGBA);
        exportFbo = new QOpenGLFramebufferObject(width(), height(), format);
    }

    exportFbo->bind();
    glViewport(0, 0, width(), height());
    glDisable(GL_BLEND);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    passthroughShader->bind();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, renderedTexture);
    passthroughShader->setUniformValue("videoTexture", 0);
    renderQuad();
    passthroughShader->release();

    QImage image(width(), height(), QImage::Format_RGBA8888);
    glReadPixels(0, 0, width(), height(), GL_RGBA, GL_UNSIGNED_BYTE, image.bits());
    exportFbo->release();
    doneCurrent();
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    return image.flipped(Qt::Vertical);
#else
    return image.mirrored(false, true);
#endif
}

const GLWidget::LutTexture* GLWidget::lutTexture(const std::string& path) {
    const QFileInfo info(QString::fromStdString(path));
    const qint64 modified = info.exists() ? info.lastModified().toMSecsSinceEpoch() : -1;
    auto found = m_luts.find(path);
    if (found != m_luts.end() && found->second.modified == modified) return found->second.failed ? nullptr : &found->second;
    if (found != m_luts.end() && found->second.texture) glDeleteTextures(1, &found->second.texture);
    LutTexture entry;
    entry.modified = modified;
    Lut::Cube cube;
    QString error;
    if (modified < 0 || !Lut::loadCube(info.absoluteFilePath(), cube, &error)) {
        qWarning().noquote() << "[LUT] Not applied:" << QString::fromStdString(path) << (modified < 0 ? QString("missing") : error);
        entry.failed = true;
        m_luts[path] = entry;
        return nullptr;
    }
    glGenTextures(1, &entry.texture);
    glBindTexture(GL_TEXTURE_3D, entry.texture);
    // plain client memory, tightly packed (preview uploads may leave a pbo bound)
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGB16F, cube.size, cube.size, cube.size, 0, GL_RGB, GL_FLOAT, cube.rgb.data());
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glBindTexture(GL_TEXTURE_3D, 0);
    entry.size = cube.size;
    std::copy(cube.domainMin, cube.domainMin + 3, entry.domainMin);
    std::copy(cube.domainMax, cube.domainMax + 3, entry.domainMax);
    m_luts[path] = entry;
    return &m_luts[path];
}

QImage GLWidget::grabScopeFrame(int maxWidth) {
    if (!renderedTexture || !passthroughShader || width() <= 0 || height() <= 0) return {};
    // a small copy of the frame on screen: the scopes need statistics, not
    // detail, and a tiny readback never stalls the preview
    const QSize source = previewRenderSize();
    const int w = std::clamp(maxWidth, 16, std::max(16, source.width()));
    const int h = std::max(9, static_cast<int>(std::lround(static_cast<double>(w) * source.height() / std::max(1, source.width()))));
    makeCurrent();
    if (!scopeFbo || scopeFbo->width() != w || scopeFbo->height() != h) {
        delete scopeFbo;
        QOpenGLFramebufferObjectFormat format;
        format.setAttachment(QOpenGLFramebufferObject::NoAttachment);
        format.setInternalTextureFormat(GL_RGBA);
        scopeFbo = new QOpenGLFramebufferObject(w, h, format);
    }
    scopeFbo->bind();
    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    passthroughShader->bind();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, renderedTexture);
    passthroughShader->setUniformValue("videoTexture", 0);
    renderQuad();
    passthroughShader->release();
    QImage image(w, h, QImage::Format_RGBA8888);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, image.bits());
    scopeFbo->release();
    doneCurrent();
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    return image.flipped(Qt::Vertical);
#else
    return image.mirrored(false, true);
#endif
}

void GLWidget::renderFrameNow() {
    if (!context() || !passthroughShader || !passthroughShader->isLinked()) return;
    makeCurrent();
    paintGL();
    doneCurrent();
}

bool GLWidget::readCompositeRgba(int targetW, int targetH, void* pixels) {
    makeCurrent();
    renderPipeline(targetW, targetH, false, false);

    if (!exportFbo || !exportFbo->isValid() || !renderedTexture) {
        doneCurrent();
        return false;
    }

    if (!exportFbo->bind()) {
        doneCurrent();
        return false;
    }
    glViewport(0, 0, targetW, targetH);
    glDisable(GL_BLEND);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    passthroughShader->bind();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, renderedTexture);
    passthroughShader->setUniformValue("videoTexture", 0);
    renderQuad();
    passthroughShader->release();
    glReadPixels(0, 0, targetW, targetH, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    exportFbo->release();
    doneCurrent();
    return true;
}

bool GLWidget::renderStackPreview(QSize size, QByteArray& rgba) {
    if (!context() || !passthroughShader || !passthroughShader->isLinked() || size.isEmpty()) return false;
    rgba.resize(qsizetype(size.width()) * size.height() * 4);
    return readCompositeRgba(size.width(), size.height(), rgba.data());
}

void GLWidget::showStackPreview(QByteArray rgba, QSize size, double sourcePts, double time) {
    m_stackPixels = std::move(rgba);
    m_stackSize = size;
    m_stackDirty = true;
    m_displayedSourceTimestamp = sourcePts;
    m_time = time;
    update();
}

bool GLWidget::renderExportFrame(int targetW, int targetH, std::vector<uint8_t>& outRgbaBuffer) {
    if (!context() || !passthroughShader || !passthroughShader->isLinked() || targetW <= 0 || targetH <= 0) {
        return false;
    }
    const size_t totalBytes = static_cast<size_t>(targetW) * static_cast<size_t>(targetH) * 4;
    if (outRgbaBuffer.size() != totalBytes) {
        outRgbaBuffer.resize(totalBytes);
    }

    if (!readCompositeRgba(targetW, targetH, outRgbaBuffer.data())) return false;

    // flip the bottom-up gl readback once for FFmpeg
    const size_t rowBytes = static_cast<size_t>(targetW) * 4;
    std::vector<uint8_t> rowBuffer(rowBytes);
    for (int y = 0; y < targetH / 2; ++y) {
        uint8_t* top = outRgbaBuffer.data() + static_cast<size_t>(y) * rowBytes;
        uint8_t* bottom = outRgbaBuffer.data() + static_cast<size_t>(targetH - 1 - y) * rowBytes;
        std::memcpy(rowBuffer.data(), top, rowBytes);
        std::memcpy(top, bottom, rowBytes);
        std::memcpy(bottom, rowBuffer.data(), rowBytes);
    }

    if (m_showDetections && !detections.empty()) {
        QImage image(outRgbaBuffer.data(), targetW, targetH, static_cast<int>(rowBytes), QImage::Format_RGBA8888);
        QPainter painter(&image);
        drawDetectionExportOverlay(painter, targetW, targetH);
        painter.end();
    }
    return true;
}

bool GLWidget::renderExportFrameYuv420(int targetW, int targetH, std::vector<uint8_t>& outYuv) {
    if (!context() || !passthroughShader || !passthroughShader->isLinked() || !yuvExportShader ||
        !yuvExportShader->isLinked() || targetW <= 0 || targetH <= 0 || (targetW % 2) || (targetH % 2) ||
        exportNeedsCpuOverlay()) {
        return false;
    }
    const int outH = targetH * 3 / 2;
    outYuv.resize(static_cast<size_t>(targetW) * static_cast<size_t>(outH));

    makeCurrent();
    renderPipeline(targetW, targetH, false, false);
    if (!renderedTexture) {
        doneCurrent();
        return false;
    }
    if (!yuvExportFbo || yuvExportFbo->width() != targetW || yuvExportFbo->height() != outH) {
        delete yuvExportFbo;
        QOpenGLFramebufferObjectFormat format;
        format.setAttachment(QOpenGLFramebufferObject::NoAttachment);
        format.setInternalTextureFormat(GL_R8);
        yuvExportFbo = new QOpenGLFramebufferObject(targetW, outH, format);
    }
    yuvExportFbo->bind();
    glViewport(0, 0, targetW, outH);
    glDisable(GL_BLEND);
    yuvExportShader->bind();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, renderedTexture);
    yuvExportShader->setUniformValue("sourceTexture", 0);
    glUniform2i(uniformLocation(yuvExportShader->programId(), "frameSize"), targetW, targetH);
    glUniform1i(uniformLocation(yuvExportShader->programId(), "flattenAlpha"), 1);
    setYuvExportUniforms();
    renderQuad();
    yuvExportShader->release();
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, targetW, outH, GL_RED, GL_UNSIGNED_BYTE, outYuv.data());
    yuvExportFbo->release();
    doneCurrent();
    return true;
}

void GLWidget::setYuvExportUniforms() {
    const YuvCoefficients k = yuvCoefficients(m_exportYuvMatrix);
    const GLuint program = yuvExportShader->programId();
    glUniform3f(uniformLocation(program, "yCoef"), k.y[0], k.y[1], k.y[2]);
    glUniform3f(uniformLocation(program, "uCoef"), k.u[0], k.u[1], k.u[2]);
    glUniform3f(uniformLocation(program, "vCoef"), k.v[0], k.v[1], k.v[2]);
}

bool GLWidget::collectPendingYuvLocked(std::vector<uint8_t>& outYuv) {
    // requires the context to be current. maps the pbo filled by the previous
    // call; the driver waits only if that copy has not finished yet
    const GLuint pbo = yuvReadbackPbos[static_cast<size_t>(1 - yuvReadbackNext)];
    glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
    const void* mapped = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0,
        static_cast<GLsizeiptr>(yuvReadbackBytes), GL_MAP_READ_BIT);
    bool ok = false;
    if (mapped) {
        outYuv.resize(yuvReadbackBytes);
        std::memcpy(outYuv.data(), mapped, yuvReadbackBytes);
        ok = glUnmapBuffer(GL_PIXEL_PACK_BUFFER) == GL_TRUE;
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    yuvReadbackPending = false;
    return ok;
}

bool GLWidget::renderExportFrameYuv420Pipelined(int targetW, int targetH, std::vector<uint8_t>& outYuv, bool& hasOutput) {
    hasOutput = false;
    if (!context() || !passthroughShader || !passthroughShader->isLinked() || !yuvExportShader ||
        !yuvExportShader->isLinked() || targetW <= 0 || targetH <= 0 || (targetW % 2) || (targetH % 2) ||
        exportNeedsCpuOverlay()) {
        return false;
    }
    const int outH = targetH * 3 / 2;
    const size_t bytes = static_cast<size_t>(targetW) * static_cast<size_t>(outH);

    makeCurrent();
    if (yuvReadbackPending && yuvReadbackBytes != bytes) {
        // size changed mid-pipeline: the caller must finish first
        doneCurrent();
        return false;
    }
    if (!yuvReadbackPbos[0]) glGenBuffers(static_cast<GLsizei>(yuvReadbackPbos.size()), yuvReadbackPbos.data());
    if (yuvReadbackBytes != bytes) {
        for (GLuint pbo : yuvReadbackPbos) {
            glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
            glBufferData(GL_PIXEL_PACK_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_STREAM_READ);
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        yuvReadbackBytes = bytes;
        yuvReadbackNext = 0;
        yuvReadbackPending = false;
    }

    renderPipeline(targetW, targetH, false, false);
    if (!renderedTexture) {
        doneCurrent();
        return false;
    }
    if (!yuvExportFbo || yuvExportFbo->width() != targetW || yuvExportFbo->height() != outH) {
        delete yuvExportFbo;
        QOpenGLFramebufferObjectFormat format;
        format.setAttachment(QOpenGLFramebufferObject::NoAttachment);
        format.setInternalTextureFormat(GL_R8);
        yuvExportFbo = new QOpenGLFramebufferObject(targetW, outH, format);
    }
    yuvExportFbo->bind();
    glViewport(0, 0, targetW, outH);
    glDisable(GL_BLEND);
    yuvExportShader->bind();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, renderedTexture);
    yuvExportShader->setUniformValue("sourceTexture", 0);
    glUniform2i(uniformLocation(yuvExportShader->programId(), "frameSize"), targetW, targetH);
    glUniform1i(uniformLocation(yuvExportShader->programId(), "flattenAlpha"), 1);
    setYuvExportUniforms();
    renderQuad();
    yuvExportShader->release();

    // start this frame's copy into a pbo; glReadPixels returns immediately
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, yuvReadbackPbos[static_cast<size_t>(yuvReadbackNext)]);
    glReadPixels(0, 0, targetW, outH, GL_RED, GL_UNSIGNED_BYTE, nullptr);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    yuvExportFbo->release();

    bool ok = true;
    if (yuvReadbackPending) {
        // the other pbo holds the previous frame; collect it while this
        // frame's copy proceeds on the gpu
        ok = collectPendingYuvLocked(outYuv);
        hasOutput = ok;
    }
    yuvReadbackPending = true;
    yuvReadbackNext = 1 - yuvReadbackNext;
    doneCurrent();
    return ok;
}

bool GLWidget::finishExportYuv420Pipeline(std::vector<uint8_t>& outYuv, bool& hasOutput) {
    hasOutput = false;
    if (!yuvReadbackPending) return true;
    if (!context()) return false;
    makeCurrent();
    // the newest frame is in the pbo before yuvReadbackNext, which is the
    // one collectPendingYuvLocked() reads
    const bool ok = collectPendingYuvLocked(outYuv);
    doneCurrent();
    hasOutput = ok;
    return ok;
}

void GLWidget::resetExportYuv420Pipeline() {
    yuvReadbackPending = false;
    yuvReadbackNext = 0;
}

void GLWidget::resizeGL(int w, int h) {
    // the pipeline targets are sized by renderPipeline (preview render size,
    // or the export's size while an export owns them)
    glViewport(0, 0, w, h);
}

void GLWidget::setPreviewRenderLimit(const QSize& limit) {
    if (m_previewRenderLimit == limit) return;
    m_previewRenderLimit = limit;
    update();
}

void GLWidget::setPreviewDivisor(int divisor) {
    const int value = std::clamp(divisor, 1, 4);
    if (m_previewDivisor == value) return;
    m_previewDivisor = value;
    update();
}

QSize GLWidget::previewRenderSize() const {
    int w = std::max(1, width());
    int h = std::max(1, height());
    if (m_previewRenderLimit.isValid() && !m_previewRenderLimit.isEmpty() &&
        (w > m_previewRenderLimit.width() || h > m_previewRenderLimit.height())) {
        const double scale = std::min(static_cast<double>(m_previewRenderLimit.width()) / w,
                                      static_cast<double>(m_previewRenderLimit.height()) / h);
        w = std::max(1, static_cast<int>(std::lround(w * scale)));
        h = std::max(1, static_cast<int>(std::lround(h * scale)));
    }
    return {std::max(1, w / m_previewDivisor), std::max(1, h / m_previewDivisor)};
}

void GLWidget::updateFrame(const DecodedVideoFrame& frame) {
    std::lock_guard<std::mutex> lock(m_frameMutex);
    m_stackPixels.clear();
    sharedCurrentFrame.reset();
    currentFrame = frame;
    hasNewFrame = true;
    isTransitioning = false;
    update();
}

void GLWidget::updateFrame(DecodedVideoFrame&& frame) {
    std::lock_guard<std::mutex> lock(m_frameMutex);
    m_stackPixels.clear();
    sharedCurrentFrame.reset();
    currentFrame = std::move(frame);
    hasNewFrame = true;
    isTransitioning = false;
    update();
}

void GLWidget::updateFrame(std::shared_ptr<const DecodedVideoFrame> frame) {
    if (!frame) return;
    std::lock_guard<std::mutex> lock(m_frameMutex);
    m_stackPixels.clear();
    if (sharedCurrentFrame == frame && !isTransitioning) {
        m_displayedSourceTimestamp = frame->timestamp;
        // same decoded frame: effects still animate, but the texture is current
        update();
        return;
    }
    sharedCurrentFrame = std::move(frame);
    currentFrame = {};
    hasNewFrame = true;
    isTransitioning = false;
    update();
}

void GLWidget::updateTransitionFrames(const DecodedVideoFrame& f1, const DecodedVideoFrame& f2, double progress, const std::string& pluginId,
                                      const std::vector<std::pair<std::string, float>>& parameters) {
    std::lock_guard<std::mutex> lock(m_frameMutex);
    m_stackPixels.clear();
    sharedCurrentFrame.reset();
    transitionFrame1 = f1;
    transitionFrame2 = f2;
    transitionProgress = progress;
    transitionUniforms = parameters;
    currentTransitionPlugin = pluginId;
    isTransitioning = true;
    hasNewFrame = true;
    update();
}

void GLWidget::clearFrame() {
    std::lock_guard<std::mutex> lock(m_frameMutex);
    m_stackPixels.clear();
    if (!sharedCurrentFrame && !isTransitioning && std::isnan(currentFrame.timestamp)) {
        update();
        return;
    }
    isTransitioning = false;
    transitionFrame1 = {};
    transitionFrame2 = {};
    currentTransitionPlugin.clear();
    transitionUniforms.clear();
    sharedCurrentFrame.reset();
    currentFrame = {};
    currentFrame.width = lastFrameWidth > 0 ? lastFrameWidth : 1280;
    currentFrame.height = lastFrameHeight > 0 ? lastFrameHeight : 720;
    currentFrame.rgbData.resize(size_t(currentFrame.width) * currentFrame.height * 3);
    currentFrame.timestamp = std::numeric_limits<double>::quiet_NaN();
    hasNewFrame = true;
    update();
}

void GLWidget::setPlaybackTime(double time) {
    m_time = time;
}

void GLWidget::setActiveEffects(const std::vector<AppliedEffect>& effects, size_t layerEffectStart,
                                const std::string& sourceId) {
    m_sourceId = sourceId;
    activeEffects = effects;
    m_layerEffectStart = layerEffectStart;
}

void GLWidget::setShowOverlay(bool show) {
    showOverlay = show;
    if (overlayLabel) overlayLabel->setVisible(show);
}

void GLWidget::setAsyncTextureUploads(bool enabled) {
    m_asyncTextureUploads = enabled;
}

void GLWidget::setRendererBackend(RenderBackendKind backend) {
    m_rendererBackend = backend;
    m_asyncTextureUploads = renderBackendUsesPbo(backend);
    update();
}

static std::vector<uint8_t> packStraightRgba(const DecodedVideoFrame& frame, const uint8_t* rgb, bool premultiplied) {
    std::vector<uint8_t> rgba(frame.alphaData.size() * 4);
    for (size_t i = 0; i < frame.alphaData.size(); ++i) {
        const int alpha = frame.alphaData[i];
        for (size_t channel = 0; channel < 3; ++channel) {
            const int value = rgb[i * 3 + channel];
            rgba[i * 4 + channel] = !premultiplied ? value :
                (alpha ? std::min(255, (value * 255 + alpha / 2) / alpha) : 0);
        }
        rgba[i * 4 + 3] = alpha;
    }
    return rgba;
}

void GLWidget::uploadPrimaryVideoTexture(const DecodedVideoFrame& frame, const uint8_t* processed) {
    if (frame.rgbData.empty() || frame.width <= 0 || frame.height <= 0) return;
    const bool resized = lastFrameWidth != frame.width || lastFrameHeight != frame.height;

    std::vector<uint8_t> rgbaData;
    const uint8_t* sourceData = processed ? processed : frame.rgbData.data();
    const size_t pixelCount = static_cast<size_t>(frame.width) * static_cast<size_t>(frame.height);
    const bool needsAlpha = frame.hasAlpha && !frame.alphaData.empty() && frame.alphaData.size() == pixelCount;
    // a change in channel count requires a matching texture allocation
    const bool formatChanged = lastFrameHasAlpha != needsAlpha;

    if (needsAlpha) {
        rgbaData = packStraightRgba(frame, sourceData, m_topComposite.premultiplied);
        sourceData = rgbaData.data();
    }
    const GLsizeiptr byteCount = static_cast<GLsizeiptr>(needsAlpha ? rgbaData.size() : frame.rgbData.size());
    bool uploadedWithPbo = false;

    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, videoTexture);

    if (m_asyncTextureUploads && uploadPbos[0] != 0) {
        const GLuint pbo = uploadPbos[nextUploadPbo++ % uploadPbos.size()];
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
        glBufferData(GL_PIXEL_UNPACK_BUFFER, byteCount, nullptr, GL_STREAM_DRAW);
        void* destination = glMapBufferRange(
            GL_PIXEL_UNPACK_BUFFER, 0, byteCount,
            GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
        if (destination) {
            std::memcpy(destination, sourceData, static_cast<size_t>(byteCount));
            if (glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER) == GL_TRUE) {
                if (resized || formatChanged) {
                    glTexImage2D(GL_TEXTURE_2D, 0, needsAlpha ? GL_RGBA : GL_RGB, frame.width, frame.height, 0, needsAlpha ? GL_RGBA : GL_RGB, GL_UNSIGNED_BYTE, nullptr);
                } else {
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, frame.width, frame.height, needsAlpha ? GL_RGBA : GL_RGB, GL_UNSIGNED_BYTE, nullptr);
                }
                uploadedWithPbo = true;
            }
        }
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    }

    if (!uploadedWithPbo) {
        if (resized || formatChanged) {
            glTexImage2D(GL_TEXTURE_2D, 0, needsAlpha ? GL_RGBA : GL_RGB, frame.width, frame.height, 0, needsAlpha ? GL_RGBA : GL_RGB, GL_UNSIGNED_BYTE, sourceData);
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, frame.width, frame.height, needsAlpha ? GL_RGBA : GL_RGB, GL_UNSIGNED_BYTE, sourceData);
        }
    }
    lastFrameWidth = frame.width;
    lastFrameHeight = frame.height;
    lastFrameHasAlpha = needsAlpha;
}

void GLWidget::setDetections(const std::vector<DetectionBox>& boxes) {
    detections = boxes;
    update();
}

void GLWidget::setShowDetections(bool show) {
    m_showDetections = show;
    update();
}

void GLWidget::setDetectionOverlayOptions(const DetectionOverlayOptions& options) {
    m_detectionOverlayOptions = options;
    m_detectionOverlayOptions.lineWidth = std::clamp(m_detectionOverlayOptions.lineWidth, 1, 12);
    m_detectionOverlayOptions.labelPointSize = std::clamp(m_detectionOverlayOptions.labelPointSize, 8, 48);
    m_detectionOverlayOptions.maxDetections = std::clamp(m_detectionOverlayOptions.maxDetections, 1, 128);
    m_detectionOverlayOptions.fillOpacity = std::clamp(m_detectionOverlayOptions.fillOpacity, 0, 255);
    m_detectionOverlayOptions.trailLength = std::clamp(m_detectionOverlayOptions.trailLength, 2, 120);
    m_detectionOverlayOptions.trailWidth = std::clamp(m_detectionOverlayOptions.trailWidth, 1, 12);
    m_detectionOverlayOptions.trailOpacity = std::clamp(m_detectionOverlayOptions.trailOpacity, 0, 255);
    m_detectionOverlayOptions.linkDistance = std::clamp(m_detectionOverlayOptions.linkDistance, 0.02f, 1.0f);
    update();
}

void GLWidget::setDetectionShape(DetectionShape shape) {
    m_detectionShape = shape;
    update();
}

void GLWidget::setGuideOverlay(GuideOverlay guide) {
    m_guideOverlay = guide;
    update();
}

void GLWidget::setMaskEnabled(bool enabled) {
    m_maskEnabled = enabled;
    update();
}

void GLWidget::setMaskInverted(bool inverted) {
    m_maskInverted = inverted;
    update();
}

void GLWidget::setMaskData(int width, int height, const std::vector<uint8_t>& maskR) {
    setMaskData(width, height, std::vector<uint8_t>(maskR));
}

void GLWidget::setMaskData(int width, int height, std::vector<uint8_t>&& maskR) {
    pendingMaskW = width;
    pendingMaskH = height;
    pendingMask = std::move(maskR);
    update();
}

void GLWidget::refreshEditMaskFrom(const std::vector<ClipMask>& masks) {
    // keep the edited copy in sync with the project. a mask that is not in
    // this list (another clip/layer) leaves the copy untouched
    if (!m_editMask) return;
    const auto it = std::find_if(masks.begin(), masks.end(),
        [this](const ClipMask& mask) { return mask.id == m_editMask->id; });
    if (it == masks.end()) return;
    m_editMask = *it;
    if (m_selectedPointIndex >= static_cast<int>(m_editMask->evalPoints(m_editMaskClipTime).size())) {
        m_selectedPointIndex = -1;
    }
}

void GLWidget::setClipMasks(const std::vector<ClipMask>& masks, double clipLocalTime) {
    m_clipMasks = masks;
    m_clipMaskLocalTime = clipLocalTime;
    refreshEditMaskFrom(masks);
    update();
}

void GLWidget::setLayerMasks(const std::vector<ClipMask>& masks, double layerTime) {
    m_layerMasks = masks;
    m_layerMaskTime = layerTime;
    refreshEditMaskFrom(masks);
    update();
}

void GLWidget::uploadMaskPixels(const std::vector<uint8_t>& pixels, int width, int height, bool flipVertical) {
    m_uploadedMaskSignature = 0;
    if (width <= 0 || height <= 0 || pixels.size() != static_cast<size_t>(width) * static_cast<size_t>(height)) {
        hasMaskTexture = false;
        return;
    }

    std::vector<uint8_t> flippedPixels;
    const uint8_t* pixelData = pixels.data();
    if (flipVertical) {
        const size_t rowBytes = static_cast<size_t>(width);
        flippedPixels.resize(pixels.size());
        for (int y = 0; y < height; ++y) {
            std::copy_n(pixels.data() + static_cast<size_t>(height - 1 - y) * rowBytes, rowBytes,
                flippedPixels.data() + static_cast<size_t>(y) * rowBytes);
        }
        pixelData = flippedPixels.data();
    }

    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, maskTexture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (lastMaskWidth != width || lastMaskHeight != height) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, width, height, 0, GL_RED, GL_UNSIGNED_BYTE, pixelData);
        lastMaskWidth = width;
        lastMaskHeight = height;
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RED, GL_UNSIGNED_BYTE, pixelData);
    }
    hasMaskTexture = true;
}

// use exactly one geometry for each guide in preview and export. a model
// contour is a data source, not an unconditional second drawing pass
static QString detectionConfidence(const DetectionBox& box) {
    if (box.interpolated) return "estimated";
    QString confidence = QString::number(qRound(box.confidence * 100)) + "%";
    if (box.recovered) confidence += " · recovered";
    if (box.estimatedOutline) confidence += " · estimated outline";
    return confidence;
}

static void paintDetectionShape(QPainter& painter, const DetectionOverlayOptions& options,
                                const DetectionBox& box, const QRectF& boxRect, const QColor& color,
                                int width, int height, double stroke, double scale) {
    QPainterPath path;
    const auto style = options.style;
    const QRectF rect = boxRect.adjusted(-options.padX * width, -options.padY * height,
                                         options.padX * width, options.padY * height);
    const bool silhouette = style == DetectionOverlayStyle::Silhouette &&
        box.outlineIsSemantic && box.outline.size() >= 3;
    if (silhouette) {
        for (const auto& vertex : box.outline) {
            const QPointF point(vertex.x * width, (1.0 - vertex.y) * height);
            if (path.elementCount() == 0) path.moveTo(point);
            else path.lineTo(point);
        }
        path.closeSubpath();
    } else if (style == DetectionOverlayStyle::Ellipse) {
        path.addEllipse(rect);
    } else if (style == DetectionOverlayStyle::RoundedRectangle) {
        path.addRoundedRect(rect, 6.0 * scale, 6.0 * scale);
    } else {
        path.addRect(rect);
    }
    if (options.fillOpacity > 0) {
        QColor fill = color;
        fill.setAlpha(std::clamp(options.fillOpacity, 0, 255));
        painter.fillPath(path, fill);
    }
    painter.setPen(QPen(color, stroke, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    if (style == DetectionOverlayStyle::CornerBrackets) {
        const auto arm = std::min(rect.width(), rect.height()) * 0.24;
        for (int x : {-1, 1}) for (int y : {-1, 1}) {
            const QPointF corner(x < 0 ? rect.left() : rect.right(), y < 0 ? rect.top() : rect.bottom());
            painter.drawLine(corner, corner - QPointF(x * arm, 0));
            painter.drawLine(corner, corner - QPointF(0, y * arm));
        }
    } else painter.drawPath(path);
    if (options.showEspLines) painter.drawLine(QPointF(width * .5, height), QPointF(rect.center().x(), rect.bottom()));
}

void GLWidget::setTimelineDragActive(bool active) {
    m_timelineDrag = active;
    if (!active && m_paintDeferred) {
        m_paintDeferred = false;
        update();
    }
}

void GLWidget::paintEvent(QPaintEvent* event) {
    if (m_timelineDrag) {
        // keep qt's last composited framebuffer, including its overlays
        m_paintDeferred = true;
        return;
    }
    QOpenGLWidget::paintEvent(event);

    if (!isValid()) return;
    if (m_guideOverlay == GuideOverlay::None && (!m_showDetections || detections.empty()) &&
        !m_editMask && !m_maskDrawing) return;

    QPainter painter(this);
    // reset gl state before qt paints or its glyph atlas can be corrupted
    painter.beginNativePainting();
    glUseProgram(0);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    for (int textureUnit = 0; textureUnit < 3; ++textureUnit) {
        glActiveTexture(GL_TEXTURE0 + textureUnit);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    glActiveTexture(GL_TEXTURE0);
    glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebufferObject());
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    painter.endNativePainting();
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);

    // draw editor overlays after rendering so exports exclude them
    const QColor guideColor(110, 231, 183, 185);
    QPen guidePen(guideColor, 1.0, Qt::DashLine);
    painter.setPen(guidePen);
    if (m_guideOverlay == GuideOverlay::Center) {
        painter.drawLine(width() / 2, 0, width() / 2, height());
        painter.drawLine(0, height() / 2, width(), height() / 2);
    } else if (m_guideOverlay == GuideOverlay::RuleOfThirds) {
        for (int i : {1, 2}) {
            painter.drawLine(width() * i / 3, 0, width() * i / 3, height());
            painter.drawLine(0, height() * i / 3, width(), height() * i / 3);
        }
    } else if (m_guideOverlay == GuideOverlay::SafeAreas) {
        painter.drawRect(QRectF(width() * 0.05, height() * 0.05, width() * 0.90, height() * 0.90));
        painter.drawRect(QRectF(width() * 0.10, height() * 0.10, width() * 0.80, height() * 0.80));
    } else if (m_guideOverlay == GuideOverlay::Grid) {
        for (int i = 1; i < 8; ++i) {
            painter.drawLine(width() * i / 8, 0, width() * i / 8, height());
            painter.drawLine(0, height() * i / 8, width(), height() * i / 8);
        }
    }

    if (m_showDetections && !detections.empty()) {

    const auto stableColor = [](const std::string& key, int fallback) {
        uint32_t hash = 2166136261u;
        for (const unsigned char ch : key) {
            hash = (hash ^ ch) * 16777619u;
        }
        hash ^= static_cast<uint32_t>(fallback) * 2654435761u;
        return QColor::fromHsv(static_cast<int>(hash % 360u), 185 + static_cast<int>((hash >> 9) % 56u), 255);
    };
    const auto colorFor = [&](const DetectionBox& box, int fallback) {
        switch (m_detectionOverlayOptions.colorMode) {
        case DetectionColorMode::ByClass:
            return stableColor(box.label, fallback);
        case DetectionColorMode::Fixed:
            return QColor(245, 158, 248);
        case DetectionColorMode::ByTrack:
        default:
            return stableColor("track_" + std::to_string(std::max(0, box.trackId)), fallback);
        }
    };
    const auto centerOf = [](const DetectionBox& box) {
        return QPointF(box.x + box.w * 0.5, box.y + box.h * 0.5);
    };
    // flip Y once: detector coordinates start at the bottom, QPainter at the top
    const auto previewPoint = [&](float x, float y) {
        return QPointF(x * width(), (1.0f - y) * height());
    };
    const auto previewRect = [&](const DetectionBox& box) {
        return QRectF(
            box.x * width(),
            (1.0f - box.y - box.h) * height(),
            box.w * width(),
            box.h * height());
    };

    const size_t visibleCount = std::min(
        detections.size(), static_cast<size_t>(m_detectionOverlayOptions.maxDetections));

    // badges already on screen; overlapping detections must not print their
    // labels on top of each other
    std::vector<QRect> placedBadges;
    placedBadges.reserve(visibleCount);

    if (m_detectionOverlayOptions.showLinks && visibleCount > 1) {
        painter.save();
        for (size_t i = 0; i < visibleCount; ++i) {
            const QPointF from = centerOf(detections[i]);
            for (size_t j = i + 1; j < visibleCount; ++j) {
                const QPointF to = centerOf(detections[j]);
                const qreal distance = std::hypot(from.x() - to.x(), from.y() - to.y());
                if (distance > m_detectionOverlayOptions.linkDistance) continue;
                QColor color = colorFor(detections[i], static_cast<int>(i));
                color.setAlpha(130);
                QPen pen(color, std::max(1, m_detectionOverlayOptions.lineWidth - 1), Qt::DashLine);
                painter.setPen(pen);
                painter.drawLine(previewPoint(static_cast<float>(from.x()), static_cast<float>(from.y())),
                    previewPoint(static_cast<float>(to.x()), static_cast<float>(to.y())));
            }
        }
        painter.restore();
    }

    if (m_detectionOverlayOptions.showTrails) {
        painter.save();
        for (size_t boxIndex = 0; boxIndex < visibleCount; ++boxIndex) {
            const auto& box = detections[boxIndex];
            const auto& trail = box.trail;
            if (trail.size() < 2) continue;
            const size_t first = trail.size() > static_cast<size_t>(m_detectionOverlayOptions.trailLength)
                ? trail.size() - static_cast<size_t>(m_detectionOverlayOptions.trailLength) : 0;
            const QColor baseColor = colorFor(box, static_cast<int>(boxIndex));
            QColor color = baseColor;
            color.setAlpha(m_detectionOverlayOptions.trailOpacity);
            painter.setPen(QPen(color, m_detectionOverlayOptions.trailWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPainterPath trailPath(previewPoint(trail[first].x, trail[first].y));
            for (size_t pointIndex = first + 1; pointIndex < trail.size(); ++pointIndex) {
                trailPath.lineTo(previewPoint(trail[pointIndex].x, trail[pointIndex].y));
            }
            painter.drawPath(trailPath);
        }
        painter.restore();
    }

    for (size_t i = 0; i < visibleCount; ++i) {
        const auto& box = detections[i];
        const QColor color = colorFor(box, static_cast<int>(i));
        const QRectF rect = previewRect(box);

        paintDetectionShape(painter, m_detectionOverlayOptions, box, rect, color,
                            width(), height(), m_detectionOverlayOptions.lineWidth, 1.0);

        if (m_detectionOverlayOptions.showCenters) {
            painter.setBrush(color);
            painter.setPen(Qt::NoPen);
            const QPointF center(rect.center());
            const qreal radius = std::max<qreal>(2.0, m_detectionOverlayOptions.lineWidth + 0.5);
            painter.drawEllipse(center, radius, radius);
        }

        QStringList labelParts;
        if (m_detectionOverlayOptions.showTrackIds && box.trackId > 0) {
            labelParts << QString("#%1").arg(box.trackId);
        }
        if (m_detectionOverlayOptions.showLabels) {
            labelParts << QString::fromStdString(box.label.empty() ? "object" : box.label);
        }
        if (m_detectionOverlayOptions.showConfidence) {
            labelParts << detectionConfidence(box);
        }
        if (labelParts.isEmpty()) continue;
        const QString label = labelParts.join("  ");

        QFont font = painter.font();
        font.setBold(true);
        font.setPointSize(m_detectionOverlayOptions.labelPointSize);
        font.setStyleStrategy(QFont::StyleStrategy(QFont::PreferAntialias | QFont::PreferQuality));
        painter.setFont(font);

        const QFontMetrics fm(font);
        const int paddingX = 7;
        const int paddingY = 3;
        const int accentWidth = 3;
        const int badgeW = fm.horizontalAdvance(label) + paddingX * 2 + accentWidth;
        const int badgeH = fm.height() + paddingY * 2;

        int badgeX = static_cast<int>(std::lround(rect.left()));
        int badgeY = static_cast<int>(std::lround(rect.top())) - badgeH - 2;
        if (badgeY < 0) {
            badgeY = static_cast<int>(std::lround(rect.top())) + 2;
        }
        badgeX = std::clamp(badgeX, 0, std::max(0, width() - badgeW));
        badgeY = std::clamp(badgeY, 0, std::max(0, height() - badgeH));
        QRect badge(badgeX, badgeY, badgeW, badgeH);

        // nudge colliding badges down until they find free space instead of
        // double-printing text on top of an existing label
        for (int attempt = 0; attempt < 16; ++attempt) {
            const bool collides = std::any_of(placedBadges.begin(), placedBadges.end(),
                [&badge](const QRect& placed) { return badge.intersects(placed); });
            if (!collides) break;
            badge.translate(0, badgeH + 2);
            if (badge.bottom() > height() - 1) {
                badge.moveBottom(height() - 1);
                break;
            }
        }
        placedBadges.push_back(badge);

        // dark plate with a colored accent strip: readable over bright and
        // dark footage alike, unlike saturated fill with near-black text
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(12, 10, 18, 200));
        painter.drawRoundedRect(badge, 3.0, 3.0);
        QColor accent = color;
        accent.setAlpha(255);
        painter.setBrush(accent);
        painter.drawRect(QRect(badge.left(), badge.top() + 2, accentWidth, badge.height() - 4));

        painter.setBrush(Qt::NoBrush);
        const QRect textArea = badge.adjusted(accentWidth + paddingX, 0, -paddingX, 0);
        // rasterize text on the cpu to isolate glyphs from renderer gl state
        QImage textImage(textArea.size(), QImage::Format_ARGB32_Premultiplied);
        textImage.fill(Qt::transparent);
        {
            QPainter textPainter(&textImage);
            textPainter.setRenderHint(QPainter::TextAntialiasing, true);
            textPainter.setFont(font);
            textPainter.setPen(Qt::white);
            textPainter.drawText(textImage.rect(), Qt::AlignVCenter | Qt::AlignLeft, label);
        }
        painter.drawImage(textArea.topLeft(), textImage);
    }

    }

    if (m_editMask) {
        renderSiblingMaskOutlines(painter);
        renderMaskDirectOverlay(painter);
    }
    renderMaskDrawingPreview(painter);
}

namespace {
const QColor kMaskColor(232, 85, 244);
const QColor kMaskAccent(56, 189, 248);

// a mask's own colour, or the default mask colour
QColor maskColor(const ClipMask& mask) {
    const std::string hex = Labels::normalized(mask.color);
    return hex.empty() ? kMaskColor : QColor(QString::fromStdString(hex));
}
constexpr double kVertexHitRadius = 8.0;
constexpr double kHandleHitRadius = 8.0;
constexpr double kSegmentHitRadius = 7.0;
constexpr double kRotateHandleDistance = 42.0;
// keeps the feather handle clear of the outline so it is never grabbed instead of an edge
constexpr double kFeatherHandleGap = 16.0;
// the scale handle sits outside the bounding-box corner so it never covers a vertex
constexpr double kScaleHandleGap = 16.0;

QPointF scaleHandlePosition(const QTransform& localToView, const QRectF& localBounds) {
    const QPointF center = localToView.map(QPointF(0.0, 0.0));
    const QPointF corner = localToView.map(localBounds.bottomRight());
    QPointF direction = corner - center;
    const double length = std::hypot(direction.x(), direction.y());
    if (length < 1e-6) return corner;
    return corner + direction / length * kScaleHandleGap;
}

QPointF clampToWidget(const QPointF& point, int width, int height) {
    return {std::clamp(point.x(), 0.0, static_cast<double>(width)),
            std::clamp(point.y(), 0.0, static_cast<double>(height))};
}
} // namespace

void GLWidget::resetMaskDragState() {
    m_draggedPointIndex = -1;
    m_draggedHandlePointIndex = -1;
    m_draggingMaskCenter = false;
    m_draggingMaskRotate = false;
    m_draggingMaskScale = false;
    m_draggingFeather = false;
}

void GLWidget::setActiveEditMask(const ClipMask* mask) {
    if (!mask && !m_editMask && !m_maskDrawing && !m_maskDrawInProgress) return;
    const bool sameMask = mask && m_editMask && m_editMask->id == mask->id;
    if (mask) {
        m_editMask = *mask;
    } else {
        m_editMask.reset();
    }
    m_maskDrawing = false;
    m_maskDrawInProgress = false;
    m_maskDrawPath.clear();
    unsetCursor();
    m_hoveredPointIndex = -1;
    if (!sameMask) m_selectedPointIndex = -1;
    resetMaskDragState();
    update();
}

void GLWidget::beginMaskDrawing(MaskShapeType shape, bool freehand) {
    setActiveEditMask(nullptr);
    m_maskDrawingShape = shape;
    m_maskFreehand = freehand;
    m_maskDrawing = true;
    m_maskDrawInProgress = false;
    m_maskDrawPath.clear();
    setFocus(Qt::OtherFocusReason);
    setCursor(Qt::CrossCursor);
    update();
}

void GLWidget::cancelMaskDrawing() {
    if (!m_maskDrawing) return;
    m_maskDrawing = false;
    m_maskDrawInProgress = false;
    m_maskDrawPath.clear();
    unsetCursor();
    update();
}

void GLWidget::finishMaskPath() {
    if (!m_maskDrawing) return;
    const std::vector<MaskPoint> points = m_maskDrawPath;
    const MaskShapeType shape = m_maskDrawingShape;
    cancelMaskDrawing();
    if (points.size() >= 3) {
        emit maskPathDrawn(points, shape);
    } else {
        emit maskEditHint("A mask path needs at least 3 points.");
    }
}

MaskGenerator::Sample GLWidget::editMaskSample() const {
    return m_editMask ? MaskGenerator::sample(*m_editMask, m_editMaskClipTime) : MaskGenerator::Sample{};
}

QSize GLWidget::maskRasterSize(int targetW, int targetH) const {
    return MaskGenerator::rasterSize(targetW, targetH, lastFrameWidth, lastFrameHeight);
}

QTransform GLWidget::maskLocalToView(const MaskGenerator::Sample& sample) const {
    const QSize raster = maskRasterSize(width(), height());
    if (raster.isEmpty()) return {};
    return MaskGenerator::transformFor(sample, raster.width(), raster.height()) *
        QTransform::fromScale(static_cast<double>(width()) / raster.width(),
            static_cast<double>(height()) / raster.height());
}

QPointF GLWidget::viewToMaskRaster(const QPointF& viewPoint) const {
    const QSize raster = maskRasterSize(width(), height());
    if (raster.isEmpty() || width() <= 0 || height() <= 0) return viewPoint;
    return {viewPoint.x() * raster.width() / width(), viewPoint.y() * raster.height() / height()};
}

QPointF GLWidget::vertexToView(const MaskGenerator::Sample& sample, float x, float y) const {
    const QSize raster = maskRasterSize(width(), height());
    return maskLocalToView(sample).map(QPointF((x - 0.5) * raster.width(), (y - 0.5) * raster.height()));
}

bool GLWidget::viewToVertex(const MaskGenerator::Sample& sample, const QPointF& viewPoint, float& x, float& y) const {
    const QSize raster = maskRasterSize(width(), height());
    if (raster.isEmpty()) return false;
    bool invertible = false;
    const QTransform inverse = maskLocalToView(sample).inverted(&invertible);
    if (!invertible) return false;
    const QPointF local = inverse.map(viewPoint);
    x = static_cast<float>(local.x() / raster.width() + 0.5);
    y = static_cast<float>(local.y() / raster.height() + 0.5);
    return true;
}

void GLWidget::renderMaskDrawingPreview(QPainter& painter) {
    if (!m_maskDrawing) return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QPen guidePen(kMaskColor, 2.0, Qt::DashLine);
    painter.setPen(guidePen);
    painter.setBrush(QColor(232, 85, 244, 28));
    const auto toView = [this](const MaskPoint& p) { return QPointF(p.x * width(), p.y * height()); };

    if (m_maskFreehand) {
        if (m_maskDrawPath.size() >= 2) {
            QPainterPath stroke(toView(m_maskDrawPath.front()));
            for (size_t i = 1; i < m_maskDrawPath.size(); ++i) stroke.lineTo(toView(m_maskDrawPath[i]));
            painter.drawPath(stroke);
        }
    } else if (m_maskDrawingShape == MaskShapeType::Bezier || m_maskDrawingShape == MaskShapeType::Polygon) {
        const bool curves = m_maskDrawingShape == MaskShapeType::Bezier;
        QPainterPath path;
        if (!m_maskDrawPath.empty()) {
            path.moveTo(toView(m_maskDrawPath.front()));
            for (size_t i = 1; i < m_maskDrawPath.size(); ++i) {
                const MaskPoint& a = m_maskDrawPath[i - 1];
                const MaskPoint& b = m_maskDrawPath[i];
                if (curves && (MaskPath::isSmooth(a) || MaskPath::isSmooth(b))) {
                    path.cubicTo(QPointF((a.x + a.outHandleX) * width(), (a.y + a.outHandleY) * height()),
                        QPointF((b.x + b.inHandleX) * width(), (b.y + b.inHandleY) * height()), toView(b));
                } else {
                    path.lineTo(toView(b));
                }
            }
            // rubber band to the cursor (or the drag start while placing a point)
            path.lineTo(m_maskDrawInProgress ? m_maskDrawStart : m_maskDrawCurrent);
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(path);
        }
        if (m_maskDrawInProgress && curves && QLineF(m_maskDrawStart, m_maskDrawCurrent).length() >= 3.0) {
            const QPointF mirrored = m_maskDrawStart * 2.0 - m_maskDrawCurrent;
            painter.setPen(QPen(QColor(255, 255, 255, 160), 1.0));
            painter.drawLine(mirrored, m_maskDrawCurrent);
            painter.setBrush(kMaskAccent);
            painter.drawEllipse(m_maskDrawCurrent, 3.0, 3.0);
            painter.drawEllipse(mirrored, 3.0, 3.0);
        }
        painter.setPen(QPen(Qt::white, 1.5));
        for (size_t i = 0; i < m_maskDrawPath.size(); ++i) {
            const QPointF point = toView(m_maskDrawPath[i]);
            const bool closeTarget = i == 0 && m_maskDrawPath.size() >= 3 &&
                QLineF(point, m_maskDrawCurrent).length() <= 12.0;
            painter.setBrush(closeTarget ? kMaskAccent : kMaskColor);
            painter.drawRect(QRectF(point.x() - 4.0, point.y() - 4.0, 8.0, 8.0));
        }
    } else if (m_maskDrawInProgress) {
        const QRectF drawRect = QRectF(m_maskDrawStart, m_maskDrawCurrent).normalized();
        if (m_maskDrawingShape == MaskShapeType::Ellipse) {
            painter.drawEllipse(drawRect);
        } else {
            painter.drawRect(drawRect);
        }
    }
    painter.restore();
}

void GLWidget::renderSiblingMaskOutlines(QPainter& painter) {
    // the other masks of the edited mask's clip (or layer), as thin outlines
    // in their own colours
    if (!m_editMask || width() <= 0 || height() <= 0) return;
    const auto owns = [this](const std::vector<ClipMask>& masks) {
        return std::any_of(masks.begin(), masks.end(), [this](const ClipMask& m) { return m.id == m_editMask->id; });
    };
    const std::vector<ClipMask>* masks = owns(m_clipMasks) ? &m_clipMasks : (owns(m_layerMasks) ? &m_layerMasks : nullptr);
    if (!masks || masks->size() < 2) return;
    const QSize raster = maskRasterSize(width(), height());
    if (raster.isEmpty()) return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setBrush(Qt::NoBrush);
    for (const ClipMask& mask : *masks) {
        if (mask.id == m_editMask->id) continue;
        const MaskGenerator::Sample sample = MaskGenerator::sample(mask, m_editMaskClipTime);
        const QPainterPath outline = maskLocalToView(sample).map(
            MaskGenerator::localPath(mask, sample, raster.width(), raster.height()));
        if (outline.isEmpty()) continue;
        QColor color = maskColor(mask);
        color.setAlpha(mask.enabled ? 220 : 110);
        painter.setPen(QPen(QColor(0, 0, 0, 120), 2.6));
        painter.drawPath(outline);
        painter.setPen(QPen(color, 1.2, mask.enabled ? Qt::SolidLine : Qt::DashLine));
        painter.drawPath(outline);
    }
    painter.restore();
}

void GLWidget::renderMaskDirectOverlay(QPainter& painter) {
    if (!m_editMask || width() <= 0 || height() <= 0) return;
    const ClipMask& mask = *m_editMask;
    const MaskGenerator::Sample sample = editMaskSample();
    const QSize raster = maskRasterSize(width(), height());
    if (raster.isEmpty()) return;
    const double pixelScale = raster.height() / MaskGenerator::kReferenceHeight;
    const QTransform rasterToView = QTransform::fromScale(
        static_cast<double>(width()) / raster.width(), static_cast<double>(height()) / raster.height());
    const QTransform localToView = maskLocalToView(sample);

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QColor color = mask.enabled ? maskColor(mask) : QColor(160, 160, 170);

    const QPainterPath shapeOutline = localToView.map(
        MaskGenerator::localPath(mask, sample, raster.width(), raster.height()));
    const QPainterPath rasterEffective = MaskGenerator::outlinePath(mask, sample, raster.width(), raster.height(), pixelScale);
    const QPainterPath effective = rasterToView.map(rasterEffective);
    painter.setPen(Qt::NoPen);
    if (mask.excludeRegion) {
        // hatched: this area is removed / has effects blocked
        painter.setBrush(QBrush(QColor(color.red(), color.green(), color.blue(), 110), Qt::BDiagPattern));
    } else {
        painter.setBrush(QColor(color.red(), color.green(), color.blue(), mask.inverted ? 14 : 34));
    }
    painter.drawPath(effective);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(0, 0, 0, 150), 3.5));
    painter.drawPath(shapeOutline);
    const bool openPath = mask.hasEditablePath() && !mask.closed;
    painter.setPen(QPen(color, 1.8, openPath ? Qt::DashLine : Qt::SolidLine));
    painter.drawPath(shapeOutline);
    if (std::abs(sample.expansion) > 0.01 && !effective.isEmpty()) {
        painter.setPen(QPen(QColor(color.red(), color.green(), color.blue(), 170), 1.0, Qt::DashLine));
        painter.drawPath(effective);
    }

    // feather extent and its drag handle (above the selection)
    const double featherRaster = sample.feather * pixelScale;
    if (!rasterEffective.isEmpty()) {
        if (featherRaster > 0.5) {
            QPainterPathStroker stroker;
            stroker.setWidth(featherRaster * 2.0);
            stroker.setJoinStyle(Qt::RoundJoin);
            const QPainterPath featherOuter = rasterToView.map(
                rasterEffective.united(stroker.createStroke(rasterEffective)));
            painter.setPen(QPen(QColor(color.red(), color.green(), color.blue(), 110), 1.0, Qt::DotLine));
            painter.drawPath(featherOuter);
        }
        const QRectF bounds = effective.boundingRect();
        const double featherView = sample.feather * height() / MaskGenerator::kReferenceHeight;
        const QPointF featherHandle(bounds.center().x(), bounds.top() - featherView - kFeatherHandleGap);
        painter.setPen(QPen(Qt::white, 1.2));
        painter.setBrush(m_draggingFeather ? kMaskAccent : QColor(color.red(), color.green(), color.blue(), 200));
        QPolygonF diamond;
        diamond << featherHandle + QPointF(0, -5) << featherHandle + QPointF(5, 0)
                << featherHandle + QPointF(0, 5) << featherHandle + QPointF(-5, 0);
        painter.drawPolygon(diamond);
    }

    if (mask.hasEditablePath()) {
        const auto& points = sample.points;
        const bool curves = mask.shapeType == MaskShapeType::Bezier;
        for (size_t i = 0; i < points.size(); ++i) {
            const MaskPoint& point = points[i];
            const QPointF screen = vertexToView(sample, point.x, point.y);
            const bool selected = static_cast<int>(i) == m_selectedPointIndex;
            const bool hovered = static_cast<int>(i) == m_hoveredPointIndex || static_cast<int>(i) == m_draggedPointIndex;
            if (selected && curves) {
                for (const bool incoming : {true, false}) {
                    const float hx = incoming ? point.inHandleX : point.outHandleX;
                    const float hy = incoming ? point.inHandleY : point.outHandleY;
                    if (hx == 0.0f && hy == 0.0f) continue;
                    const QPointF handle = vertexToView(sample, point.x + hx, point.y + hy);
                    painter.setPen(QPen(QColor(255, 255, 255, 170), 1.0));
                    painter.drawLine(screen, handle);
                    painter.setBrush(kMaskAccent);
                    painter.drawEllipse(handle, 3.5, 3.5);
                }
            }
            const double r = selected ? 5.5 : (hovered ? 5.0 : 4.0);
            painter.setPen(QPen(selected ? QColor(Qt::black) : QColor(Qt::white), 1.3));
            painter.setBrush(selected ? QColor(Qt::white) : (hovered ? kMaskAccent : color));
            if (curves && MaskPath::isSmooth(point)) {
                painter.drawEllipse(screen, r, r);
            } else {
                painter.drawRect(QRectF(screen.x() - r, screen.y() - r, r * 2.0, r * 2.0));
            }
        }
    }

    // centre, rotation and scale handles
    const QPointF center = localToView.map(QPointF(0.0, 0.0));
    painter.setPen(QPen(Qt::white, 1.5));
    painter.setBrush(QColor(color.red(), color.green(), color.blue(), 180));
    painter.drawEllipse(center, 4.0, 4.0);
    painter.drawLine(center - QPointF(8, 0), center + QPointF(8, 0));
    painter.drawLine(center - QPointF(0, 8), center + QPointF(0, 8));

    QPointF up = localToView.map(QPointF(0.0, -1.0)) - center;
    const double upLength = std::hypot(up.x(), up.y());
    if (upLength > 1e-6) up /= upLength;
    const QPointF rotateHandle = center + up * kRotateHandleDistance;
    painter.setPen(QPen(color, 1.0, Qt::DashLine));
    painter.drawLine(center, rotateHandle);
    painter.setPen(QPen(Qt::white, 1.5));
    painter.setBrush(m_draggingMaskRotate ? kMaskAccent : QColor(168, 85, 247));
    painter.drawEllipse(rotateHandle, 5.0, 5.0);

    const QRectF localBounds = MaskGenerator::localPath(mask, sample, raster.width(), raster.height()).boundingRect();
    if (!localBounds.isEmpty()) {
        const QPointF scaleHandle = scaleHandlePosition(localToView, localBounds);
        painter.setPen(QPen(color, 1.0, Qt::DotLine));
        painter.drawLine(localToView.map(localBounds.bottomRight()), scaleHandle);
        painter.setPen(QPen(Qt::white, 1.5));
        painter.setBrush(m_draggingMaskScale ? kMaskAccent : color);
        painter.drawRect(QRectF(scaleHandle.x() - 5.0, scaleHandle.y() - 5.0, 10.0, 10.0));
    }

    if (sample.topologyHeld) {
        painter.setPen(QColor(255, 196, 120));
        painter.drawText(QPointF(10, height() - 12),
            "Path keys have different point counts — holding the previous shape.");
    }
    painter.restore();
}
void GLWidget::drawDetectionExportOverlay(QPainter& painter, int targetW, int targetH) const {
    if (targetW <= 0 || targetH <= 0 || width() <= 0 || height() <= 0 || detections.empty()) return;
    const qreal scaleX = static_cast<qreal>(targetW) / width();
    const qreal scaleY = static_cast<qreal>(targetH) / height();
    const auto stableColor = [](const std::string& key, int fallback) {
        uint32_t hash = 2166136261u;
        for (const unsigned char ch : key) hash = (hash ^ ch) * 16777619u;
        hash ^= static_cast<uint32_t>(fallback) * 2654435761u;
        return QColor::fromHsv(static_cast<int>(hash % 360u), 185 + static_cast<int>((hash >> 9) % 56u), 255);
    };
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    std::vector<QRect> placedBadges;
    const int lineWidth = std::max(1, static_cast<int>(std::lround(m_detectionOverlayOptions.lineWidth * std::max(scaleX, scaleY))));
    for (size_t index = 0; index < detections.size(); ++index) {
        const auto& box = detections[index];
        const QRectF rect(box.x * targetW, (1.0f - box.y - box.h) * targetH,
            box.w * targetW, box.h * targetH);
        QColor color;
        if (m_detectionOverlayOptions.colorMode == DetectionColorMode::Fixed) {
            color = QColor(245, 158, 248);
        } else if (m_detectionOverlayOptions.colorMode == DetectionColorMode::ByClass) {
            color = stableColor(box.label, static_cast<int>(index));
        } else {
            color = stableColor("track_" + std::to_string(std::max(0, box.trackId)), static_cast<int>(index));
        }

        paintDetectionShape(painter, m_detectionOverlayOptions, box, rect, color,
                            targetW, targetH, lineWidth, std::max(scaleX, scaleY));

        QStringList labelParts;
        if (m_detectionOverlayOptions.showTrackIds && box.trackId > 0) labelParts << QString("#%1").arg(box.trackId);
        if (m_detectionOverlayOptions.showLabels) labelParts << QString::fromStdString(box.label.empty() ? "object" : box.label);
        if (m_detectionOverlayOptions.showConfidence) labelParts << detectionConfidence(box);
        if (labelParts.isEmpty()) continue;

        const QString label = labelParts.join("  ");
        QFont font = painter.font();
        font.setBold(true);
        font.setPointSizeF(std::max(1.0, m_detectionOverlayOptions.labelPointSize * scaleY));
        painter.setFont(font);
        const QFontMetrics metrics(font);
        const int paddingX = std::max(2, static_cast<int>(std::lround(7 * scaleX)));
        const int paddingY = std::max(1, static_cast<int>(std::lround(3 * scaleY)));
        const int accentWidth = std::max(1, static_cast<int>(std::lround(3 * scaleX)));
        const int badgeW = metrics.horizontalAdvance(label) + paddingX * 2 + accentWidth;
        const int badgeH = metrics.height() + paddingY * 2;
        int badgeX = std::clamp(static_cast<int>(std::lround(rect.left())), 0, std::max(0, targetW - badgeW));
        int badgeY = static_cast<int>(std::lround(rect.top())) - badgeH - 2;
        if (badgeY < 0) badgeY = static_cast<int>(std::lround(rect.top())) + 2;
        badgeY = std::clamp(badgeY, 0, std::max(0, targetH - badgeH));
        QRect badge(badgeX, badgeY, badgeW, badgeH);
        for (int attempt = 0; attempt < 16; ++attempt) {
            if (std::none_of(placedBadges.begin(), placedBadges.end(), [&badge](const QRect& placed) { return badge.intersects(placed); })) break;
            badge.translate(0, badgeH + 2);
            if (badge.bottom() > targetH - 1) { badge.moveBottom(targetH - 1); break; }
        }
        placedBadges.push_back(badge);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(12, 10, 18, 200));
        painter.drawRoundedRect(badge, 3.0 * scaleX, 3.0 * scaleY);
        color.setAlpha(255);
        painter.setBrush(color);
        painter.drawRect(QRect(badge.left(), badge.top() + 2, accentWidth, badge.height() - 4));
        painter.setBrush(Qt::NoBrush);
        painter.setPen(Qt::white);
        painter.drawText(badge.adjusted(accentWidth + paddingX, 0, -paddingX, 0), Qt::AlignVCenter | Qt::AlignLeft, label);
    }
    painter.restore();
}

void GLWidget::mousePressEvent(QMouseEvent* event) {
    const QPointF position = clampToWidget(event->position(), width(), height());

    if (m_maskDrawing) {
        if (event->button() == Qt::RightButton && !m_maskFreehand) {
            finishMaskPath();
            event->accept();
            return;
        }
        if (event->button() != Qt::LeftButton) {
            event->accept();
            return;
        }
        const bool pathTool = m_maskDrawingShape == MaskShapeType::Bezier || m_maskDrawingShape == MaskShapeType::Polygon;
        if (pathTool && !m_maskFreehand && m_maskDrawPath.size() >= 3) {
            const QPointF first(m_maskDrawPath.front().x * width(), m_maskDrawPath.front().y * height());
            if (QLineF(position, first).length() <= 12.0) {
                finishMaskPath();
                event->accept();
                return;
            }
        }
        m_maskDrawStart = position;
        m_maskDrawCurrent = position;
        m_maskDrawInProgress = true;
        if (m_maskFreehand && width() > 0 && height() > 0) {
            m_maskDrawPath.clear();
            MaskPoint point;
            point.x = static_cast<float>(position.x() / width());
            point.y = static_cast<float>(position.y() / height());
            m_maskDrawPath.push_back(point);
        }
        update();
        event->accept();
        return;
    }

    if (!m_editMask || event->button() != Qt::LeftButton || width() <= 0 || height() <= 0) {
        QOpenGLWidget::mousePressEvent(event);
        return;
    }

    const ClipMask& mask = *m_editMask;
    const MaskGenerator::Sample sample = editMaskSample();
    const QSize raster = maskRasterSize(width(), height());
    const QTransform localToView = maskLocalToView(sample);
    const QPointF center = localToView.map(QPointF(0.0, 0.0));
    m_dragStartPos = event->position();
    m_dragStartPosX = sample.posX;
    m_dragStartPosY = sample.posY;
    m_dragStartScaleX = sample.scaleX;
    m_dragStartScaleY = sample.scaleY;
    m_dragStartRotation = sample.rotation;
    m_editPoints = sample.points;

    const auto beginDrag = [this, event](bool& flag) {
        flag = true;
        emit maskEditStarted();
        event->accept();
    };

    QPointF up = localToView.map(QPointF(0.0, -1.0)) - center;
    const double upLength = std::hypot(up.x(), up.y());
    if (upLength > 1e-6) up /= upLength;
    if (QLineF(position, center + up * kRotateHandleDistance).length() <= 9.0) {
        beginDrag(m_draggingMaskRotate);
        return;
    }
    const QRectF localBounds = MaskGenerator::localPath(mask, sample, raster.width(), raster.height()).boundingRect();
    if (!localBounds.isEmpty()) {
        const QPointF scaleHandle = scaleHandlePosition(localToView, localBounds);
        bool invertible = false;
        const QTransform viewToLocal = localToView.inverted(&invertible);
        if (invertible && QLineF(position, scaleHandle).length() <= 9.0) {
            // scale relative to the grabbed point so the handle tracks the cursor
            m_dragScaleAnchor = viewToLocal.map(scaleHandle);
            beginDrag(m_draggingMaskScale);
            return;
        }
    }
    const QPainterPath effective = QTransform::fromScale(
        static_cast<double>(width()) / raster.width(), static_cast<double>(height()) / raster.height())
        .map(MaskGenerator::outlinePath(mask, sample, raster.width(), raster.height(),
            raster.height() / MaskGenerator::kReferenceHeight));
    if (!effective.isEmpty()) {
        const QRectF bounds = effective.boundingRect();
        const double featherView = sample.feather * height() / MaskGenerator::kReferenceHeight;
        if (QLineF(position, QPointF(bounds.center().x(), bounds.top() - featherView - kFeatherHandleGap)).length() <= 8.0) {
            m_featherDragTop = bounds.top() - kFeatherHandleGap;
            beginDrag(m_draggingFeather);
            return;
        }
    }

    if (mask.hasEditablePath()) {
        const auto& points = sample.points;
        // tangent handles of the selected vertex take priority over vertices
        if (mask.shapeType == MaskShapeType::Bezier && m_selectedPointIndex >= 0 &&
            m_selectedPointIndex < static_cast<int>(points.size())) {
            const MaskPoint& point = points[static_cast<size_t>(m_selectedPointIndex)];
            for (const bool incoming : {true, false}) {
                const float hx = incoming ? point.inHandleX : point.outHandleX;
                const float hy = incoming ? point.inHandleY : point.outHandleY;
                if (hx == 0.0f && hy == 0.0f) continue;
                if (QLineF(position, vertexToView(sample, point.x + hx, point.y + hy)).length() <= kHandleHitRadius) {
                    m_draggedHandlePointIndex = m_selectedPointIndex;
                    m_draggingIncomingHandle = incoming;
                    emit maskEditStarted();
                    event->accept();
                    return;
                }
            }
        }
        for (size_t i = 0; i < points.size(); ++i) {
            if (QLineF(position, vertexToView(sample, points[i].x, points[i].y)).length() > kVertexHitRadius) continue;
            m_selectedPointIndex = static_cast<int>(i);
            if (event->modifiers() & Qt::AltModifier) {
                // alt-click converts between corner and smooth
                emit maskEditStarted();
                MaskPath::toggleSmooth(m_editPoints, mask.closed, static_cast<int>(i));
                emit maskPathEdited(m_editPoints, mask.closed, true);
            } else {
                m_draggedPointIndex = static_cast<int>(i);
                emit maskEditStarted();
            }
            update();
            event->accept();
            return;
        }
        // ctrl-click on the outline inserts a vertex there and starts dragging it
        if (event->modifiers() & Qt::ControlModifier) {
            float vx = 0.0f;
            float vy = 0.0f;
            if (viewToVertex(sample, position, vx, vy)) {
                float t = 0.0f;
                const int segment = MaskPath::nearestSegment(points, mask.closed, vx, vy, &t);
                if (segment >= 0) {
                    std::vector<MaskPoint> edited = points;
                    const int index = MaskPath::insertPoint(edited, mask.closed, segment, t);
                    const QPointF inserted = index >= 0
                        ? vertexToView(sample, edited[static_cast<size_t>(index)].x, edited[static_cast<size_t>(index)].y)
                        : QPointF();
                    if (index >= 0 && QLineF(position, inserted).length() <= kSegmentHitRadius * 2.0) {
                        emit maskEditStarted();
                        m_editPoints = edited;
                        m_selectedPointIndex = index;
                        m_draggedPointIndex = index;
                        emit maskVertexInserted(segment, t);
                        update();
                        event->accept();
                        return;
                    }
                }
            }
        }
    }

    // anywhere on the selection moves the whole mask
    QPainterPathStroker hitStroker;
    hitStroker.setWidth(kSegmentHitRadius * 2.0);
    const QPainterPath outline = localToView.map(MaskGenerator::localPath(mask, sample, raster.width(), raster.height()));
    if (outline.contains(position) || effective.contains(position) || hitStroker.createStroke(outline).contains(position)) {
        m_selectedPointIndex = -1;
        beginDrag(m_draggingMaskCenter);
        update();
        return;
    }

    // clicking empty space only clears the vertex selection; it never creates
    // or deletes anything
    if (m_selectedPointIndex >= 0) {
        m_selectedPointIndex = -1;
        update();
    }
    QOpenGLWidget::mousePressEvent(event);
}

void GLWidget::mouseMoveEvent(QMouseEvent* event) {
    const QPointF position = clampToWidget(event->position(), width(), height());
    if (m_maskDrawing) {
        m_maskDrawCurrent = position;
        if (m_maskFreehand && m_maskDrawInProgress && width() > 0 && height() > 0 && !m_maskDrawPath.empty()) {
            const QPointF last(m_maskDrawPath.back().x * width(), m_maskDrawPath.back().y * height());
            if (QLineF(last, position).length() >= 2.0) {
                MaskPoint point;
                point.x = static_cast<float>(position.x() / width());
                point.y = static_cast<float>(position.y() / height());
                m_maskDrawPath.push_back(point);
            }
        }
        update();
        event->accept();
        return;
    }

    if (!m_editMask || width() <= 0 || height() <= 0) {
        QOpenGLWidget::mouseMoveEvent(event);
        return;
    }
    const ClipMask& mask = *m_editMask;
    const MaskGenerator::Sample sample = editMaskSample();

    if (m_draggedPointIndex >= 0 && m_draggedPointIndex < static_cast<int>(m_editPoints.size())) {
        float x = 0.0f;
        float y = 0.0f;
        if (viewToVertex(sample, position, x, y)) {
            auto& point = m_editPoints[static_cast<size_t>(m_draggedPointIndex)];
            point.x = x;
            point.y = y;
            emit maskPathEdited(m_editPoints, mask.closed, mask.shapeType == MaskShapeType::Bezier);
        }
        event->accept();
        return;
    }
    if (m_draggedHandlePointIndex >= 0 && m_draggedHandlePointIndex < static_cast<int>(m_editPoints.size())) {
        float x = 0.0f;
        float y = 0.0f;
        if (viewToVertex(sample, position, x, y)) {
            auto& point = m_editPoints[static_cast<size_t>(m_draggedHandlePointIndex)];
            const float dx = x - point.x;
            const float dy = y - point.y;
            float& ax = m_draggingIncomingHandle ? point.inHandleX : point.outHandleX;
            float& ay = m_draggingIncomingHandle ? point.inHandleY : point.outHandleY;
            float& bx = m_draggingIncomingHandle ? point.outHandleX : point.inHandleX;
            float& by = m_draggingIncomingHandle ? point.outHandleY : point.inHandleY;
            ax = dx;
            ay = dy;
            // smooth points keep their tangents aligned; alt breaks them
            if (!(event->modifiers() & Qt::AltModifier)) {
                const float opposite = std::hypot(bx, by);
                const float length = std::hypot(dx, dy);
                if (opposite > 1e-6f && length > 1e-6f) {
                    bx = -dx / length * opposite;
                    by = -dy / length * opposite;
                }
            }
            emit maskPathEdited(m_editPoints, mask.closed, true);
        }
        event->accept();
        return;
    }
    if (m_draggingMaskCenter) {
        const double dx = (event->position().x() - m_dragStartPos.x()) / width();
        const double dy = (event->position().y() - m_dragStartPos.y()) / height();
        emit maskTransformChanged(m_dragStartPosX + dx, m_dragStartPosY + dy,
            m_dragStartScaleX, m_dragStartScaleY, m_dragStartRotation);
        event->accept();
        return;
    }
    if (m_draggingMaskScale) {
        MaskGenerator::Sample start = sample;
        start.posX = m_dragStartPosX;
        start.posY = m_dragStartPosY;
        start.scaleX = m_dragStartScaleX;
        start.scaleY = m_dragStartScaleY;
        start.rotation = m_dragStartRotation;
        bool invertible = false;
        const QTransform inverse = maskLocalToView(start).inverted(&invertible);
        if (invertible && std::abs(m_dragScaleAnchor.x()) > 1e-6 && std::abs(m_dragScaleAnchor.y()) > 1e-6) {
            const QPointF local = inverse.map(event->position());
            double scaleX = std::clamp(m_dragStartScaleX * local.x() / m_dragScaleAnchor.x(), 0.01, 8.0);
            double scaleY = std::clamp(m_dragStartScaleY * local.y() / m_dragScaleAnchor.y(), 0.01, 8.0);
            if (event->modifiers() & Qt::ShiftModifier) {
                const double uniform = std::max(scaleX / m_dragStartScaleX, scaleY / m_dragStartScaleY);
                scaleX = std::clamp(m_dragStartScaleX * uniform, 0.01, 8.0);
                scaleY = std::clamp(m_dragStartScaleY * uniform, 0.01, 8.0);
            }
            emit maskTransformChanged(m_dragStartPosX, m_dragStartPosY, scaleX, scaleY, m_dragStartRotation);
        }
        event->accept();
        return;
    }
    if (m_draggingMaskRotate) {
        // angles are measured in mask-raster space so a stretched preview
        // still rotates the mask the way it renders
        const QSize raster = maskRasterSize(width(), height());
        const QPointF centerRaster(m_dragStartPosX * raster.width(), m_dragStartPosY * raster.height());
        const QPointF now = viewToMaskRaster(event->position()) - centerRaster;
        const QPointF start = viewToMaskRaster(m_dragStartPos) - centerRaster;
        double delta = (std::atan2(now.y(), now.x()) - std::atan2(start.y(), start.x())) * 180.0 / std::numbers::pi;
        double rotation = m_dragStartRotation + delta;
        if (event->modifiers() & Qt::ShiftModifier) rotation = std::round(rotation / 15.0) * 15.0;
        emit maskTransformChanged(m_dragStartPosX, m_dragStartPosY, m_dragStartScaleX, m_dragStartScaleY, rotation);
        event->accept();
        return;
    }
    if (m_draggingFeather) {
        const double feather = std::max(0.0, (m_featherDragTop - event->position().y()) *
            MaskGenerator::kReferenceHeight / std::max(1, height()));
        emit maskFeatherChanged(std::round(feather));
        event->accept();
        return;
    }

    // hover feedback
    const int oldHover = m_hoveredPointIndex;
    m_hoveredPointIndex = -1;
    if (mask.hasEditablePath()) {
        for (size_t i = 0; i < sample.points.size(); ++i) {
            if (QLineF(position, vertexToView(sample, sample.points[i].x, sample.points[i].y)).length() <= kVertexHitRadius) {
                m_hoveredPointIndex = static_cast<int>(i);
                break;
            }
        }
    }
    if (m_hoveredPointIndex >= 0) {
        setCursor(Qt::PointingHandCursor);
    } else if ((event->modifiers() & Qt::ControlModifier) && mask.hasEditablePath()) {
        setCursor(Qt::CrossCursor);
    } else {
        unsetCursor();
    }
    if (oldHover != m_hoveredPointIndex) update();
    QOpenGLWidget::mouseMoveEvent(event);
}

void GLWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (m_maskDrawing && m_maskDrawInProgress && event->button() == Qt::LeftButton) {
        m_maskDrawCurrent = clampToWidget(event->position(), width(), height());
        m_maskDrawInProgress = false;
        if (width() <= 0 || height() <= 0) {
            cancelMaskDrawing();
            event->accept();
            return;
        }
        if (m_maskFreehand) {
            const std::vector<MaskPoint> stroke = m_maskDrawPath;
            m_maskDrawPath = MaskPath::simplify(stroke, static_cast<float>(1.5 / std::max(width(), height())), 96);
            finishMaskPath();
        } else if (m_maskDrawingShape == MaskShapeType::Bezier || m_maskDrawingShape == MaskShapeType::Polygon) {
            MaskPoint point;
            point.x = static_cast<float>(m_maskDrawStart.x() / width());
            point.y = static_cast<float>(m_maskDrawStart.y() / height());
            const float dx = static_cast<float>((m_maskDrawCurrent.x() - m_maskDrawStart.x()) / width());
            const float dy = static_cast<float>((m_maskDrawCurrent.y() - m_maskDrawStart.y()) / height());
            // pen: dragging while placing a point creates a smooth vertex
            if (m_maskDrawingShape == MaskShapeType::Bezier &&
                QLineF(m_maskDrawStart, m_maskDrawCurrent).length() >= 3.0) {
                point.inHandleX = -dx;
                point.inHandleY = -dy;
                point.outHandleX = dx;
                point.outHandleY = dy;
            }
            m_maskDrawPath.push_back(point);
            update();
        } else {
            const QRectF rect = QRectF(m_maskDrawStart, m_maskDrawCurrent).normalized();
            const MaskShapeType shape = m_maskDrawingShape;
            cancelMaskDrawing();
            if (rect.width() >= 4.0 && rect.height() >= 4.0) {
                emit maskDrawn(shape, rect.center().x() / width(), rect.center().y() / height(),
                    rect.width() / (0.5 * width()), rect.height() / (0.5 * height()));
            } else {
                emit maskEditHint("Drag in Preview to size the new mask.");
            }
        }
        event->accept();
        return;
    }

    if (m_draggedPointIndex >= 0 || m_draggedHandlePointIndex >= 0 || m_draggingMaskCenter ||
        m_draggingMaskRotate || m_draggingMaskScale || m_draggingFeather) {
        resetMaskDragState();
        update();
        event->accept();
        return;
    }
    QOpenGLWidget::mouseReleaseEvent(event);
}

void GLWidget::mouseDoubleClickEvent(QMouseEvent* event) {
    if (m_maskDrawing) {
        if (!m_maskFreehand) finishMaskPath();
        event->accept();
        return;
    }
    if (!m_editMask && event->button() == Qt::LeftButton && width() > 0 && height() > 0) {
        emit pictureDoubleClicked(event->position());
        event->accept();
        return;
    }
    if (!m_editMask || event->button() != Qt::LeftButton || width() <= 0 || height() <= 0) {
        QOpenGLWidget::mouseDoubleClickEvent(event);
        return;
    }
    const ClipMask& mask = *m_editMask;
    const MaskGenerator::Sample sample = editMaskSample();
    const QSize raster = maskRasterSize(width(), height());
    const QPainterPath outline = maskLocalToView(sample).map(
        MaskGenerator::localPath(mask, sample, raster.width(), raster.height()));
    QPainterPathStroker stroker;
    stroker.setWidth(kSegmentHitRadius * 2.0);
    const bool onShape = outline.contains(event->position()) || stroker.createStroke(outline).contains(event->position());
    if (!mask.hasEditablePath()) {
        if (onShape) emit maskConvertToPathRequested();
        event->accept();
        return;
    }
    // double-click on the outline adds a vertex (same as ctrl-click)
    float vx = 0.0f;
    float vy = 0.0f;
    if (stroker.createStroke(outline).contains(event->position()) && viewToVertex(sample, event->position(), vx, vy)) {
        float t = 0.0f;
        const int segment = MaskPath::nearestSegment(sample.points, mask.closed, vx, vy, &t);
        std::vector<MaskPoint> edited = sample.points;
        const int index = MaskPath::insertPoint(edited, mask.closed, segment, t);
        if (index >= 0) {
            emit maskEditStarted();
            m_selectedPointIndex = index;
            emit maskVertexInserted(segment, t);
        }
    }
    event->accept();
}

bool GLWidget::event(QEvent* event) {
    // mask edits must consume delete before the timeline shortcut fires
    if (event->type() == QEvent::ShortcutOverride) {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        const int key = keyEvent->key();
        const bool editingKeys = key == Qt::Key_Delete || key == Qt::Key_Backspace ||
            key == Qt::Key_Escape || key == Qt::Key_Return || key == Qt::Key_Enter;
        const bool vertexSelected = m_editMask && m_editMask->hasEditablePath() && m_selectedPointIndex >= 0;
        if (editingKeys && keyEvent->modifiers() == Qt::NoModifier && (m_maskDrawing || vertexSelected)) {
            event->accept();
            return true;
        }
    }
    return QOpenGLWidget::event(event);
}

void GLWidget::keyPressEvent(QKeyEvent* event) {
    if (m_maskDrawing) {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
            finishMaskPath();
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Escape) {
            cancelMaskDrawing();
            event->accept();
            return;
        }
        if ((event->key() == Qt::Key_Backspace || event->key() == Qt::Key_Delete) && !m_maskDrawPath.empty()) {
            m_maskDrawPath.pop_back(); // undo the last placed point
            update();
            event->accept();
            return;
        }
    }
    if (m_editMask && m_editMask->hasEditablePath() && m_selectedPointIndex >= 0) {
        if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
            std::vector<MaskPoint> edited = editMaskSample().points;
            const int removed = m_selectedPointIndex;
            if (MaskPath::removePoint(edited, removed)) {
                emit maskEditStarted();
                m_selectedPointIndex = std::min(removed, static_cast<int>(edited.size()) - 1);
                emit maskVertexRemoved(removed);
            } else {
                emit maskEditHint("A closed mask needs at least 3 points.");
            }
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Escape) {
            m_selectedPointIndex = -1;
            update();
            event->accept();
            return;
        }
    }
    QOpenGLWidget::keyPressEvent(event);
}

void GLWidget::compileCustomPluginShader(ShaderPlugin& plugin) {
    if (plugin.compileAttempted) return;
    plugin.compileAttempted = true;
    if (plugin.sandboxed) {
        // nothing to compile here, the library already loaded the module
        plugin.isCompiled = SandboxPlugins::failure(plugin.filePath).empty();
        return;
    }

    auto program = std::make_unique<QOpenGLShaderProgram>();
    if (!program->addCacheableShaderFromSourceCode(QOpenGLShader::Vertex, vertexShaderSource)) {
        qWarning() << "Failed to compile vertex shader for plugin:" << QString::fromStdString(plugin.name)
                   << program->log();
        return;
    }
    QFile file(QString::fromStdString(plugin.filePath));
    if (file.open(QIODevice::ReadOnly)) {
        QString fragSource = file.readAll();
        // keep saved parameter names while avoiding a reserved glsl identifier
        if (fragSource.contains("uniform float active;")) {
            fragSource.replace(QRegularExpression(QStringLiteral("\\bactive\\b")), "zEffectActive");
        }
        if (!program->addCacheableShaderFromSourceCode(QOpenGLShader::Fragment, fragSource)) {
            qWarning() << "Failed to compile fragment shader for plugin:" << QString::fromStdString(plugin.name)
                       << program->log();
            return;
        }
    } else {
        qWarning() << "Failed to open developer plugin fragment shader:" << QString::fromStdString(plugin.filePath);
        return;
    }
    if (program->link()) {
        plugin.shaderProgram = program->programId();
        uniformLocations.erase(plugin.shaderProgram);
        plugin.isCompiled = true;
        program.release()->setParent(&pluginPrograms);
    } else {
        qWarning() << "Failed to link developer plugin shader:" << QString::fromStdString(plugin.name)
                   << program->log();
    }
}

// the picture so far goes through a sandboxed plugin on the cpu and comes back
// as a texture. same place in the stack as a shader, masks apply afterwards
GLuint GLWidget::runSandboxEffect(const AppliedEffect& effect, const ShaderPlugin& plugin, GLuint sourceTex,
                                  QOpenGLFramebufferObject* target, int w, int h) {
    if (!target || !passthroughShader || !passthroughShader->isLinked() || w <= 0 || h <= 0) return sourceTex;
    target->bind();
    glViewport(0, 0, w, h);
    passthroughShader->bind();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sourceTex);
    passthroughShader->setUniformValue("videoTexture", 0);
    renderQuad();
    passthroughShader->release();

    m_sandboxPixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    GLint packBuffer = 0;
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, m_sandboxPixels.data());
    glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(packBuffer));

    // parameters go by their order in the plugin's header
    std::vector<float> values;
    values.reserve(plugin.parameters.size());
    for (const auto& declared : plugin.parameters) {
        double value = declared.defaultVal;
        for (const auto& param : effect.parameters) {
            if (param.name != declared.name) continue;
            value = param.curve.getKeyframes().empty() ? param.currentVal : param.curve.evaluate(m_time);
            break;
        }
        values.push_back(static_cast<float>(value));
    }
    SandboxPlugins::Frame frame;
    frame.rgba = m_sandboxPixels.data();
    frame.width = w;
    frame.height = h;
    frame.bottomUp = true;
    // preview and export each keep their own copy of a plugin's state
    const std::string key = (effect.instanceId.empty() ? effect.pluginId : effect.instanceId) +
                            (exportTargetsActive ? "/export" : "/preview");
    std::string error;
    const bool changed = SandboxPlugins::process(plugin.filePath, key, frame, values, m_time,
                                                 exportTargetsActive ? 15000 : 1000, &error);
    if (!changed) {
        target->release();
        if (!error.empty()) {
            emit sandboxPluginStopped(QStringLiteral("%1 was switched off: it %2. Effects > Reload Plugins tries it again.")
                .arg(QString::fromStdString(plugin.name), QString::fromStdString(error)));
        }
        return sourceTex;
    }
    GLint unpackBuffer = 0;
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpackBuffer);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glBindTexture(GL_TEXTURE_2D, target->texture());
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, m_sandboxPixels.data());
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(unpackBuffer));
    target->release();
    return target->texture();
}

GLint GLWidget::uniformLocation(GLuint program, const char* name) {
    auto& locations = uniformLocations[program];
    const auto found = locations.find(name);
    if (found != locations.end()) return found->second;
    GLint location = glGetUniformLocation(program, name);
    if (location == -1 && std::strcmp(name, "active") == 0) {
        location = glGetUniformLocation(program, "zEffectActive");
    }
    locations.emplace(name, location);
    return location;
}

void GLWidget::paintStackPreview() {
    if (!passthroughShader || !passthroughShader->isLinked()) return;
    QElapsedTimer timer;
    timer.start();
    usePipelineTargets(false);
    const int w = m_stackSize.width();
    const int h = m_stackSize.height();
    if (!m_stackTexture) {
        glGenTextures(1, &m_stackTexture);
        m_stackUploaded = {};
        m_stackDirty = true;
    }
    if (m_stackDirty) {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, m_stackTexture);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        if (m_stackUploaded != m_stackSize) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, m_stackPixels.constData());
            m_stackUploaded = m_stackSize;
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, m_stackPixels.constData());
        }
        m_stackDirty = false;
    }
    presentRenderedFrame(m_stackTexture, w, h, true, false, timer);
}

void GLWidget::paintGL() {
    if (showingStackPreview()) {
        paintStackPreview();
        return;
    }
    const QSize size = previewRenderSize();
    renderPipeline(size.width(), size.height(), true, false);
}

void GLWidget::renderPipeline(int w, int h, bool toScreen, bool isExport) {
    if (!passthroughShader || !passthroughShader->isLinked()) return;

    QElapsedTimer renderTimer;
    renderTimer.start();

    if (w <= 0) w = width();
    if (h <= 0) h = height();
    // only paintGL renders to the screen; the off-screen renders are exports
    usePipelineTargets(!toScreen);
    allocateFBOs(w, h);
    releaseRetiredUnderlays();
    // only an untransformed, full-frame layer may bypass the compositor
    const GLuint currentTex = (m_underlays.empty() && m_overlays.empty() && topLayerPassesThrough(w, h))
        ? renderLayerChain(w, h)
        : renderCompositeStack(w, h, !toScreen);
    presentRenderedFrame(currentTex, w, h, toScreen, isExport, renderTimer);
}

const std::vector<uint8_t>& GLWidget::selectionRaster(uint64_t signature, int width, int height,
        const std::vector<MaskGenerator::Use>& uses, double time, double pixelScale) {
    auto cached = m_maskRasterCache.find(signature);
    if (cached == m_maskRasterCache.end()) {
        if (m_maskRasterCache.size() >= 16) m_maskRasterCache.clear();
        cached = m_maskRasterCache.emplace(signature, MaskGenerator::renderSelection(
            width, height, uses, time, pixelScale)).first;
    }
    return cached->second;
}

static bool usesSourceHistory(const std::string& id) {
    return id == "feedback_xor" || id == "xor_gate" || id == "fpv_analog_feed";
}

static bool filtersSourcePixels(const AppliedEffect& effect) {
    return effect.pluginId == "optical_smear" || BuiltinEffects::isTemporalLogic(effect.pluginId);
}

void GLWidget::applyTemporalLogic(std::vector<uint8_t>& pixels, const DecodedVideoFrame& frame,
                                  const std::vector<uint8_t>& previous) {
    const int w = frame.width, h = frame.height;
    const double scale = h / MaskGenerator::kReferenceHeight;
    std::vector<uint8_t> before;
    for (size_t i = 0; i < activeEffects.size(); ++i) {
        const auto& effect = activeEffects[i];
        if (!filtersSourcePixels(effect)) continue;
        const auto value = [&](size_t k, double fallback) {
            if (k >= effect.parameters.size()) return fallback;
            const auto& p = effect.parameters[k];
            return p.curve.getKeyframes().empty() ? p.currentVal : p.curve.evaluate(m_time);
        };
        const bool smear = effect.pluginId == "optical_smear";
        const double amount = smear ? value(0, 0.25) : value(1, 1.0);
        if (amount <= 0.0 && !smear) continue;
        const bool layer = i >= m_layerEffectStart;
        const auto uses = MaskGenerator::effectUses(layer ? m_layerMasks : m_clipMasks, effect.maskRefs);
        const double time = layer ? m_layerMaskTime : m_clipMaskLocalTime;
        const auto signature = MaskGenerator::selectionSignature(w, h, uses, time, scale);
        const auto* tracked = !layer && m_maskEnabled && !signature
            ? EffectMasks::findRef(effect, EffectMasks::kTrackedSubjects) : nullptr;
        const auto* matte = signature ? &selectionRaster(signature, w, h, uses, time, scale)
                                     : (tracked ? &pendingMask : nullptr);
        const bool invert = tracked && tracked->outside != m_maskInverted;
        const int mw = tracked ? pendingMaskW : w, mh = tracked ? pendingMaskH : h;
        if (matte && (mw <= 0 || mh <= 0 || matte->size() != size_t(mw) * mh)) {
            if (!invert) continue;
            matte = nullptr;
        }
        if (matte) before = pixels;
        const double bits = value(0, effect.pluginId == "cpu_and" ? 1.0 : 0.5);
        if (smear) {
            auto& history = m_sourceHistory[exportTargetsActive ? 1 : 0].smears[effect.instanceId];
            if (!history.prior.empty()) {
                CpuEffects::blendWithPreviousFrame(pixels, history.prior, amount, value(1, 0.1), value(2, 0.25), value(3, 0.2));
            }
            history.current = pixels;
        } else if (effect.pluginId == "cpu_xor") CpuEffects::cpuXorWithPreviousFrame(pixels, previous, bits, amount);
        else if (effect.pluginId == "cpu_or") CpuEffects::cpuOrWithPreviousFrame(pixels, previous, bits, amount);
        else if (effect.pluginId == "cpu_and") CpuEffects::cpuAndWithPreviousFrame(pixels, previous, bits, amount);
        else if (effect.pluginId == "cpu_xnor") CpuEffects::cpuXnorWithPreviousFrame(pixels, previous, bits, amount);
        else CpuEffects::cpuNandWithPreviousFrame(pixels, previous, bits, amount);
        if (!matte) continue;
        // painter masks are top-down. detector masks and source pixels are bottom-up
        Parallel::forRanges(size_t(h), size_t(w) * 3, [&](size_t start, size_t end) {
            for (size_t y = start; y < end; ++y) {
                const size_t row = tracked ? ((2 * y + 1) * mh) / (2 * h) : h - y - 1;
                for (int x = 0; x < w; ++x) {
                    const size_t col = mw == w ? size_t(x) : (size_t(2 * x + 1) * mw) / (2 * w);
                    int weight = (*matte)[row * mw + col];
                    if (invert) weight = 255 - weight;
                    if (weight == 255) continue;
                    const auto offset = (y * w + x) * 3;
                    for (int c = 0; c < 3; ++c) {
                        const auto k = offset + c;
                        pixels[k] = uint8_t((pixels[k] * weight + before[k] * (255 - weight) + 127) / 255);
                    }
                }
            }
        }, 8);
    }
}

void GLWidget::prepareSourceEffects(const DecodedVideoFrame& frame, bool cpuLogic, bool usePreviousTexture) {
    auto& state = m_sourceHistory[exportTargetsActive ? 1 : 0];
    if (frame.width <= 0 || frame.height <= 0 || frame.rgbData.size() != size_t(frame.width) * frame.height * 3) {
        state = {};
        return;
    }
    if (state.last && (state.sourceId != m_sourceId || state.last->width != frame.width ||
            state.last->height != frame.height || m_time < state.time - 1e-6 || m_time - state.time > 0.25)) {
        state = {};
    }
    std::erase_if(state.smears, [&](const auto& entry) {
        return std::none_of(activeEffects.begin(), activeEffects.end(), [&](const auto& effect) {
            return effect.pluginId == "optical_smear" && effect.instanceId == entry.first;
        });
    });
    // repainting one pts must not advance the feedback used by this layer
    if (!state.last || std::abs(state.last->timestamp - frame.timestamp) > 1e-7) {
        for (auto& [id, smear] : state.smears) {
            smear.prior.swap(smear.current);
            smear.current.clear();
        }
        state.previous = std::move(state.last);
        state.last = sharedCurrentFrame ? sharedCurrentFrame : std::make_shared<DecodedVideoFrame>(frame);
    }
    state.time = m_time;
    state.sourceId = m_sourceId;
    const auto& previous = state.previous ? state.previous->rgbData : frame.rgbData;
    if (usePreviousTexture) {
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, videoTexture2);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, frame.width, frame.height, 0, GL_RGB, GL_UNSIGNED_BYTE, previous.data());
        glActiveTexture(GL_TEXTURE0);
    }
    if (cpuLogic) {
        auto pixels = frame.rgbData;
        applyTemporalLogic(pixels, frame, previous);
        uploadPrimaryVideoTexture(frame, pixels.data());
    } else if (hasNewFrame || m_uploadedLogic) {
        uploadPrimaryVideoTexture(frame);
    }
    m_uploadedLogic = cpuLogic;
}

// the active layer may be an underlay swapped in by renderCompositeStack
GLuint GLWidget::renderLayerChain(int w, int h) {
    const bool hasDetectionMask = pendingMaskW > 0 && pendingMaskH > 0 &&
        pendingMask.size() == size_t(pendingMaskW) * pendingMaskH;
    glDisable(GL_BLEND);

    const bool cpuLogic = std::any_of(activeEffects.begin(), activeEffects.end(), filtersSourcePixels);
    const bool sourceTexture = !isTransitioning && std::any_of(activeEffects.begin(), activeEffects.end(),
        [](const AppliedEffect& e) { return usesSourceHistory(e.pluginId); });
    if (isTransitioning || (!cpuLogic && !sourceTexture)) m_sourceHistory[exportTargetsActive ? 1 : 0] = {};
    if (hasNewFrame || (!isTransitioning && (cpuLogic || sourceTexture || m_uploadedLogic))) {
        std::lock_guard<std::mutex> lock(m_frameMutex);
        if (!isTransitioning) {
            const DecodedVideoFrame& uploaded = sharedCurrentFrame ? *sharedCurrentFrame : currentFrame;
            if (cpuLogic || sourceTexture) prepareSourceEffects(uploaded, cpuLogic, sourceTexture);
            else {
                uploadPrimaryVideoTexture(uploaded);
                m_uploadedLogic = false;
            }
            m_displayedSourceTimestamp = uploaded.rgbData.empty()
                ? std::numeric_limits<double>::quiet_NaN() : uploaded.timestamp;
            const size_t rgbBytes = static_cast<size_t>(uploaded.width) * static_cast<size_t>(uploaded.height) * 3;
            hasBaseTexture = rgbBytes > 0 && uploaded.baseRgb.size() == rgbBytes;
            if (hasBaseTexture) {
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, baseTexture);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, uploaded.width, uploaded.height, 0, GL_RGB, GL_UNSIGNED_BYTE, uploaded.baseRgb.data());
            }
        } else {
            hasBaseTexture = false;
            if (!transitionFrame1.rgbData.empty()) {
                uploadPrimaryVideoTexture(transitionFrame1);
            }
            m_displayedSourceTimestamp = transitionFrame1.rgbData.empty()
                ? std::numeric_limits<double>::quiet_NaN() : transitionFrame1.timestamp;
            if (!transitionFrame2.rgbData.empty()) {
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glActiveTexture(GL_TEXTURE1);
                glBindTexture(GL_TEXTURE_2D, videoTexture2);
                const bool hasAlpha = transitionFrame2.hasAlpha && !transitionFrame2.alphaData.empty() && transitionFrame2.alphaData.size() == static_cast<size_t>(transitionFrame2.width) * static_cast<size_t>(transitionFrame2.height);
                if (hasAlpha) {
                    const auto rgbaData = packStraightRgba(transitionFrame2, transitionFrame2.rgbData.data(),
                                                           m_topComposite.secondPremultiplied);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, transitionFrame2.width, transitionFrame2.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgbaData.data());
                } else {
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, transitionFrame2.width, transitionFrame2.height, 0, GL_RGB, GL_UNSIGNED_BYTE, transitionFrame2.rgbData.data());
                }
            }
        }
        hasNewFrame = false;
    }

    auto bindRichUniforms = [&](GLuint prog) {
        GLint timeLoc = uniformLocation(prog, "time");
        if (timeLoc != -1) glUniform1f(timeLoc, (float)m_time);

        GLint resLoc = uniformLocation(prog, "resolution");
        if (resLoc != -1) glUniform2f(resLoc, (float)w, (float)h);

        GLint aspectLoc = uniformLocation(prog, "aspect");
        if (aspectLoc != -1) glUniform1f(aspectLoc, (float)w / std::max(1.0f, (float)h));

        GLint frameLoc = uniformLocation(prog, "frameIndex");
        if (frameLoc != -1) glUniform1i(frameLoc, (int)(m_time * 30.0));

        GLint fpsLoc = uniformLocation(prog, "fps");
        if (fpsLoc != -1) glUniform1f(fpsLoc, 30.0f);

        // the mouse in the picture (the widget), whatever size renders
        QPoint pt = mapFromGlobal(QCursor::pos());
        float normMouseX = (float)pt.x() / std::max(1.0f, (float)width());
        float normMouseY = (float)(height() - pt.y()) / std::max(1.0f, (float)height());
        bool isMouseDown = (QApplication::mouseButtons() & Qt::LeftButton);

        GLint mouseLoc = uniformLocation(prog, "mouse");
        if (mouseLoc != -1) glUniform2f(mouseLoc, normMouseX, normMouseY);

        GLint mouseXLoc = uniformLocation(prog, "mouseX");
        if (mouseXLoc != -1) glUniform1f(mouseXLoc, normMouseX);

        GLint mouseYLoc = uniformLocation(prog, "mouseY");
        if (mouseYLoc != -1) glUniform1f(mouseYLoc, normMouseY);

        GLint mousePressLoc = uniformLocation(prog, "mousePressed");
        if (mousePressLoc != -1) glUniform1i(mousePressLoc, isMouseDown ? 1 : 0);

        float b = AudioEngine::instance().getBass();
        float m = AudioEngine::instance().getMid();
        float t = AudioEngine::instance().getHigh();

        GLint bassLoc = uniformLocation(prog, "audioBass");
        if (bassLoc != -1) glUniform1f(bassLoc, b);
        GLint midLoc = uniformLocation(prog, "audioMid");
        if (midLoc != -1) glUniform1f(midLoc, m);
        GLint trebleLoc = uniformLocation(prog, "audioTreble");
        if (trebleLoc != -1) glUniform1f(trebleLoc, t);
        GLint volLoc = uniformLocation(prog, "audioVolume");
        if (volLoc != -1) glUniform1f(volLoc, (b + m + t) / 3.0f);
    };

    GLuint currentTex = videoTexture;
    QOpenGLFramebufferObject* readFbo = fboPing;
    QOpenGLFramebufferObject* writeFbo = fboPong;

    if (isTransitioning) {
        ShaderPlugin* plugin = PluginManager::instance().findPlugin(currentTransitionPlugin);
        if (plugin && !plugin->codecTransition) {
            compileCustomPluginShader(*plugin);
            if (plugin->isCompiled && plugin->shaderProgram > 0) {
                writeFbo->bind();
                glViewport(0, 0, w, h);
                glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
                glClear(GL_COLOR_BUFFER_BIT);

                glUseProgram(plugin->shaderProgram);

                GLint videoTexLoc = uniformLocation(plugin->shaderProgram, "videoTexture");
                glUniform1i(videoTexLoc, 0);
                GLint videoTex2Loc = uniformLocation(plugin->shaderProgram, "videoTexture2");
                glUniform1i(videoTex2Loc, 1);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, videoTexture);
                glActiveTexture(GL_TEXTURE1);
                glBindTexture(GL_TEXTURE_2D, videoTexture2);

                // temporal transitions read the previous output frame
                const GLint feedbackLoc = uniformLocation(plugin->shaderProgram, "feedbackTexture");
                if (feedbackLoc != -1 && fboFeedback) {
                    glActiveTexture(GL_TEXTURE2);
                    glBindTexture(GL_TEXTURE_2D, fboFeedback->texture());
                    glUniform1i(feedbackLoc, 2);
                }

                GLint progressLoc = uniformLocation(plugin->shaderProgram, "progress");
                if (progressLoc != -1) glUniform1f(progressLoc, (float)transitionProgress);

                bindRichUniforms(plugin->shaderProgram);
                for (const auto& [name, value] : transitionUniforms) {
                    if (name == "progress") continue; // driven by the timeline, never a user value
                    const GLint loc = uniformLocation(plugin->shaderProgram, name.c_str());
                    if (loc != -1) glUniform1f(loc, value);
                }

                renderQuad();

                glUseProgram(0);
                writeFbo->release();

                currentTex = writeFbo->texture();
                std::swap(readFbo, writeFbo);
            }
        }
    }

    // three scratch targets guarantee a pass never writes a texture it samples
    auto pickScratchFbo = [&](GLuint avoidA, GLuint avoidB = 0) {
        for (QOpenGLFramebufferObject* candidate : { fboPing, fboPong, fboMask }) {
            if (candidate->texture() != avoidA && candidate->texture() != avoidB) return candidate;
        }
        return fboPing;
    };

    // keep mask geometry in source aspect ratio at every output size
    const QSize maskRaster = maskRasterSize(w, h);
    const int maskW = maskRaster.width();
    const int maskH = maskRaster.height();
    const double maskPixelScale = maskH / MaskGenerator::kReferenceHeight;

    bool anyEffectApplied = false;
    if (hasBaseTexture && !isTransitioning && !m_decoderEffects.empty() &&
        maskCompositeShader && maskCompositeShader->isLinked()) {
        // mask baked decoder effects by blending the untouched source back in
        for (size_t index = 0; index < m_decoderEffects.size(); ++index) {
            const bool layerEffect = index >= m_decoderLayerEffectStart;
            const auto uses = MaskGenerator::effectUses(layerEffect ? m_layerMasks : m_clipMasks,
                m_decoderEffects[index].maskRefs);
            const double usesTime = layerEffect ? m_layerMaskTime : m_clipMaskLocalTime;
            const uint64_t sig = MaskGenerator::selectionSignature(maskW, maskH, uses, usesTime, maskPixelScale);
            if (sig == 0) continue;
            if (m_uploadedMaskSignature != sig) {
                uploadMaskPixels(selectionRaster(sig, maskW, maskH,
                    uses, usesTime, maskPixelScale), maskW, maskH, true);
                m_uploadedMaskSignature = hasMaskTexture ? sig : 0;
            }
            if (!hasMaskTexture) break;
            QOpenGLFramebufferObject* gateFbo = pickScratchFbo(currentTex);
            gateFbo->bind();
            glViewport(0, 0, w, h);
            maskCompositeShader->bind();
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, baseTexture);
            maskCompositeShader->setUniformValue("sourceTexture", 0);
            glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, currentTex);
            maskCompositeShader->setUniformValue("effectedTexture", 1);
            glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, maskTexture);
            maskCompositeShader->setUniformValue("maskTexture", 2);
            maskCompositeShader->setUniformValue("invertMask", 0.0f);
            renderQuad();
            maskCompositeShader->release();
            gateFbo->release();
            currentTex = gateFbo->texture();
            break;
        }
    }
    for (const AppliedEffect& eff : activeEffects) {
        if (filtersSourcePixels(eff)) continue;
        ShaderPlugin* plugin = PluginManager::instance().findPlugin(eff.pluginId);
        if (plugin) {
            compileCustomPluginShader(*plugin);
            if (plugin->isCompiled && (plugin->shaderProgram > 0 || plugin->sandboxed)) {
                // layer masks use timeline time; clip masks use content time
                const bool layerEffect = static_cast<size_t>(&eff - activeEffects.data()) >= m_layerEffectStart;
                const auto effectMaskUses = MaskGenerator::effectUses(layerEffect ? m_layerMasks : m_clipMasks,
                    eff.maskRefs);
                const double effectMaskTime = layerEffect ? m_layerMaskTime : m_clipMaskLocalTime;
                const uint64_t maskSignature = MaskGenerator::selectionSignature(
                    maskW, maskH, effectMaskUses, effectMaskTime, maskPixelScale);
                bool hasClipMask = maskSignature != 0;
                if (hasClipMask) {
                    if (m_uploadedMaskSignature != maskSignature) {
                        uploadMaskPixels(selectionRaster(maskSignature, maskW, maskH,
                            effectMaskUses, effectMaskTime, maskPixelScale), maskW, maskH, true);
                        m_uploadedMaskSignature = hasMaskTexture ? maskSignature : 0;
                    }
                    hasClipMask = hasMaskTexture;
                }
                // the clip's tracked-subject (detection) mask limits effects that
                // reference it, unless one of their own masks already does
                const EffectMaskRef* trackedRef = EffectMasks::findRef(eff, EffectMasks::kTrackedSubjects);
                const bool effectHasDetectionMask = !layerEffect && m_maskEnabled && trackedRef;
                if (!hasClipMask && effectHasDetectionMask) {
                    if (hasDetectionMask) uploadMaskPixels(pendingMask, pendingMaskW, pendingMaskH);
                    else uploadMaskPixels({0}, 1, 1);
                }
                const bool effectMaskEnabled = hasClipMask || effectHasDetectionMask;
                const bool detectionOutside = m_maskInverted != (trackedRef && trackedRef->outside);
                const float effectMaskInverted = hasClipMask ? 0.0f : (detectionOutside ? 1.0f : 0.0f);

                const GLuint sourceTex = currentTex;
                // videoTexture is the previous pass; originalTexture stays fixed across passes
                const int passes = plugin->sandboxed ? 0 : std::clamp(plugin->passes, 1, 8);
                bool pluginAppliesMask = false;
                if (plugin->sandboxed) {
                    currentTex = runSandboxEffect(eff, *plugin, sourceTex, pickScratchFbo(sourceTex), w, h);
                }
                for (int pass = 0; pass < passes; ++pass) {
                writeFbo = pickScratchFbo(sourceTex, pass > 0 ? currentTex : 0);
                writeFbo->bind();
                glViewport(0, 0, w, h);
                glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
                glClear(GL_COLOR_BUFFER_BIT);

                glUseProgram(plugin->shaderProgram);

                bindRichUniforms(plugin->shaderProgram);

                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, currentTex);
                GLint videoTexLoc = uniformLocation(plugin->shaderProgram, "videoTexture");
                if (videoTexLoc != -1) glUniform1i(videoTexLoc, 0);
                GLint currentTexLoc = uniformLocation(plugin->shaderProgram, "currentTexture");
                if (currentTexLoc != -1) glUniform1i(currentTexLoc, 0);

                glActiveTexture(GL_TEXTURE1);
                glBindTexture(GL_TEXTURE_2D, sourceTexture && usesSourceHistory(eff.pluginId)
                    ? videoTexture2 : fboFeedback->texture());
                GLint feedbackTexLoc = uniformLocation(plugin->shaderProgram, "feedbackTexture");
                if (feedbackTexLoc != -1) glUniform1i(feedbackTexLoc, 1);
                GLint blendTexLoc = uniformLocation(plugin->shaderProgram, "blendTexture");
                if (blendTexLoc != -1) glUniform1i(blendTexLoc, 1);

                glActiveTexture(GL_TEXTURE2);
                glBindTexture(GL_TEXTURE_2D, maskTexture);
                GLint maskTexLoc = uniformLocation(plugin->shaderProgram, "maskTexture");
                if (maskTexLoc != -1) glUniform1i(maskTexLoc, 2);
                GLint hasMaskLoc = uniformLocation(plugin->shaderProgram, "hasMask");
                if (hasMaskLoc != -1) glUniform1i(hasMaskLoc, effectMaskEnabled ? 1 : 0);
                // a shader sampling its own mask must not be masked twice
                pluginAppliesMask = maskTexLoc != -1;
                GLint invertMaskLoc = uniformLocation(plugin->shaderProgram, "invertMask");
                if (invertMaskLoc != -1) glUniform1f(invertMaskLoc, effectMaskEnabled ? effectMaskInverted : 0.0f);

                glActiveTexture(GL_TEXTURE3);
                glBindTexture(GL_TEXTURE_2D, sourceTex);
                const GLint originalLoc = uniformLocation(plugin->shaderProgram, "originalTexture");
                if (originalLoc != -1) glUniform1i(originalLoc, 3);
                const GLint passLoc = uniformLocation(plugin->shaderProgram, "passIndex");
                if (passLoc != -1) glUniform1i(passLoc, pass);
                const GLint passCountLoc = uniformLocation(plugin->shaderProgram, "passCount");
                if (passCountLoc != -1) glUniform1i(passCountLoc, passes);
                // apply lut: the effect's .cube as a 3d texture (identity without one)
                const GLint lutLoc = uniformLocation(plugin->shaderProgram, "lutTexture");
                if (lutLoc != -1) {
                    const LutTexture* lut = eff.resource.empty() ? nullptr : lutTexture(eff.resource);
                    glActiveTexture(GL_TEXTURE4);
                    glBindTexture(GL_TEXTURE_3D, lut ? lut->texture : 0);
                    glUniform1i(lutLoc, 4);
                    const GLint hasLutLoc = uniformLocation(plugin->shaderProgram, "hasLut");
                    if (hasLutLoc != -1) glUniform1i(hasLutLoc, lut ? 1 : 0);
                    const GLint sizeLoc = uniformLocation(plugin->shaderProgram, "lutSize");
                    if (sizeLoc != -1) glUniform1f(sizeLoc, lut ? static_cast<float>(lut->size) : 0.0f);
                    const GLint minLoc = uniformLocation(plugin->shaderProgram, "lutDomainMin");
                    if (minLoc != -1) glUniform3f(minLoc, lut ? lut->domainMin[0] : 0.0f, lut ? lut->domainMin[1] : 0.0f, lut ? lut->domainMin[2] : 0.0f);
                    const GLint maxLoc = uniformLocation(plugin->shaderProgram, "lutDomainMax");
                    if (maxLoc != -1) glUniform3f(maxLoc, lut ? lut->domainMax[0] : 1.0f, lut ? lut->domainMax[1] : 1.0f, lut ? lut->domainMax[2] : 1.0f);
                }
                glActiveTexture(GL_TEXTURE0);

                for (const auto& param : eff.parameters) {
                    GLint paramLoc = uniformLocation(plugin->shaderProgram, param.name.c_str());
                    if (paramLoc != -1) {
                        double paramVal = param.curve.getKeyframes().empty() ? param.currentVal : param.curve.evaluate(m_time);
                        glUniform1f(paramLoc, (float)paramVal);
                    }
                }

                renderQuad();

                glUseProgram(0);
                if (lutLoc != -1) {
                    glActiveTexture(GL_TEXTURE4);
                    glBindTexture(GL_TEXTURE_3D, 0);
                    glActiveTexture(GL_TEXTURE0);
                }
                writeFbo->release();
                currentTex = writeFbo->texture();
                }

                anyEffectApplied = true;

                if (effectMaskEnabled && hasMaskTexture && !pluginAppliesMask &&
                    maskCompositeShader && maskCompositeShader->isLinked()) {
                    QOpenGLFramebufferObject* compositeFbo = pickScratchFbo(sourceTex, currentTex);
                    compositeFbo->bind();
                    glViewport(0, 0, w, h);
                    maskCompositeShader->bind();
                    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, sourceTex);
                    maskCompositeShader->setUniformValue("sourceTexture", 0);
                    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, currentTex);
                    maskCompositeShader->setUniformValue("effectedTexture", 1);
                    glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, maskTexture);
                    maskCompositeShader->setUniformValue("maskTexture", 2);
                    maskCompositeShader->setUniformValue("invertMask", effectMaskInverted);
                    renderQuad();
                    maskCompositeShader->release();
                    compositeFbo->release();
                    currentTex = compositeFbo->texture();
                }
            }
        }
    }
    // restore source alpha once because custom shaders may output opaque pixels
    if (anyEffectApplied && lastFrameHasAlpha && alphaGuardShader && alphaGuardShader->isLinked()) {
        writeFbo = pickScratchFbo(currentTex);
        writeFbo->bind();
        glViewport(0, 0, w, h);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        alphaGuardShader->bind();
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, videoTexture);
        alphaGuardShader->setUniformValue("sourceTexture", 0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, currentTex);
        alphaGuardShader->setUniformValue("effectedTexture", 1);
        renderQuad();
        alphaGuardShader->release();
        writeFbo->release();
        currentTex = writeFbo->texture();
    }

    // apply clip and then layer cutouts to alpha after effects
    const auto applyAlphaMasks = [&](const std::vector<ClipMask>& masks, double maskTime) {
        if (isTransitioning || !clipAlphaMaskShader || !clipAlphaMaskShader->isLinked()) return;
        const auto alphaUses = MaskGenerator::clipUses(masks);
        const uint64_t alphaSig = MaskGenerator::selectionSignature(maskW, maskH, alphaUses, maskTime, maskPixelScale);
        if (alphaSig == 0) return;
        if (m_uploadedMaskSignature != alphaSig) {
            uploadMaskPixels(selectionRaster(alphaSig, maskW, maskH,
                alphaUses, maskTime, maskPixelScale), maskW, maskH, true);
            m_uploadedMaskSignature = hasMaskTexture ? alphaSig : 0;
        }
        if (!hasMaskTexture) return;
        writeFbo = pickScratchFbo(currentTex);
        writeFbo->bind();
        glViewport(0, 0, w, h);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        clipAlphaMaskShader->bind();
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, currentTex);
        clipAlphaMaskShader->setUniformValue("sourceTexture", 0);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, maskTexture);
        clipAlphaMaskShader->setUniformValue("maskTexture", 2);
        renderQuad();
        clipAlphaMaskShader->release();
        writeFbo->release();
        currentTex = writeFbo->texture();
    };
    applyAlphaMasks(m_clipMasks, m_clipMaskLocalTime);
    applyAlphaMasks(m_layerMasks, m_layerMaskTime);

    if (fboFeedback && passthroughShader && passthroughShader->isLinked()) {
        fboFeedback->bind();
        glViewport(0, 0, w, h);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        passthroughShader->bind();
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, currentTex);
        passthroughShader->setUniformValue("videoTexture", 0);
        renderQuad();
        passthroughShader->release();
        fboFeedback->release();
    }
    return currentTex;
}

void GLWidget::presentRenderedFrame(GLuint currentTex, int w, int h, bool toScreen, bool isExport,
                                    const QElapsedTimer& renderTimer) {
    if (toScreen) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebufferObject());
        // the whole widget, in device pixels: the rendered picture (possibly
        // smaller, see previewRenderSize) is scaled to it
        const qreal pixelRatio = devicePixelRatioF();
        glViewport(0, 0, static_cast<GLsizei>(std::lround(width() * pixelRatio)),
                   static_cast<GLsizei>(std::lround(height() * pixelRatio)));
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        if (transparencyGridShader && transparencyGridShader->isLinked()) {
            glDisable(GL_BLEND);
            transparencyGridShader->bind();
            renderQuad();
            transparencyGridShader->release();
            glEnable(GL_BLEND);
        }

        passthroughShader->bind();
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, currentTex);
        passthroughShader->setUniformValue("videoTexture", 0);
        renderQuad();
        passthroughShader->release();

        m_lastRenderTimeMs = renderTimer.nsecsElapsed() / 1.0e6;
        m_renderTimeHistory.add(m_lastRenderTimeMs);

        frameCount++;
        if (fpsTimer.elapsed() >= 500) {
            currentFps = frameCount / (fpsTimer.elapsed() / 1000.0);
            frameCount = 0;
            fpsTimer.restart();
        }
        if (showOverlay && overlayLabel) {
            size_t cacheCount = VideoEngine::instance().getCacheFrameCount();
            size_t cacheBytes = VideoEngine::instance().getCacheByteSize();
            overlayLabel->setText(QString("Paints/s: %1\nRender: %2 ms (Avg: %3 ms)\nRes: %4x%5\nCache: %6 f (%7 MB)")
                .arg(currentFps, 0, 'f', 1)
                .arg(m_lastRenderTimeMs, 0, 'f', 1)
                .arg(getAvgRenderTimeMs(), 0, 'f', 1)
                .arg(lastFrameWidth)
                .arg(lastFrameHeight)
                .arg(cacheCount)
                .arg(cacheBytes / (1024 * 1024)));
            overlayLabel->adjustSize();
        }
        if (m_presentObserver) m_presentObserver(m_displayedSourceTimestamp, m_time);
        ++m_presentedFrames;
    }

    if (isExport && exportFbo) {
        exportFbo->bind();
        glViewport(0, 0, w, h);
        glDisable(GL_BLEND);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        auto* blitShader = (exportBlitShader && exportBlitShader->isLinked()) ? exportBlitShader : passthroughShader;
        blitShader->bind();
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, currentTex);
        blitShader->setUniformValue("videoTexture", 0);
        renderQuad();
        blitShader->release();
        exportFbo->release();
    }

    renderedTexture = currentTex;
}

void GLWidget::setUnderlays(std::vector<UnderlayLayer> layers) {
    {
        std::lock_guard<std::mutex> lock(m_frameMutex);
        assignLayerSlots(m_underlays, std::move(layers));
    }
    update();
}

void GLWidget::setOverlays(std::vector<UnderlayLayer> layers) {
    {
        std::lock_guard<std::mutex> lock(m_frameMutex);
        assignLayerSlots(m_overlays, std::move(layers));
    }
    update();
}

// hold m_frameMutex. reuse each layer's slot to retain feedback history
void GLWidget::assignLayerSlots(std::vector<std::unique_ptr<UnderlaySlot>>& slotList, std::vector<UnderlayLayer> layers) {
    const auto assign = [](UnderlaySlot& slot, UnderlayLayer&& layer) {
        const auto& previous = slot.layer;
        if (layer.transition || previous.transition || previous.frame != layer.frame ||
            previous.composite.premultiplied != layer.composite.premultiplied) {
            slot.hasNewFrame = true;
        }
        if (previous.subjects != layer.subjects) slot.subjectPixels.clear();
        slot.layer = std::move(layer);
    };
    const bool sameOrder = slotList.size() == layers.size() &&
        std::equal(slotList.begin(), slotList.end(), layers.begin(), [](const auto& slot, const UnderlayLayer& layer) {
            return !layer.key.empty() && slot->layer.key == layer.key;
        });
    if (sameOrder) {
        for (size_t i = 0; i < layers.size(); ++i) assign(*slotList[i], std::move(layers[i]));
        return;
    }

    std::vector<std::unique_ptr<UnderlaySlot>> next;
    next.reserve(layers.size());
    for (UnderlayLayer& layer : layers) {
        std::unique_ptr<UnderlaySlot> slot;
        for (auto& existing : slotList) {
            if (existing && !layer.key.empty() && existing->layer.key == layer.key) {
                slot = std::move(existing);
                break;
            }
        }
        if (!slot) slot = std::make_unique<UnderlaySlot>();
        assign(*slot, std::move(layer));
        next.push_back(std::move(slot));
    }
    for (auto& unused : slotList) {
        if (unused) m_retiredUnderlays.push_back(std::move(unused));
    }
    slotList = std::move(next);
}

void GLWidget::setTopComposite(const LayerComposite& composite) {
    if (m_topComposite.premultiplied != composite.premultiplied) hasNewFrame = true;
    m_topComposite = composite;
    update();
}

QSizeF GLWidget::LayerComposite::fittedSize(QSize canvas) const {
    if (sourceWidth <= 0 || sourceHeight <= 0 || canvas.isEmpty()) return canvas;
    const double source = double(sourceWidth) / sourceHeight;
    const double frame = double(canvas.width()) / canvas.height();
    if (std::abs(source - frame) <= 0.01 * frame) return canvas;
    if (source > frame) return {double(canvas.width()), canvas.width() / source};
    return {canvas.height() * source, double(canvas.height())};
}

bool GLWidget::LayerComposite::fillsCanvas(QSize canvas) const {
    const auto& t = transform;
    if (canvas.isEmpty() || sourceWidth <= 0 || sourceHeight <= 0 || t.blend != BlendMode::Normal ||
        t.opacity < 1.0 || t.scaleX <= 0.0 || t.scaleY <= 0.0) return false;
    const auto fit = fittedSize(canvas);
    if (t.isIdentity()) return fit == QSizeF(canvas);
    const double w = fit.width() * t.scaleX;
    const double h = fit.height() * t.scaleY;
    const double angle = t.rotation * 3.14159265358979323846 / 180.0;
    const double c = std::cos(angle), s = std::sin(angle);
    // inverse of the compositor transform. the four outer corners bound every pixel footprint
    for (double y : {0.0, 1.0}) {
        for (double x : {0.0, 1.0}) {
            const double dx = (x - t.positionX) * canvas.width();
            const double dy = (y - t.positionY) * canvas.height();
            const double u = w * t.anchorX + c * dx + s * dy;
            const double v = h * t.anchorY - s * dx + c * dy;
            if (!(u >= 0.0 && u <= w && v >= 0.0 && v <= h)) return false;
        }
    }
    return true;
}

bool GLWidget::topLayerPassesThrough(int w, int h) const {
    return m_topComposite.transform.isIdentity() && m_topComposite.fittedSize({w, h}) == QSizeF(w, h);
}

void GLWidget::prepareUnderlayGL(UnderlaySlot& slot, int w, int h, bool forExport) {
    if (!slot.videoTexture) {
        GLuint textures[3] = {0, 0, 0};
        glGenTextures(3, textures);
        for (GLuint texture : textures) {
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        const unsigned char blackPixel[4] = {0, 0, 0, 255};
        glBindTexture(GL_TEXTURE_2D, textures[1]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, blackPixel);
        slot.videoTexture = textures[0];
        slot.videoTexture2 = textures[1];
        slot.baseTexture = textures[2];
        slot.lastFrameWidth = 0;
        slot.lastFrameHeight = 0;
        slot.lastFrameHasAlpha = false;
        slot.hasNewFrame = true;
    }
    QOpenGLFramebufferObject*& feedback = slot.feedback[forExport ? 1 : 0];
    if (!feedback || feedback->width() != w || feedback->height() != h) {
        delete feedback;
        QOpenGLFramebufferObjectFormat format;
        format.setAttachment(QOpenGLFramebufferObject::NoAttachment);
        format.setInternalTextureFormat(GL_RGBA);
        feedback = new QOpenGLFramebufferObject(w, h, format);
        feedback->bind();
        glViewport(0, 0, w, h);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        feedback->release();
    }
    slot.currentFeedback = feedback;
}

void GLWidget::swapUnderlayState(UnderlaySlot& slot) {
    std::lock_guard<std::mutex> lock(m_frameMutex);
    std::swap(hasNewFrame, slot.hasNewFrame);
    std::swap(sharedCurrentFrame, slot.layer.frame);
    std::swap(currentFrame, slot.plainFrame);
    std::swap(isTransitioning, slot.layer.transition);
    std::swap(transitionFrame1, slot.layer.transitionA);
    std::swap(transitionFrame2, slot.layer.transitionB);
    std::swap(transitionProgress, slot.layer.transitionProgress);
    std::swap(transitionUniforms, slot.layer.transitionUniforms);
    std::swap(currentTransitionPlugin, slot.layer.transitionPlugin);
    std::swap(videoTexture, slot.videoTexture);
    std::swap(videoTexture2, slot.videoTexture2);
    std::swap(baseTexture, slot.baseTexture);
    std::swap(hasBaseTexture, slot.hasBaseTexture);
    std::swap(lastFrameWidth, slot.lastFrameWidth);
    std::swap(lastFrameHeight, slot.lastFrameHeight);
    std::swap(lastFrameHasAlpha, slot.lastFrameHasAlpha);
    std::swap(m_sourceHistory, slot.sourceHistory);
    std::swap(m_sourceId, slot.layer.sourceId);
    std::swap(m_uploadedLogic, slot.uploadedLogic);
    std::swap(m_decoderEffects, slot.layer.decoderEffects);
    std::swap(m_decoderLayerEffectStart, slot.layer.decoderLayerEffectStart);
    std::swap(activeEffects, slot.layer.effects);
    std::swap(m_layerEffectStart, slot.layer.layerEffectStart);
    std::swap(m_clipMasks, slot.layer.clipMasks);
    std::swap(m_clipMaskLocalTime, slot.layer.clipMaskTime);
    std::swap(m_layerMasks, slot.layer.layerMasks);
    std::swap(m_layerMaskTime, slot.layer.layerMaskTime);
    std::swap(m_time, slot.layer.effectTime);
    std::swap(m_topComposite, slot.layer.composite);
    auto& subjects = slot.layer.subjects;
    std::swap(m_maskEnabled, subjects.enabled);
    std::swap(m_maskInverted, subjects.inverted);
    std::swap(pendingMaskW, subjects.width);
    std::swap(pendingMaskH, subjects.height);
    std::swap(pendingMask, slot.subjectPixels);
    std::swap(fboFeedback, slot.currentFeedback);
}

void GLWidget::releaseUnderlayGL(UnderlaySlot& slot) {
    GLuint textures[3] = {slot.videoTexture, slot.videoTexture2, slot.baseTexture};
    for (GLuint& texture : textures) {
        if (texture) glDeleteTextures(1, &texture);
    }
    slot.videoTexture = slot.videoTexture2 = slot.baseTexture = 0;
    delete slot.feedback[0];
    delete slot.feedback[1];
    slot.feedback[0] = slot.feedback[1] = nullptr;
    slot.currentFeedback = nullptr;
}

void GLWidget::releaseRetiredUnderlays() {
    for (auto& slot : m_retiredUnderlays) {
        if (slot) releaseUnderlayGL(*slot);
    }
    m_retiredUnderlays.clear();
}

void GLWidget::compositeLayer(GLuint layerTexture, const LayerComposite& composite, int w, int h, int frameWidth,
                              int frameHeight, QOpenGLFramebufferObject*& readAccum, QOpenGLFramebufferObject*& writeAccum) {
    if (!layerCompositeShader || !layerCompositeShader->isLinked() || !layerTexture) return;
    (void)frameWidth;
    (void)frameHeight;
    const auto fit = composite.fittedSize({w, h});
    const ClipTransform::Sample& t = composite.transform;
    writeAccum->bind();
    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    layerCompositeShader->bind();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, layerTexture);
    layerCompositeShader->setUniformValue("layerTexture", 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, readAccum->texture());
    layerCompositeShader->setUniformValue("baseTexture", 1);
    layerCompositeShader->setUniformValue("canvasSize", QVector2D(static_cast<float>(w), static_cast<float>(h)));
    layerCompositeShader->setUniformValue("fitSize", QVector2D(static_cast<float>(fit.width()), static_cast<float>(fit.height())));
    layerCompositeShader->setUniformValue("position", QVector2D(static_cast<float>(t.positionX * w), static_cast<float>(t.positionY * h)));
    layerCompositeShader->setUniformValue("scale", QVector2D(static_cast<float>(t.scaleX), static_cast<float>(t.scaleY)));
    layerCompositeShader->setUniformValue("rotation", static_cast<float>(t.rotation * 3.14159265358979323846 / 180.0));
    layerCompositeShader->setUniformValue("anchor", QVector2D(static_cast<float>(t.anchorX), static_cast<float>(t.anchorY)));
    layerCompositeShader->setUniformValue("opacity", static_cast<float>(std::clamp(t.opacity, 0.0, 1.0)));
    layerCompositeShader->setUniformValue("blendMode", static_cast<int>(t.blend));
    renderQuad();
    layerCompositeShader->release();
    writeAccum->release();
    std::swap(readAccum, writeAccum);
}

void GLWidget::renderStackSlot(UnderlaySlot& slot, int w, int h, bool forExport,
                               QOpenGLFramebufferObject*& readAccum, QOpenGLFramebufferObject*& writeAccum) {
    const double shownTimestamp = m_displayedSourceTimestamp;
    prepareUnderlayGL(slot, w, h, forExport);
    const auto& subjects = slot.layer.subjects;
    if (subjects.enabled && slot.subjectPixels.empty() && !subjects.boxes.empty()) {
        slot.subjectPixels = Detector::buildMaskFromBoxes(subjects.width, subjects.height, subjects.boxes,
            subjects.feather, subjects.shape, subjects.stroke, subjects.padding);
    }
    swapUnderlayState(slot);
    GLuint ownTexture = 0;
    int ownWidth = 0;
    int ownHeight = 0;
    bool ownAlpha = false;
    if (slot.layer.adjustment) {
        // the layers composited so far are this layer's picture
        ownTexture = videoTexture;
        ownWidth = lastFrameWidth;
        ownHeight = lastFrameHeight;
        ownAlpha = lastFrameHasAlpha;
        videoTexture = readAccum->texture();
        lastFrameWidth = w;
        lastFrameHeight = h;
        lastFrameHasAlpha = true;
        hasNewFrame = false;
        hasBaseTexture = false;
    }
    const GLuint layerTexture = renderLayerChain(w, h);
    const int frameW = lastFrameWidth;
    const int frameH = lastFrameHeight;
    if (slot.layer.adjustment) {
        videoTexture = ownTexture;
        lastFrameWidth = ownWidth;
        lastFrameHeight = ownHeight;
        lastFrameHasAlpha = ownAlpha;
    }
    swapUnderlayState(slot);
    m_displayedSourceTimestamp = shownTimestamp;
    compositeLayer(layerTexture, slot.layer.composite, w, h, frameW, frameH, readAccum, writeAccum);
}

GLuint GLWidget::renderCompositeStack(int w, int h, bool forExport) {
    QOpenGLFramebufferObjectFormat format;
    format.setAttachment(QOpenGLFramebufferObject::NoAttachment);
    format.setInternalTextureFormat(GL_RGBA);
    for (QOpenGLFramebufferObject** accum : {&fboAccumA, &fboAccumB}) {
        if (!*accum || (*accum)->width() != w || (*accum)->height() != h) {
            delete *accum;
            *accum = new QOpenGLFramebufferObject(w, h, format);
        }
    }
    QOpenGLFramebufferObject* readAccum = fboAccumA;
    QOpenGLFramebufferObject* writeAccum = fboAccumB;
    readAccum->bind();
    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    readAccum->release();

    // bottom to top. the frame identity reported for the preview stays the
    // top layer's
    for (auto& slot : m_underlays) renderStackSlot(*slot, w, h, forExport, readAccum, writeAccum);
    const GLuint topTexture = renderLayerChain(w, h);
    compositeLayer(topTexture, m_topComposite, w, h, lastFrameWidth, lastFrameHeight, readAccum, writeAccum);
    for (auto& slot : m_overlays) renderStackSlot(*slot, w, h, forExport, readAccum, writeAccum);
    return readAccum->texture();
}

void GLWidget::renderQuad() {
    quadVao.bind();
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    quadVao.release();
}
