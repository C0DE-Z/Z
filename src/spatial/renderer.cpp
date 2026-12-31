#include "spatial/renderer.h"

#include "spatial/mesh.h"
#include "spatial/particles.h"
#include "spatial/shaders.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>

#ifndef GL_PROGRAM_POINT_SIZE
#define GL_PROGRAM_POINT_SIZE 0x8642
#endif
#ifndef GL_MULTISAMPLE
#define GL_MULTISAMPLE 0x809D
#endif

namespace Spatial {

double DepthMap::sample(double x, double y) const {
    if (values.empty()) return 0.0;
    const double fx = std::clamp(x, 0.0, 1.0) * width - 0.5, fy = std::clamp(y, 0.0, 1.0) * height - 0.5;
    const int x0 = int(std::floor(fx)), y0 = int(std::floor(fy));
    const auto at = [&](int cx, int cy) {
        return values[size_t(std::clamp(cy, 0, height - 1)) * width + std::clamp(cx, 0, width - 1)] / 65535.0;
    };
    const double u = fx - x0, v = fy - y0;
    return (at(x0, y0) * (1 - u) + at(x0 + 1, y0) * u) * (1 - v) + (at(x0, y0 + 1) * (1 - u) + at(x0 + 1, y0 + 1) * u) * v;
}

QRgb depthColor(double v) {
    const auto band = [v](double c) { return int(std::clamp(1.5 - std::abs(4.0 * v - c), 0.0, 1.0) * 255.0 + 0.5); };
    return qRgb(band(3), band(2), band(1));
}

QImage DepthMap::picture(bool color) const {
    if (values.empty()) return {};
    QImage out(width, height, QImage::Format_RGB32);
    for (int y = 0; y < height; ++y) {
        auto* row = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < width; ++x) {
            const int v = values[size_t(y) * width + x] >> 8;
            row[x] = color ? depthColor(v / 255.0) : qRgb(v, v, v);
        }
    }
    return out;
}

bool loadEnvironment(const QString& path, int& width, int& height, std::vector<float>& rgb, QString* error) {
    const auto fail = [&](const QString& why) {
        if (error) *error = why;
        return false;
    };
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > qint64(1) << 29) return fail("The environment picture could not be opened.");
    if (!path.endsWith(".hdr", Qt::CaseInsensitive)) {
        const QImage picture = QImage::fromData(file.readAll()).convertToFormat(QImage::Format_RGB888);
        if (picture.isNull()) return fail("The environment picture could not be read.");
        width = picture.width();
        height = picture.height();
        rgb.resize(size_t(width) * height * 3);
        for (int y = 0; y < height; ++y) {
            const uchar* row = picture.constScanLine(y);
            for (int x = 0; x < width * 3; ++x) rgb[size_t(y) * width * 3 + x] = std::pow(row[x] / 255.0f, 2.2f);
        }
        return true;
    }
    if (!file.readLine(256).startsWith("#?")) return fail("This is not a Radiance picture.");
    QByteArray line;
    while (!(line = file.readLine(1024).trimmed()).isEmpty()) {}
    const QList<QByteArray> parts = file.readLine(256).trimmed().split(' ');
    if (parts.size() != 4 || parts[0] != "-Y" || parts[2] != "+X") return fail("The picture is stored in an unusual orientation.");
    height = parts[1].toInt();
    width = parts[3].toInt();
    if (width < 8 || height < 1 || width > 16384 || height > 16384) return fail("The picture has an unusual size.");
    const QByteArray data = file.readAll();
    qsizetype at = 0;
    std::vector<uint8_t> scan(size_t(width) * 4);
    rgb.resize(size_t(width) * height * 3);
    for (int y = 0; y < height; ++y) {
        if (at + 4 > data.size()) return fail("The picture is cut short.");
        const auto byte = [&](qsizetype i) { return uint8_t(data[i]); };
        if (width <= 32767 && byte(at) == 2 && byte(at + 1) == 2 && (byte(at + 2) << 8 | byte(at + 3)) == width) {
            at += 4;
            for (int channel = 0; channel < 4; ++channel) {
                for (int x = 0; x < width;) {
                    if (at >= data.size()) return fail("The picture is cut short.");
                    int run = byte(at++);
                    const bool repeat = run > 128;
                    if (repeat) run -= 128;
                    if (run == 0 || x + run > width || at + (repeat ? 1 : run) > data.size()) return fail("The picture is damaged.");
                    for (int k = 0; k < run; ++k) scan[size_t(channel) * width + x + k] = byte(repeat ? at : at + k);
                    at += repeat ? 1 : run;
                    x += run;
                }
            }
        } else {
            if (at + qsizetype(width) * 4 > data.size()) return fail("The picture is cut short.");
            for (int x = 0; x < width; ++x) for (int c = 0; c < 4; ++c) scan[size_t(c) * width + x] = byte(at + x * 4 + c);
            at += qsizetype(width) * 4;
        }
        for (int x = 0; x < width; ++x) {
            const float scale = scan[size_t(width) * 3 + x] ? std::ldexp(1.0f, scan[size_t(width) * 3 + x] - 136) : 0.0f;
            // a sun in the picture would burn fireflies into every reflection
            for (int c = 0; c < 3; ++c) rgb[(size_t(y) * width + x) * 3 + c] = std::min(200.0f, scan[size_t(c) * width + x] * scale);
        }
    }
    return true;
}

namespace {

constexpr double kRadians = 3.14159265358979323846 / 180.0;
constexpr int kMaxLights = 8;
constexpr int kMaxShadows = 4;

QVector3D linear(const QColor& c) {
    const auto f = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
    return {f(c.redF()), f(c.greenF()), f(c.blueF())};
}

struct GpuMesh {
    std::weak_ptr<const Mesh> source;
    GLuint vao = 0, vertices = 0, indices = 0;
    std::vector<GLuint> textures;
    size_t bytes = 0, textureBytes = 0;
};

struct Texture {
    GLuint id = 0;
    qint64 modified = 0;
    size_t bytes = 0;
    int levels = 1;
    quint64 used = 0;
};

class Engine : protected QOpenGLExtraFunctions {
public:
    QString error;
    QString device;
    Renderer::Stats stats;

    bool start() {
        if (ready) return true;
        if (!error.isEmpty()) return false;
        if (!qApp || QThread::currentThread() != qApp->thread()) return false;
        QSurfaceFormat format;
        format.setVersion(3, 3);
        format.setProfile(QSurfaceFormat::CoreProfile);
        surface = std::make_unique<QOffscreenSurface>();
        surface->setFormat(format);
        surface->create();
        context = std::make_unique<QOpenGLContext>();
        context->setFormat(format);
        if (!context->create() || !surface->isValid() || context->isOpenGLES() || context->format().version() < qMakePair(3, 3)) {
            error = "3D scenes need OpenGL 3.3. Update the graphics driver.";
            context.reset();
            surface.reset();
            return false;
        }
        const Current current(*this);
        if (!current.ok) {
            error = "The graphics driver refused a drawing surface.";
            return false;
        }
        initializeOpenGLFunctions();
        device = QString::fromLatin1(reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
        const QByteArray head = QByteArray("#version 330 core\n") + Shaders::kFootage;
        const auto build = [this](std::unique_ptr<QOpenGLShaderProgram>& p, const QByteArray& vertex, const QByteArray& fragment, const char* geometry = nullptr) {
            p = std::make_unique<QOpenGLShaderProgram>();
            const bool ok = p->addShaderFromSourceCode(QOpenGLShader::Vertex, vertex) &&
                (!geometry || p->addShaderFromSourceCode(QOpenGLShader::Geometry, geometry)) &&
                p->addShaderFromSourceCode(QOpenGLShader::Fragment, fragment) && p->link();
            if (!ok) {
                qWarning().noquote() << "[Spatial] shader:" << p->log();
                error = "The graphics driver could not build the 3D shaders.";
            }
            return ok;
        };
        const QByteArray wire = QByteArray("#version 330 core\n#define WIRE\n") + Shaders::kFootage + Shaders::kMeshFragment;
        ready = build(meshProgram, Shaders::kMeshVertex, head + Shaders::kMeshFragment) &&
            build(wireProgram, Shaders::kMeshVertex, wire, Shaders::kWireGeometry) &&
            build(shadowProgram, Shaders::kMeshVertex, Shaders::kShadowFragment) &&
            build(pointProgram, Shaders::kMeshVertex, head + Shaders::kPointFragment) &&
            build(particleProgram, Shaders::kParticleVertex, head + Shaders::kParticleFragment) &&
            build(gridProgram, Shaders::kGridVertex, Shaders::kGridFragment) &&
            build(backdropProgram, Shaders::kFull, head + Shaders::kBackdropFragment) &&
            build(occlusionProgram, Shaders::kFull, Shaders::kOcclusionFragment) &&
            build(applyProgram, Shaders::kFull, Shaders::kOcclusionApply) &&
            build(blurProgram, Shaders::kFull, Shaders::kBlurFragment) &&
            build(maskProgram, Shaders::kMeshVertex, head + Shaders::kMaskFragment) &&
            build(outlineProgram, Shaders::kFull, Shaders::kOutlineFragment) &&
            build(finishProgram, Shaders::kFull, Shaders::kFinishFragment);
        if (!ready) return false;
        glGenVertexArrays(1, &blank);
        glGenVertexArrays(1, &particleArray);
        glGenBuffers(1, &particleBuffer);
        glBindVertexArray(particleArray);
        glBindBuffer(GL_ARRAY_BUFFER, particleBuffer);
        for (int i = 0; i < 2; ++i) {
            glEnableVertexAttribArray(GLuint(i));
            glVertexAttribPointer(GLuint(i), 4, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<void*>(size_t(i) * 16));
            glVertexAttribDivisor(GLuint(i), 1);
        }
        glBindVertexArray(0);
        return true;
    }

    void stop() {
        if (context) {
            const Current current(*this);
            if (current.ok && ready) {
                dropTargets();
                for (auto& [key, mesh] : meshes) drop(mesh);
                for (auto it = textures.begin(); it != textures.end(); ++it) glDeleteTextures(1, &it->id);
                glDeleteVertexArrays(1, &blank);
                glDeleteVertexArrays(1, &particleArray);
                glDeleteBuffers(1, &particleBuffer);
                if (footageTexture) glDeleteTextures(1, &footageTexture);
                if (depthTexture) glDeleteTextures(1, &depthTexture);
                if (subjectTexture) glDeleteTextures(1, &subjectTexture);
                if (shadowTexture) glDeleteTextures(1, &shadowTexture);
                if (shadowBuffer) glDeleteFramebuffers(1, &shadowBuffer);
                for (auto* p : {&meshProgram, &wireProgram, &shadowProgram, &pointProgram, &particleProgram, &gridProgram, &backdropProgram,
                                &occlusionProgram, &applyProgram, &blurProgram, &maskProgram, &outlineProgram, &finishProgram}) p->reset();
            }
        }
        meshes.clear();
        textures.clear();
        footageTexture = depthTexture = subjectTexture = shadowTexture = shadowBuffer = 0;
        footageKey.reset();
        depthKey.reset();
        shadowSize = 0;
        ready = false;
        context.reset();
        surface.reset();
        error.clear();
        stats = {};
    }

    // rgba, bottom row first
    bool draw(const RenderRequest& r, std::vector<uint8_t>& pixels);

private:
    // the editor has contexts of its own, put back whatever was active
    struct Current {
        QOpenGLContext* before;
        QSurface* beforeSurface = nullptr;
        Engine& engine;
        bool ok;
        explicit Current(Engine& e) : before(QOpenGLContext::currentContext()), engine(e) {
            if (before) beforeSurface = before->surface();
            ok = e.context && e.context->makeCurrent(e.surface.get());
        }
        ~Current() {
            if (before && beforeSurface) before->makeCurrent(beforeSurface);
            else if (engine.context && QOpenGLContext::currentContext() == engine.context.get()) engine.context->doneCurrent();
        }
    };

    struct Draw {
        const Object* object = nullptr;
        std::shared_ptr<const Mesh> mesh;
        GpuMesh* gpu = nullptr;
        size_t part = 0;
        QMatrix4x4 model;
        float distance = 0.0f;
        bool blended = false;
    };

    bool ready = false;
    std::unique_ptr<QOffscreenSurface> surface;
    std::unique_ptr<QOpenGLContext> context;
    std::unique_ptr<QOpenGLShaderProgram> meshProgram, wireProgram, shadowProgram, pointProgram, particleProgram, gridProgram, backdropProgram,
        occlusionProgram, applyProgram, blurProgram, maskProgram, outlineProgram, finishProgram;
    GLuint blank = 0, particleArray = 0, particleBuffer = 0;
    std::map<const Mesh*, GpuMesh> meshes;
    QHash<QString, Texture> textures;
    quint64 frame = 0;
    GLuint footageTexture = 0, depthTexture = 0, subjectTexture = 0;
    std::weak_ptr<const DecodedVideoFrame> footageKey;
    std::weak_ptr<const DepthMap> depthKey;
    GLuint shadowTexture = 0, shadowBuffer = 0;
    int shadowSize = 0;

    // everything that depends on the picture size
    QSize targetSize;
    int samples = 0;
    bool glowTargets = false;
    GLuint sceneBuffer = 0, sceneColor = 0, sceneGlow = 0, sceneDepth = 0;
    GLuint flatBuffer = 0, flatColor = 0, flatGlow = 0, flatDepth = 0;
    GLuint halfBuffer = 0, halfTexture = 0;
    GLuint maskBuffer = 0, maskTexture = 0;
    GLuint finishBuffer = 0, finishTexture = 0;
    std::array<std::array<GLuint, 2>, 3> glowTexture{};
    std::array<std::array<GLuint, 2>, 3> glowBuffer{};

    GLuint makeTexture(int w, int h, GLenum internal, GLenum format, GLenum type, GLenum filter) {
        GLuint id = 0;
        glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glTexImage2D(GL_TEXTURE_2D, 0, GLint(internal), w, h, 0, format, type, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GLint(filter));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GLint(filter));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        return id;
    }

    GLuint makeBuffer(std::initializer_list<GLuint> colors, GLuint depth = 0) {
        GLuint id = 0;
        glGenFramebuffers(1, &id);
        glBindFramebuffer(GL_FRAMEBUFFER, id);
        std::vector<GLenum> list;
        for (GLuint texture : colors) {
            if (!texture) continue;
            list.push_back(GLenum(GL_COLOR_ATTACHMENT0 + list.size()));
            glFramebufferTexture2D(GL_FRAMEBUFFER, list.back(), GL_TEXTURE_2D, texture, 0);
        }
        if (depth) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
        glDrawBuffers(GLsizei(list.size()), list.data());
        return id;
    }

    void dropTargets() {
        for (GLuint* id : {&sceneBuffer, &flatBuffer, &halfBuffer, &maskBuffer, &finishBuffer}) {
            if (*id) glDeleteFramebuffers(1, id);
            *id = 0;
        }
        for (GLuint* id : {&sceneColor, &sceneGlow, &sceneDepth}) {
            if (*id) glDeleteRenderbuffers(1, id);
            *id = 0;
        }
        for (GLuint* id : {&flatColor, &flatGlow, &flatDepth, &halfTexture, &maskTexture, &finishTexture}) {
            if (*id) glDeleteTextures(1, id);
            *id = 0;
        }
        for (int level = 0; level < 3; ++level) for (int k = 0; k < 2; ++k) {
            if (glowBuffer[level][k]) glDeleteFramebuffers(1, &glowBuffer[level][k]);
            if (glowTexture[level][k]) glDeleteTextures(1, &glowTexture[level][k]);
            glowBuffer[level][k] = glowTexture[level][k] = 0;
        }
        targetSize = {};
        stats.targetBytes = 0;
    }

    bool prepareTargets(QSize size, int wanted, bool glow) {
        if (targetSize == size && samples == wanted && (glowTargets || !glow)) return true;
        dropTargets();
        const int w = size.width(), h = size.height();
        const auto store = [&](GLuint& id, GLenum format) {
            glGenRenderbuffers(1, &id);
            glBindRenderbuffer(GL_RENDERBUFFER, id);
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, wanted, format, w, h);
        };
        store(sceneColor, GL_RGBA16F);
        if (glow) store(sceneGlow, GL_R11F_G11F_B10F);
        store(sceneDepth, GL_DEPTH_COMPONENT32F);
        glGenFramebuffers(1, &sceneBuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, sceneBuffer);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, sceneColor);
        if (glow) glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_RENDERBUFFER, sceneGlow);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, sceneDepth);
        const bool whole = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        flatColor = makeTexture(w, h, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, GL_LINEAR);
        flatDepth = makeTexture(w, h, GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, GL_NEAREST);
        if (glow) flatGlow = makeTexture(w, h, GL_R11F_G11F_B10F, GL_RGB, GL_HALF_FLOAT, GL_LINEAR);
        flatBuffer = makeBuffer({flatColor, flatGlow}, flatDepth);
        halfTexture = makeTexture(std::max(1, w / 2), std::max(1, h / 2), GL_R8, GL_RED, GL_UNSIGNED_BYTE, GL_LINEAR);
        halfBuffer = makeBuffer({halfTexture});
        maskTexture = makeTexture(w, h, GL_R8, GL_RED, GL_UNSIGNED_BYTE, GL_LINEAR);
        maskBuffer = makeBuffer({maskTexture}, flatDepth);
        finishTexture = makeTexture(w, h, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, GL_NEAREST);
        finishBuffer = makeBuffer({finishTexture});
        const bool flat = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        size_t bytes = size_t(w) * h * ((8 + 4 + (glow ? 4 : 0)) * std::max(1, wanted) + 8 + 4 + 1 + 4 + (glow ? 4 : 0));
        if (glow) {
            for (int level = 0; level < 3; ++level) {
                const int s = 4 << (level * 2 - (level ? 1 : 0));
                for (int k = 0; k < 2; ++k) {
                    glowTexture[level][k] = makeTexture(std::max(1, w / s), std::max(1, h / s), GL_R11F_G11F_B10F, GL_RGB, GL_HALF_FLOAT, GL_LINEAR);
                    glowBuffer[level][k] = makeBuffer({glowTexture[level][k]});
                    bytes += size_t(w / s) * (h / s) * 4;
                }
            }
        }
        if (!whole || !flat || glGetError() == GL_OUT_OF_MEMORY) {
            dropTargets();
            return false;
        }
        targetSize = size;
        samples = wanted;
        glowTargets = glow;
        stats.targetBytes = bytes;
        return true;
    }

    GLuint uploadPicture(const QImage& image, bool screenColors, int* levels, size_t* bytes) {
        QImage picture = image;
        GLint limit = 4096;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &limit);
        limit = std::min(limit, 8192);
        if (picture.width() > limit || picture.height() > limit) picture = picture.scaled(limit, limit, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        // v runs up
        picture = picture.convertToFormat(QImage::Format_RGBA8888);
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
        picture.flip(Qt::Vertical);
#else
        picture = picture.mirrored();
#endif
        GLuint id = 0;
        glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, screenColors ? GL_SRGB8_ALPHA8 : GL_RGBA8, picture.width(), picture.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, picture.constBits());
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameterf(GL_TEXTURE_2D, 0x84FE, 8.0f); // anisotropy
        while (glGetError() != GL_NO_ERROR) {} // which not every driver has
        if (levels) *levels = 1 + int(std::floor(std::log2(std::max(picture.width(), picture.height()))));
        if (bytes) *bytes = size_t(picture.width()) * picture.height() * 16 / 3;
        return id;
    }

    // null when it is missing. checked against the file so an edited picture shows up
    const Texture* fileTexture(const QString& stored, bool environment) {
        if (stored.isEmpty()) return nullptr;
        const QString path = resolveAsset(stored);
        const QString key = (environment ? "env|" : "tex|") + path;
        const qint64 modified = QFileInfo(path).lastModified().toMSecsSinceEpoch();
        auto found = textures.find(key);
        if (found != textures.end() && found->modified == modified) {
            found->used = frame;
            return found->id ? &*found : nullptr;
        }
        if (found != textures.end() && found->id) glDeleteTextures(1, &found->id);
        Texture made;
        made.modified = modified;
        made.used = frame;
        if (environment) {
            int w = 0, h = 0;
            std::vector<float> rgb;
            QString why;
            if (loadEnvironment(path, w, h, rgb, &why)) {
                // reflections dont need more than this, and the average stays right
                while (w > 2048) {
                    const int nw = w / 2, nh = std::max(1, h / 2);
                    std::vector<float> small(size_t(nw) * nh * 3);
                    for (int y = 0; y < nh; ++y) for (int x = 0; x < nw; ++x) for (int c = 0; c < 3; ++c) {
                        const int y1 = std::min(h - 1, y * 2 + 1);
                        small[(size_t(y) * nw + x) * 3 + c] = (rgb[(size_t(y) * 2 * w + x * 2) * 3 + c] + rgb[(size_t(y) * 2 * w + x * 2 + 1) * 3 + c] +
                            rgb[(size_t(y1) * w + x * 2) * 3 + c] + rgb[(size_t(y1) * w + x * 2 + 1) * 3 + c]) / 4;
                    }
                    rgb = std::move(small);
                    w = nw;
                    h = nh;
                }
                glGenTextures(1, &made.id);
                glBindTexture(GL_TEXTURE_2D, made.id);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB16F, w, h, 0, GL_RGB, GL_FLOAT, rgb.data());
                glGenerateMipmap(GL_TEXTURE_2D);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                made.levels = 1 + int(std::floor(std::log2(std::max(w, h))));
                made.bytes = size_t(w) * h * 8;
            } else {
                qWarning().noquote() << "[Spatial]" << path << why;
            }
        } else {
            const QImage image(path);
            if (!image.isNull()) made.id = uploadPicture(image, true, &made.levels, &made.bytes);
            else qWarning().noquote() << "[Spatial] Could not read texture" << path;
        }
        found = textures.insert(key, made);
        return found->id ? &*found : nullptr;
    }

    void drop(GpuMesh& mesh) {
        glDeleteVertexArrays(1, &mesh.vao);
        glDeleteBuffers(1, &mesh.vertices);
        glDeleteBuffers(1, &mesh.indices);
        // parts can share a picture, delete it once
        std::sort(mesh.textures.begin(), mesh.textures.end());
        mesh.textures.erase(std::unique(mesh.textures.begin(), mesh.textures.end()), mesh.textures.end());
        for (GLuint id : mesh.textures) if (id) glDeleteTextures(1, &id);
    }

    GpuMesh& upload(const std::shared_ptr<const Mesh>& mesh) {
        const auto found = meshes.find(mesh.get());
        if (found != meshes.end()) {
            if (found->second.source.lock() == mesh) return found->second;
            // another mesh at a recycled address
            drop(found->second);
            meshes.erase(found);
        }
        GpuMesh made;
        made.source = mesh;
        glGenVertexArrays(1, &made.vao);
        glBindVertexArray(made.vao);
        glGenBuffers(1, &made.vertices);
        glBindBuffer(GL_ARRAY_BUFFER, made.vertices);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(mesh->vertices.size() * sizeof(Vertex)), mesh->vertices.data(), GL_STATIC_DRAW);
        const auto field = [&](GLuint slot, int count, GLenum type, bool normalized, size_t offset) {
            glEnableVertexAttribArray(slot);
            glVertexAttribPointer(slot, count, type, normalized, sizeof(Vertex), reinterpret_cast<void*>(offset));
        };
        field(0, 3, GL_FLOAT, false, offsetof(Vertex, position));
        field(1, 3, GL_FLOAT, false, offsetof(Vertex, normal));
        field(2, 2, GL_FLOAT, false, offsetof(Vertex, uv));
        field(3, 4, GL_UNSIGNED_BYTE, true, offsetof(Vertex, color));
        glGenBuffers(1, &made.indices);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, made.indices);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(mesh->indices.size() * 4), mesh->indices.data(), GL_STATIC_DRAW);
        glBindVertexArray(0);
        std::map<qint64, GLuint> shared;
        for (const MeshPart& part : mesh->parts) {
            GLuint id = 0;
            if (!part.texture.isNull()) {
                GLuint& known = shared[part.texture.cacheKey()];
                size_t bytes = 0;
                if (!known) known = uploadPicture(part.texture, true, nullptr, &bytes);
                made.textureBytes += bytes;
                id = known;
            }
            made.textures.push_back(id);
        }
        made.bytes = mesh->bytes();
        return meshes.emplace(mesh.get(), std::move(made)).first->second;
    }

    void sweep() {
        for (auto it = meshes.begin(); it != meshes.end();) {
            if (it->second.source.expired()) {
                drop(it->second);
                it = meshes.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = textures.begin(); it != textures.end();) {
            if (frame - it->used > 600) {
                if (it->id) glDeleteTextures(1, &it->id);
                it = textures.erase(it);
            } else {
                ++it;
            }
        }
        stats.meshBytes = stats.textureBytes = 0;
        for (const auto& [key, mesh] : meshes) {
            stats.meshBytes += mesh.bytes;
            stats.textureBytes += mesh.textureBytes;
        }
        for (const Texture& t : std::as_const(textures)) stats.textureBytes += t.bytes;
    }

    void bind(int unit, GLuint texture, GLenum target = GL_TEXTURE_2D) {
        glActiveTexture(GLenum(GL_TEXTURE0 + unit));
        glBindTexture(target, texture);
    }

    void fullScreen() {
        glBindVertexArray(blank);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
};

bool Engine::draw(const RenderRequest& r, std::vector<uint8_t>& pixels) {
    if (!r.scene || r.size.isEmpty() || !start()) return false;
    const Current current(*this);
    if (!current.ok) return false;
    QElapsedTimer clock;
    clock.start();
    ++frame;
    const Scene& scene = *r.scene;
    const int width = r.size.width(), height = r.size.height();
    const double canvasAspect = r.footageRect.width() * width / std::max(1.0, r.footageRect.height() * height);
    QMatrix4x4 pose, lens;
    if (r.view) {
        pose = r.view->pose;
        lens = r.view->projection;
    } else {
        pose = scene.cameraPose(r.time, r.footageTime);
        lens = projection(scene.fov(r.time), canvasAspect, r.footageRect);
    }
    const QMatrix4x4 view = pose.inverted();
    const QVector3D eye = pose.column(3).toVector3D();
    const bool rendered = r.mode == ViewMode::Rendered;
    const bool depthOn = r.depth && !r.depth->empty() && !r.view;
    const bool occlude = depthOn && scene.depth.enabled;

    // what is there to draw
    std::vector<Draw> draws;
    std::vector<const Object*> particles, clouds;
    struct Light {
        const Object* object;
        QMatrix4x4 pose;
        int layer = -1;
        QMatrix4x4 matrix;
        float blur = 0.0f, offset = 0.0f;
    };
    std::vector<Light> lights;
    QVector3D low(1e9f, 1e9f, 1e9f), high(-1e9f, -1e9f, -1e9f);
    bool glows = false;
    int triangles = 0;
    for (const Object& o : scene.objects) {
        if (!scene.visible(o, r.time)) continue;
        glows = glows || (rendered && o.glow > 0.0);
        if (o.type == ObjectType::Light) {
            if (o.at(Intensity, r.time) > 0.0) lights.push_back({&o, scene.placement(o, r.time, r.footageTime)});
        } else if (o.type == ObjectType::Particles) {
            particles.push_back(&o);
        } else if (o.type == ObjectType::Cloud) {
            clouds.push_back(&o);
        } else if (o.type == ObjectType::Mesh) {
            const auto mesh = r.patient ? meshFor(o) : meshNow(o);
            if (!mesh || mesh->empty()) continue;
            Draw d;
            d.object = &o;
            d.mesh = mesh;
            d.gpu = &upload(mesh);
            d.model = scene.placement(o, r.time, r.footageTime);
            if (o.billboard) {
                const QVector3D at = d.model.column(3).toVector3D(), size = {d.model.column(0).toVector3D().length(), d.model.column(1).toVector3D().length(),
                                                                             d.model.column(2).toVector3D().length()};
                d.model = pose;
                d.model.setColumn(3, QVector4D(at, 1));
                d.model.scale(size);
            }
            const QVector3D middle = d.model.map((mesh->low + mesh->high) / 2);
            d.distance = -view.map(middle).z();
            if (o.castShadow && o.shading != Shading::ShadowCatcher && o.shading != Shading::Holdout) {
                for (int corner = 0; corner < 8; ++corner) {
                    const QVector3D p = d.model.map(QVector3D(corner & 1 ? mesh->high.x() : mesh->low.x(), corner & 2 ? mesh->high.y() : mesh->low.y(),
                                                              corner & 4 ? mesh->high.z() : mesh->low.z()));
                    for (int k = 0; k < 3; ++k) {
                        low[k] = std::min(low[k], p[k]);
                        high[k] = std::max(high[k], p[k]);
                    }
                }
            }
            const double opacity = o.at(Opacity, r.time);
            if (opacity <= 0.0) continue;
            for (size_t part = 0; part < mesh->parts.size(); ++part) {
                d.part = part;
                d.blended = opacity < 0.999 || mesh->parts[part].blended || o.shading == Shading::ShadowCatcher || o.shading == Shading::Hologram ||
                    o.shading == Shading::Portal || o.shading == Shading::Wireframe || r.mode == ViewMode::Wire ||
                    (rendered && !o.texture.isEmpty() && QFileInfo(o.texture).suffix().compare("png", Qt::CaseInsensitive) == 0);
                draws.push_back(d);
                triangles += mesh->parts[part].count / 3;
            }
        }
    }
    if (lights.size() > kMaxLights) lights.resize(kMaxLights);
    stats.triangles = triangles;

    int wantedSamples = r.draft && !r.view ? 2 : 4;
    if (qint64(width) * height > 2560 * 1440) wantedSamples = 2;
    if (!prepareTargets(r.size, wantedSamples, glows)) {
        qWarning() << "[Spatial] No room on the graphics card for" << r.size;
        return false;
    }
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_MULTISAMPLE);

    // shadows
    const bool shadows = rendered && scene.world.shadows && low.x() <= high.x();
    if (shadows) {
        const int size = r.draft ? 1024 : 2048;
        if (shadowSize != size) {
            if (!shadowTexture) glGenTextures(1, &shadowTexture);
            glBindTexture(GL_TEXTURE_2D_ARRAY, shadowTexture);
            glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT32F, size, size, kMaxShadows, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
            if (!shadowBuffer) glGenFramebuffers(1, &shadowBuffer);
            shadowSize = size;
        }
        const QVector3D middle = (low + high) / 2;
        const float radius = std::clamp((high - low).length() / 2, 0.05f, 200.0f);
        int layer = 0;
        glBindFramebuffer(GL_FRAMEBUFFER, shadowBuffer);
        const GLenum none = GL_NONE;
        glDrawBuffers(1, &none);
        glReadBuffer(GL_NONE);
        glViewport(0, 0, size, size);
        glEnable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(1.5f, 3.0f);
        shadowProgram->bind();
        for (Light& light : lights) {
            const Object& o = *light.object;
            if (layer >= kMaxShadows || !o.castShadow || o.light == LightKind::Point) continue;
            const QVector3D at = light.pose.column(3).toVector3D(), to = -light.pose.column(2).toVector3D().normalized();
            const QVector3D up = std::abs(to.y()) > 0.95f ? QVector3D(0, 0, 1) : QVector3D(0, 1, 0);
            QMatrix4x4 look, shape;
            float extent = radius;
            if (o.light == LightKind::Sun) {
                look.lookAt(middle - to * (radius * 2), middle, up);
                // long evening shadows reach well past the thing that casts them
                shape.ortho(-radius * 1.05f, radius * 1.05f, -radius * 1.05f, radius * 1.05f, 0.0f, radius * 60.0f);
            } else {
                look.lookAt(at, at + to, up);
                const float reach = float(std::clamp(o.range, 0.5, 200.0));
                const double angle = o.light == LightKind::Spot ? std::min(170.0, o.cone * 1.05) : 150.0;
                shape.perspective(float(angle), 1.0f, std::max(0.02f, reach * 0.002f), reach);
                extent = float(std::tan(angle * kRadians / 2)) * std::max(0.5f, (middle - at).length());
            }
            light.layer = layer++;
            light.matrix = shape * look;
            light.blur = float(std::clamp(o.softness * 0.12 / std::max(0.05f, extent), 0.5 / size, 0.06));
            light.offset = extent * 2.5f / float(size);
            glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, shadowTexture, 0, light.layer);
            glClear(GL_DEPTH_BUFFER_BIT);
            shadowProgram->setUniformValue("uView", light.matrix);
            shadowProgram->setUniformValue("uProjection", QMatrix4x4());
            for (const Draw& d : draws) {
                if (!d.object->castShadow || d.object->shading == Shading::ShadowCatcher || d.object->shading == Shading::Holdout ||
                    d.object->shading == Shading::Hologram || d.object->shading == Shading::Portal) continue;
                shadowProgram->setUniformValue("uModel", d.model);
                glBindVertexArray(d.gpu->vao);
                const MeshPart& part = d.mesh->parts[d.part];
                glDrawElements(GL_TRIANGLES, part.count, GL_UNSIGNED_INT, reinterpret_cast<void*>(size_t(part.first) * 4));
            }
        }
        glDisable(GL_POLYGON_OFFSET_FILL);
    }

    // footage and its depth
    const bool wantsFootage = r.footage && !r.footage->rgbData.empty() && !r.view && (r.showFootage || (rendered && scene.footage != FootageEffect::None));
    if (wantsFootage && footageKey.lock() != r.footage) {
        const DecodedVideoFrame& f = *r.footage;
        if (!footageTexture) glGenTextures(1, &footageTexture);
        glBindTexture(GL_TEXTURE_2D, footageTexture);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, f.width, f.height, 0, GL_RGB, GL_UNSIGNED_BYTE, f.rgbData.data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        for (GLenum name : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, name, GL_LINEAR);
        for (GLenum name : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, name, GL_CLAMP_TO_EDGE);
        footageKey = r.footage;
    }
    if (depthOn && depthKey.lock() != r.depth) {
        if (!depthTexture) glGenTextures(1, &depthTexture);
        glBindTexture(GL_TEXTURE_2D, depthTexture);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
        std::vector<float> values(r.depth->values.size());
        for (size_t i = 0; i < values.size(); ++i) values[i] = float(r.depth->values[i]) / 65535.0f;
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, r.depth->width, r.depth->height, 0, GL_RED, GL_FLOAT, values.data());
        for (GLenum name : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, name, GL_LINEAR);
        for (GLenum name : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, name, GL_CLAMP_TO_EDGE);
        if (!r.depth->subjects.empty()) {
            if (!subjectTexture) glGenTextures(1, &subjectTexture);
            glBindTexture(GL_TEXTURE_2D, subjectTexture);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB16F, r.depth->width, r.depth->height, 0, GL_RGB, GL_FLOAT, r.depth->subjects.data());
            for (GLenum name : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, name, GL_LINEAR);
            for (GLenum name : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, name, GL_CLAMP_TO_EDGE);
        }
        depthKey = r.depth;
    }
    const bool cutOut = depthOn && !r.depth->subjects.empty();
    const auto footageUniforms = [&](QOpenGLShaderProgram& p) {
        const DepthSettings& d = scene.depth;
        p.setUniformValue("uDepth", 1);
        p.setUniformValue("uFootageRect", QVector4D(float(r.footageRect.x()), float(r.footageRect.y()), float(r.footageRect.width()), float(r.footageRect.height())));
        p.setUniformValue("uDepthRange", QVector4D(float(1.0 / std::max(0.01, d.farthest)), float(1.0 / std::max(0.01, d.nearest)), float(d.low), float(std::max(d.low + 1e-4, d.high))));
        p.setUniformValue("uDepthShape", QVector2D(float(d.gamma), float(d.bias)));
        p.setUniformValue("uCanvas", QVector2D(float(width), float(height)));
        p.setUniformValue("uDepthSoftness", float(d.softness));
        const World& w = scene.world;
        p.setUniformValue("uFog", QVector4D(w.fogColor.redF(), w.fogColor.greenF(), w.fogColor.blueF(), w.fog && rendered ? 1.0f : 0.0f));
        p.setUniformValue("uFogShape", QVector2D(float(w.fogStart), float(w.fogDensity)));
        p.setUniformValue("uSubjects", 4);
        p.setUniformValue("uCutOut", cutOut ? int(d.subjects) : 0);
        bind(4, cutOut ? subjectTexture : 0);
        bind(1, depthOn ? depthTexture : 0);
    };

    glBindFramebuffer(GL_FRAMEBUFFER, sceneBuffer);
    const GLenum both[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    const int outputs = glowTargets ? 2 : 1;
    glDrawBuffers(outputs, both);
    glViewport(0, 0, width, height);
    const QVector3D back = r.backdrop.isValid() ? linear(r.backdrop) : QVector3D();
    const float clear[4] = {back.x(), back.y(), back.z(), r.backdrop.isValid() ? 1.0f : 0.0f}, black[4] = {0, 0, 0, 0}, farthest = 1.0f;
    glClearBufferfv(GL_COLOR, 0, clear);
    if (glowTargets) glClearBufferfv(GL_COLOR, 1, black);
    glClearBufferfv(GL_DEPTH, 0, &farthest);

    if (wantsFootage || (depthOn && rendered && scene.world.fog)) {
        glDisable(GL_DEPTH_TEST);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        backdropProgram->bind();
        footageUniforms(*backdropProgram);
        backdropProgram->setUniformValue("uDepthOn", depthOn);
        backdropProgram->setUniformValue("uPicture", 0);
        backdropProgram->setUniformValue("uPictureOn", wantsFootage);
        backdropProgram->setUniformValue("uEffect", rendered ? int(scene.footage) : 0);
        backdropProgram->setUniformValue("uAmount", float(scene.footageAmount));
        backdropProgram->setUniformValue("uFocus", float(scene.focus));
        backdropProgram->setUniformValue("uTime", float(r.time));
        backdropProgram->setUniformValue("uTaps", r.draft ? 24 : 64);
        bind(0, wantsFootage ? footageTexture : 0);
        fullScreen();
    }

    // light and surroundings shared by both mesh programs
    const Texture* sky = rendered ? fileTexture(scene.world.environment, true) : nullptr;
    const auto lighting = [&](QOpenGLShaderProgram& p) {
        p.setUniformValue("uView", view);
        p.setUniformValue("uProjection", lens);
        p.setUniformValue("uEye", eye);
        p.setUniformValue("uTime", float(r.time));
        p.setUniformValue("uPointSize", 1.0f);
        footageUniforms(p);
        p.setUniformValue("uTexture", 0);
        p.setUniformValue("uShadow", 2);
        p.setUniformValue("uEnvironment", 3);
        bind(2, shadows ? shadowTexture : 0, GL_TEXTURE_2D_ARRAY);
        bind(3, sky ? sky->id : 0);
        p.setUniformValue("uEnvironmentOn", sky != nullptr);
        p.setUniformValue("uShadowTaps", r.draft ? 12 : 32);
        p.setUniformValue("uShadowStrength", float(scene.world.shadowStrength));
        p.setUniformValue("uShadowColor", QVector3D(0, 0, 0));
        if (rendered) {
            p.setUniformValue("uSky", linear(scene.world.sky));
            p.setUniformValue("uGround", linear(scene.world.ground));
            p.setUniformValue("uAmbient", float(scene.world.ambient));
            p.setUniformValue("uEnvironmentShape", QVector3D(float(scene.world.environmentTurn / 360.0), float(sky ? sky->levels - 1 : 1), float(scene.world.reflections)));
            p.setUniformValue("uLights", int(lights.size()));
            std::array<QVector4D, kMaxLights> position, direction, color, shape;
            std::array<QMatrix4x4, kMaxShadows> matrices;
            for (size_t i = 0; i < lights.size(); ++i) {
                const Light& light = lights[i];
                const Object& o = *light.object;
                position[i] = QVector4D(light.pose.column(3).toVector3D(), float(int(o.light)));
                const bool wide = o.light == LightKind::Area;
                direction[i] = QVector4D(-light.pose.column(2).toVector3D().normalized(), float(std::cos((wide ? 89.0 : o.cone / 2) * kRadians)));
                const double strength = o.at(Intensity, r.time) * (o.light == LightKind::Sun ? 1.0 : 4.0);
                color[i] = QVector4D(linear(o.color(r.time)) * float(strength), float(std::cos((wide ? 30.0 : o.cone * 0.4) * kRadians)));
                shape[i] = QVector4D(float(o.range), light.layer >= 0 ? light.blur : float(o.softness), float(light.layer), light.offset);
                if (light.layer >= 0) matrices[size_t(light.layer)] = light.matrix;
            }
            p.setUniformValueArray("uLightPosition", position.data(), kMaxLights);
            p.setUniformValueArray("uLightDirection", direction.data(), kMaxLights);
            p.setUniformValueArray("uLightColor", color.data(), kMaxLights);
            p.setUniformValueArray("uLightShape", shape.data(), kMaxLights);
            p.setUniformValueArray("uLightMatrix", matrices.data(), kMaxShadows);
        } else {
            // a lamp on the viewer's shoulder
            p.setUniformValue("uSky", QVector3D(0.75f, 0.78f, 0.82f));
            p.setUniformValue("uGround", QVector3D(0.25f, 0.24f, 0.23f));
            p.setUniformValue("uAmbient", 0.8f);
            p.setUniformValue("uEnvironmentShape", QVector3D(0, 1, 0.5f));
            p.setUniformValue("uLights", 1);
            p.setUniformValue("uLightPosition[0]", QVector4D(0, 0, 0, 0));
            p.setUniformValue("uLightDirection[0]", QVector4D(pose.mapVector(QVector3D(0.35f, -0.5f, -0.8f)).normalized(), 0));
            p.setUniformValue("uLightColor[0]", QVector4D(1.7f, 1.7f, 1.7f, 0));
            p.setUniformValue("uLightShape[0]", QVector4D(1, 0, -1, 0));
        }
    };
    wireProgram->bind();
    lighting(*wireProgram);
    meshProgram->bind();
    lighting(*meshProgram);

    const auto drawMesh = [&](const Draw& d) {
        const Object& o = *d.object;
        const MeshPart& part = d.mesh->parts[d.part];
        const bool wire = r.mode == ViewMode::Wire || (o.shading == Shading::Wireframe && r.mode != ViewMode::Solid);
        QOpenGLShaderProgram& p = wire ? *wireProgram : *meshProgram;
        p.bind();
        const bool solid = r.mode == ViewMode::Solid || r.mode == ViewMode::Wire;
        int shading = int(o.shading);
        if (solid || (!rendered && (o.shading == Shading::ShadowCatcher || o.shading == Shading::Holdout))) shading = 0;
        QColor base = o.color(r.time);
        const bool own = part.metallic >= 0 || part.color != QColor(Qt::white) || !part.texture.isNull();
        // a model keeps its own colours, the object's colour tints them
        if (own) {
            const QColor plain = Object().color(0);
            const QColor tint = base == plain ? QColor(Qt::white) : base;
            base = QColor::fromRgbF(part.color.redF() * tint.redF(), part.color.greenF() * tint.greenF(), part.color.blueF() * tint.blueF());
        }
        double opacity = o.at(Opacity, r.time) * part.color.alphaF();
        if (solid) base = QColor(150, 152, 156);
        if (!rendered && (o.shading == Shading::ShadowCatcher || o.shading == Shading::Holdout)) opacity = 0.35;
        p.setUniformValue("uModel", d.model);
        p.setUniformValue("uNormal", d.model.normalMatrix());
        p.setUniformValue("uShading", shading);
        p.setUniformValue("uBase", QVector4D(base.redF(), base.greenF(), base.blueF(), float(opacity)));
        p.setUniformValue("uMetallic", solid ? 0.0f : part.metallic >= 0 ? part.metallic : float(o.at(Metallic, r.time)));
        p.setUniformValue("uRoughness", solid ? 0.6f : part.roughness >= 0 ? part.roughness : float(o.at(Roughness, r.time)));
        const QColor own_ = o.color(r.time);
        const float emission = solid ? 0.0f : float(o.at(Emission, r.time));
        // stored as display values because the shader turns them into light
        const auto lift = [&](float c, float e) { return std::pow(std::pow(c, 2.2f) * emission + std::pow(e, 2.2f), 1.0f / 2.2f); };
        p.setUniformValue("uEmission", QVector3D(lift(own_.redF(), part.emission.redF()), lift(own_.greenF(), part.emission.greenF()), lift(own_.blueF(), part.emission.blueF())));
        p.setUniformValue("uGlow", rendered ? float(o.glow) : 0.0f);
        const Texture* picture = solid ? nullptr : fileTexture(o.texture, false);
        const GLuint texture = picture ? picture->id : solid ? 0 : d.gpu->textures[d.part];
        bind(0, texture);
        p.setUniformValue("uTextured", texture != 0);
        p.setUniformValue("uTexturePlace", QVector3D(float(o.at(TextureX, r.time)), float(o.at(TextureY, r.time)), float(o.textureScale)));
        p.setUniformValue("uDepthOn", occlude);
        p.setUniformValue("uOccluded", o.occluded);
        p.setUniformValue("uOcclusionBias", float(o.occlusionBias));
        float closest = 1e9f, furthest = -1e9f;
        for (int corner = 0; corner < 8; ++corner) {
            const QVector3D at(corner & 1 ? d.mesh->high.x() : d.mesh->low.x(), corner & 2 ? d.mesh->high.y() : d.mesh->low.y(), corner & 4 ? d.mesh->high.z() : d.mesh->low.z());
            const float away = -(view * d.model).map(at).z();
            closest = std::min(closest, away);
            furthest = std::max(furthest, away);
        }
        const float middle = (closest + furthest) / 2;
        p.setUniformValue("uMiddle", closest > 0 && furthest - closest < middle * 0.25f && o.shading != Shading::ShadowCatcher ? middle : 0.0f);
        p.setUniformValue("uReceive", o.receiveShadow && shadows);
        const bool twoSided = o.doubleSided || part.doubleSided || o.geometry == "plane" || wire || o.shading == Shading::Hologram || d.model.determinant() < 0 ||
                              (o.geometry == "scan") || (!o.fromFile() && o.depth <= 0 && (o.geometry == "text" || o.geometry == "outline"));
        if (twoSided) glDisable(GL_CULL_FACE);
        else glEnable(GL_CULL_FACE);
        glBindVertexArray(d.gpu->vao);
        glDrawElements(GL_TRIANGLES, part.count, GL_UNSIGNED_INT, reinterpret_cast<void*>(size_t(part.first) * 4));
    };

    glEnable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    // near things first, they hide the rest cheaply. holdouts before everything
    std::stable_sort(draws.begin(), draws.end(), [](const Draw& a, const Draw& b) {
        const bool ha = a.object->shading == Shading::Holdout, hb = b.object->shading == Shading::Holdout;
        return ha != hb ? ha : a.distance < b.distance;
    });
    bool anyBlended = !particles.empty();
    for (const Draw& d : draws) {
        const bool holdout = rendered && d.object->shading == Shading::Holdout;
        if (holdout) {
            // cuts through the scene, not through footage painted behind it
            glColorMask(!wantsFootage, !wantsFootage, !wantsFootage, !wantsFootage);
            drawMesh(d);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        } else if (d.blended) {
            anyBlended = true;
        } else {
            // soft edges against the footage need blending too
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            drawMesh(d);
            glDisable(GL_BLEND);
        }
    }

    if (!clouds.empty()) {
        glEnable(GL_PROGRAM_POINT_SIZE);
        pointProgram->bind();
        footageUniforms(*pointProgram);
        pointProgram->setUniformValue("uView", view);
        pointProgram->setUniformValue("uProjection", lens);
        for (const Object* o : clouds) {
            const auto mesh = r.patient ? meshFor(*o) : meshNow(*o);
            if (!mesh || mesh->vertices.empty()) continue;
            const QMatrix4x4 model = scene.placement(*o, r.time, r.footageTime);
            pointProgram->setUniformValue("uModel", model);
            pointProgram->setUniformValue("uNormal", model.normalMatrix());
            pointProgram->setUniformValue("uPointSize", float(o->size) * float(height) * lens(1, 1) * 0.5f);
            const QColor c = o->color(r.time) == Object().color(0) ? QColor(Qt::white) : o->color(r.time);
            pointProgram->setUniformValue("uBase", QVector4D(c.redF(), c.greenF(), c.blueF(), float(o->at(Opacity, r.time))));
            pointProgram->setUniformValue("uGlow", rendered ? float(o->glow) : 0.0f);
            glBindVertexArray(upload(mesh).vao);
            glDrawArrays(GL_POINTS, 0, GLsizei(mesh->vertices.size()));
        }
        glDisable(GL_PROGRAM_POINT_SIZE);
    }

    // darken creases before anything see-through goes on top
    if (rendered && scene.world.occlusion && scene.world.occlusionStrength > 0 && !draws.empty()) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, sceneBuffer);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, flatBuffer);
        glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, halfBuffer);
        glViewport(0, 0, std::max(1, width / 2), std::max(1, height / 2));
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);
        occlusionProgram->bind();
        occlusionProgram->setUniformValue("uSceneDepth", 0);
        occlusionProgram->setUniformValue("uProjection", lens);
        occlusionProgram->setUniformValue("uInverse", lens.inverted());
        occlusionProgram->setUniformValue("uRadius", 0.35f);
        occlusionProgram->setUniformValue("uTaps", r.draft ? 10 : 24);
        bind(0, flatDepth);
        fullScreen();
        glBindFramebuffer(GL_FRAMEBUFFER, sceneBuffer);
        glDrawBuffers(1, both);
        glViewport(0, 0, width, height);
        glEnable(GL_BLEND);
        glBlendFuncSeparate(GL_ZERO, GL_SRC_COLOR, GL_ZERO, GL_ONE);
        applyProgram->bind();
        applyProgram->setUniformValue("uOcclusion", 0);
        applyProgram->setUniformValue("uSceneDepth", 1);
        applyProgram->setUniformValue("uStrength", float(scene.world.occlusionStrength));
        bind(0, halfTexture);
        bind(1, flatDepth);
        fullScreen();
        glDrawBuffers(outputs, both);
        bind(1, depthOn ? depthTexture : 0);
    }

    glEnable(GL_DEPTH_TEST);
    if (r.grid) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glDepthMask(GL_FALSE);
        glDisable(GL_CULL_FACE);
        gridProgram->bind();
        gridProgram->setUniformValue("uView", view);
        gridProgram->setUniformValue("uProjection", lens);
        gridProgram->setUniformValue("uCentre", QVector3D(std::round(eye.x() / 10) * 10, 0, std::round(eye.z() / 10) * 10));
        gridProgram->setUniformValue("uExtent", std::clamp(std::abs(eye.y()) * 20.0f, 40.0f, 400.0f));
        gridProgram->setUniformValue("uLine", QVector3D(0.35f, 0.36f, 0.38f));
        glBindVertexArray(blank);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDepthMask(GL_TRUE);
    }

    if (anyBlended) {
        glEnable(GL_BLEND);
        glDepthMask(GL_FALSE);
        for (int pass = 0; pass < 2; ++pass) {
            // shadows lie on surfaces, so they go under everything else
            for (auto it = draws.rbegin(); it != draws.rend(); ++it) {
                if (!it->blended || (rendered && it->object->shading == Shading::Holdout) || (it->object->shading == Shading::ShadowCatcher) != (pass == 0)) continue;
                glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
                drawMesh(*it);
            }
        }
        glDisable(GL_CULL_FACE);
        for (const Object* o : particles) {
            const auto list = particlesAt(*o, scene.placement(*o, r.time, r.footageTime), r.time);
            if (list.empty()) continue;
            std::vector<float> data;
            data.reserve(list.size() * 8);
            for (const Particle& q : list) data.insert(data.end(), {q.position.x(), q.position.y(), q.position.z(), q.size, q.streak.x(), q.streak.y(), q.streak.z(), q.alpha});
            const bool add = o->particles == "sparks";
            particleProgram->bind();
            footageUniforms(*particleProgram);
            particleProgram->setUniformValue("uView", view);
            particleProgram->setUniformValue("uProjection", lens);
            particleProgram->setUniformValue("uDepthOn", occlude);
            particleProgram->setUniformValue("uOccluded", o->occluded);
            particleProgram->setUniformValue("uOcclusionBias", float(o->occlusionBias));
            const QColor c = o->color(r.time);
            particleProgram->setUniformValue("uBase", QVector4D(c.redF(), c.greenF(), c.blueF(), float(o->at(Opacity, r.time))));
            particleProgram->setUniformValue("uEmissionPower", float(o->at(Emission, r.time)));
            particleProgram->setUniformValue("uGlow", rendered ? float(o->glow) : 0.0f);
            particleProgram->setUniformValue("uAdd", add);
            glBlendFunc(GL_ONE, add ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
            glBindVertexArray(particleArray);
            glBindBuffer(GL_ARRAY_BUFFER, particleBuffer);
            glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(data.size() * 4), data.data(), GL_STREAM_DRAW);
            glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, GLsizei(list.size()));
        }
        glDepthMask(GL_TRUE);
    }

    // flatten
    glDisable(GL_CULL_FACE);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, sceneBuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, flatBuffer);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glDrawBuffers(1, both);
    glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    if (glowTargets) {
        const GLenum second[2] = {GL_NONE, GL_COLOR_ATTACHMENT1};
        glReadBuffer(GL_COLOR_ATTACHMENT1);
        glDrawBuffers(2, second);
        glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    }

    // outlines, and what is selected in the editor
    const auto trace = [&](const std::function<bool(const Object&)>& wanted, const QColor& color, double widthPixels, bool honest) {
        glBindFramebuffer(GL_FRAMEBUFFER, maskBuffer);
        glClearBufferfv(GL_COLOR, 0, black);
        glViewport(0, 0, width, height);
        glDisable(GL_BLEND);
        if (honest) glEnable(GL_DEPTH_TEST);
        else glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(-2.0f, -8.0f);
        maskProgram->bind();
        footageUniforms(*maskProgram);
        maskProgram->setUniformValue("uView", view);
        maskProgram->setUniformValue("uProjection", lens);
        maskProgram->setUniformValue("uDepthOn", honest && occlude);
        bool any = false;
        for (const Draw& d : draws) {
            if (!wanted(*d.object)) continue;
            any = true;
            maskProgram->setUniformValue("uModel", d.model);
            maskProgram->setUniformValue("uOccluded", d.object->occluded);
            maskProgram->setUniformValue("uOcclusionBias", float(d.object->occlusionBias));
            glBindVertexArray(d.gpu->vao);
            const MeshPart& part = d.mesh->parts[d.part];
            glDrawElements(GL_TRIANGLES, part.count, GL_UNSIGNED_INT, reinterpret_cast<void*>(size_t(part.first) * 4));
        }
        glDisable(GL_POLYGON_OFFSET_FILL);
        glDepthMask(GL_TRUE);
        glDisable(GL_DEPTH_TEST);
        if (!any) return;
        glBindFramebuffer(GL_FRAMEBUFFER, flatBuffer);
        glDrawBuffers(1, both);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        outlineProgram->bind();
        outlineProgram->setUniformValue("uMask", 0);
        outlineProgram->setUniformValue("uColor", QVector4D(linear(color), 1.0f));
        outlineProgram->setUniformValue("uWidth", float(widthPixels));
        bind(0, maskTexture);
        fullScreen();
    };
    if (r.mode != ViewMode::Wire) {
        for (const Object& o : scene.objects) {
            if (o.outlineWidth > 0 && rendered) trace([&](const Object& other) { return &other == &o; }, o.outlineColor, o.outlineWidth * height / 1080.0, true);
        }
    }
    if (!r.highlighted.isEmpty()) trace([&](const Object& o) { return r.highlighted.contains(o.id); }, r.highlight, 2.5, false);

    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    if (glowTargets && glows) {
        blurProgram->bind();
        blurProgram->setUniformValue("uPicture", 0);
        GLuint from = flatGlow;
        for (int level = 0; level < 3; ++level) {
            const int s = 4 << (level * 2 - (level ? 1 : 0)), w = std::max(1, width / s), h = std::max(1, height / s);
            glViewport(0, 0, w, h);
            for (int round = 0; round < 2; ++round) {
                for (int side = 0; side < 2; ++side) {
                    glBindFramebuffer(GL_FRAMEBUFFER, glowBuffer[level][side]);
                    bind(0, side ? glowTexture[level][0] : from);
                    blurProgram->setUniformValue("uStep", side ? QVector2D(0, 1.0f / h) : QVector2D(1.0f / w, 0));
                    fullScreen();
                }
                from = glowTexture[level][1];
            }
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, finishBuffer);
    glViewport(0, 0, width, height);
    finishProgram->bind();
    finishProgram->setUniformValue("uScene", 0);
    finishProgram->setUniformValue("uGlowOn", glowTargets && glows);
    finishProgram->setUniformValue("uGlowNear", 1);
    finishProgram->setUniformValue("uGlowMid", 2);
    finishProgram->setUniformValue("uGlowFar", 3);
    bind(2, 0, GL_TEXTURE_2D_ARRAY);
    bind(0, flatColor);
    for (int level = 0; level < 3; ++level) bind(1 + level, glowTexture[level][1]);
    fullScreen();
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    pixels.resize(size_t(width) * height * 4);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindVertexArray(0);
    if (const GLenum problem = glGetError(); problem != GL_NO_ERROR) {
        static int complaints = 0;
        if (complaints++ < 5) qWarning() << "[Spatial] graphics error" << Qt::hex << problem;
    }
    sweep();
    stats.lastMs = clock.nsecsElapsed() / 1.0e6;
    return true;
}

Engine* engine = nullptr;

Engine& theEngine() {
    if (!engine) {
        engine = new Engine;
        // the context has to go while qt is still around
        static bool registered = false;
        if (!registered) {
            registered = true;
            qAddPostRoutine([] { Renderer::release(); });
        }
    }
    return *engine;
}

} // namespace

namespace Renderer {

bool available(QString* why) {
    const bool ok = theEngine().start();
    if (!ok && why) *why = theEngine().error;
    return ok;
}

QString device() { return theEngine().device; }
Stats stats() { return theEngine().stats; }

QImage render(const RenderRequest& request) {
    std::vector<uint8_t> pixels;
    if (!theEngine().draw(request, pixels)) return {};
    QImage out(request.size, QImage::Format_RGBA8888);
    const size_t stride = size_t(request.size.width()) * 4;
    for (int y = 0; y < request.size.height(); ++y) std::memcpy(out.scanLine(y), pixels.data() + size_t(request.size.height() - 1 - y) * stride, stride);
    return out;
}

std::shared_ptr<const DecodedVideoFrame> renderLayer(const RenderRequest& request, double timestamp) {
    std::vector<uint8_t> pixels;
    if (!theEngine().draw(request, pixels)) return nullptr;
    auto out = std::make_shared<DecodedVideoFrame>();
    out->timestamp = timestamp;
    out->width = request.size.width();
    out->height = request.size.height();
    const size_t count = size_t(out->width) * out->height;
    out->rgbData.resize(count * 3);
    out->alphaData.resize(count);
    const uint8_t* from = pixels.data();
    uint8_t* rgb = out->rgbData.data();
    uint8_t* alpha = out->alphaData.data();
    uint8_t solid = 255;
    for (size_t i = 0; i < count; ++i) {
        rgb[i * 3] = from[i * 4];
        rgb[i * 3 + 1] = from[i * 4 + 1];
        rgb[i * 3 + 2] = from[i * 4 + 2];
        alpha[i] = from[i * 4 + 3];
        solid &= alpha[i];
    }
    out->hasAlpha = solid != 255;
    if (!out->hasAlpha) out->alphaData.clear();
    return out;
}

void release() {
    if (!engine) return;
    engine->stop();
    delete engine;
    engine = nullptr;
}

} // namespace Renderer

} // namespace Spatial
