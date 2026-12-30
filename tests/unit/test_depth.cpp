#include "engine/depthmodel.h"
#include "engine/videodecoder.h"
#include "spatial/depthstore.h"
#include "test_checks.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>

#include <cmath>
#include <random>

using namespace Spatial;
using ZTest::check;

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

constexpr int W = 112, H = 63;

// a near block in front of a slope, with a scale and an offset the network would change every frame
std::vector<float> fake(double block, float gain, float offset, std::mt19937* noise = nullptr) {
    std::vector<float> out(W * H);
    std::normal_distribution<float> wobble(0, 0.01f);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        float v = 0.2f + 0.3f * y / H;
        if (x > block && x < block + 30 && y > 15) v = 0.9f;
        out[size_t(y) * W + x] = (v + (noise ? wobble(*noise) : 0)) * gain + offset;
    }
    return out;
}

double difference(const DepthMap& a, const DepthMap& b, int fromX, int toX) {
    double sum = 0;
    int n = 0;
    for (int y = 0; y < a.height; ++y) for (int x = fromX * a.width / W; x < toX * a.width / W; ++x) {
        sum += std::abs(int(a.values[size_t(y) * a.width + x]) - int(b.values[size_t(y) * a.width + x])) / 65535.0;
        ++n;
    }
    return sum / n;
}

void testLine() {
    DepthLine::Settings plain;
    plain.refineEdges = false;
    plain.smoothing = 0;
    DepthLine line(plain);
    const DepthMap first = line.next(fake(20, 1, 0), W, H, 0, {}, 0, 0);
    DepthMap last;
    for (int i = 1; i < 60; ++i) last = line.next(fake(20 + i * 0.5, 1 + 0.4f * std::sin(i * 0.9f), 0.3f * std::cos(i * 1.7f)), W, H, i / 30.0, {}, 0, 0);
    check(difference(first, last, 85, W) < 0.02, "a changing scale and offset doesnt make the background pump");
    check(first.sample(0.3, 0.7) > first.sample(0.9, 0.7) + 0.2, "near stays near");
    line.next(std::vector<float>(fake(20, -1, 1)), W, H, 3, {}, 0, 0);
    check(line.lastWasCut(), "a completely different picture is a cut");

    std::mt19937 rng(3);
    DepthLine::Settings smooth = plain;
    smooth.smoothing = 1;
    DepthLine rough(plain), calm(smooth);
    double before = 0, after = 0;
    DepthMap ra, ca;
    for (int i = 0; i < 20; ++i) {
        const auto raw = fake(20, 1, 0, &rng);
        const DepthMap r = rough.next(raw, W, H, i / 30.0, {}, 0, 0), c = calm.next(raw, W, H, i / 30.0, {}, 0, 0);
        if (i > 5) {
            before += difference(ra, r, 0, W);
            after += difference(ca, c, 0, W);
        }
        ra = r;
        ca = c;
    }
    check(after < before * 0.5, "smoothing calms the flicker down");

    // a soft edge from the network snaps to the edge in the picture
    DepthLine::Settings sharp;
    sharp.smoothing = 0;
    std::vector<float> soft(W * H), luma(size_t(768) * 432);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) soft[size_t(y) * W + x] = std::clamp((x - 54) / 4.0f, 0.0f, 1.0f);
    for (int y = 0; y < 432; ++y) for (int x = 0; x < 768; ++x) luma[size_t(y) * 768 + x] = x < 384 ? 0.2f : 0.8f;
    const DepthMap crisp = DepthLine(sharp).next(soft, W, H, 0, luma, 768, 432);
    // the network spreads the step over four of its pixels, about 27 of these
    const auto at = [&](int x) { return crisp.values[size_t(crisp.height / 2) * crisp.width + x] / 65535.0; };
    const double jump = at(385) - at(382), whole = at(760) - at(8);
    std::printf("info: %.0f%% of the step sits on the edge, the network had %.0f%%\n", jump / whole * 100, 3.0 / (4.0 * 768 / W) * 100);
    check(crisp.width == 768 && jump > whole * 0.4, "edges follow the footage");
    sharp.width = 0;
    const DepthMap wide = DepthLine(sharp).next(std::vector<float>(size_t(96) * 96, 0.5f), 96, 96, 0, luma, 768, 432);
    check(wide.width == 128 && wide.height == 72, "a square map gets the shape of the footage back");
}

void testStore() {
    QTemporaryDir dir;
    DepthStore::setRoot(dir.path());
    const QString media = dir.filePath("clip.mp4");
    QFile f(media);
    check(f.open(QIODevice::WriteOnly) && f.write("x") == 1, "media stand-in");
    f.close();
    DepthLine line({});
    const DepthMap map = line.next(fake(30, 1, 0), W, H, 1.0, {}, 0, 0);
    {
        auto store = DepthStore::open(media, "small");
        DepthMap other = map;
        check(store->put(map), "store a map");
        other.time = 1.0 + 1 / 30.0;
        store->put(other);
    }
    auto store = DepthStore::open(media, "small");
    const auto back = store->at(1.01, 1 / 30.0);
    int worst = 0;
    for (size_t i = 0; back && i < map.values.size(); ++i) worst = std::max(worst, std::abs(int(back->values[i]) - int(map.values[i])));
    check(back && back->width == map.width && worst < 16, "it reads back from disk");
    check(store->at(1.0 + 1 / 30.0, 1 / 30.0)->time > 1.03 && !store->at(0.9, 1 / 30.0) && !store->at(1.2, 1 / 30.0), "each time gets its own map or none");
    check(DepthStore::open(media, "small") == store && DepthStore::open(media, "other") != store, "settings keep apart");
    QFile broken(QDir(store->folder()).filePath("5000000.zd"));
    check(broken.open(QIODevice::WriteOnly) && broken.write("junk") == 4, "write junk");
    broken.close();
    check(!DepthStore(store->folder()).at(5.0, 0.1), "a damaged file is no map");
    store->erase(0, 10);
    check(!store->at(1.0, 0.1) && DepthStore::bytesOnDisk() < 100, "erased maps are gone from disk");
    DepthStore::setRoot({});
}

// with a model at hand: Z_TEST_DEPTH_MODEL, and Z_TEST_DEPTH_VIDEO to look at real footage
void testModel() {
    QString error;
    DepthModel none;
    check(!none.load("nowhere.onnx", DepthModel::Backend::Automatic, &error) && !error.isEmpty(), "a missing model says so");
    const QString path = qEnvironmentVariable("Z_TEST_DEPTH_MODEL"), video = qEnvironmentVariable("Z_TEST_DEPTH_VIDEO");
    if (path.isEmpty() || video.isEmpty()) {
        std::printf("skip: no depth model given\n");
        return;
    }
    const QString shots = qEnvironmentVariable("Z_SPATIAL_SHOTS");
    for (const auto backend : {DepthModel::Backend::Gpu, DepthModel::Backend::Cpu}) {
        for (const int detail : {294, 518}) {
            DepthModel model;
            QElapsedTimer clock;
            clock.start();
            if (!model.load(path, backend, &error)) {
                std::printf("info: %s\n", qPrintable(error));
                check(backend == DepthModel::Backend::Gpu, "every machine can run it on the processor");
                continue;
            }
            const double loading = clock.elapsed();
            VideoDecoder decoder;
            if (!decoder.openFile(video.toStdString(), false, false)) return;
            DepthLine line({});
            double inference = 0, finishing = 0, decoding = 0;
            const int frames = backend == DepthModel::Backend::Gpu ? 20 : 4;
            DepthModel::Raw raw;
            for (int i = 0; i < frames; ++i) {
                DecodedVideoFrame frame;
                clock.restart();
                if (!decoder.decodeFrameAt(1.0 + i / 30.0, frame)) break;
                decoding += clock.nsecsElapsed() / 1e6;
                clock.restart();
                if (!model.infer(frame, detail, raw, &error)) {
                    std::printf("info: %s\n", qPrintable(error));
                    break;
                }
                if (i) inference += clock.nsecsElapsed() / 1e6;
                clock.restart();
                static std::vector<float> luma;
                luma.resize(size_t(frame.width) * frame.height);
                for (int y = 0; y < frame.height; ++y) for (int x = 0; x < frame.width; ++x) {
                    const uint8_t* p = &frame.rgbData[(size_t(frame.height - 1 - y) * frame.width + x) * 3];
                    luma[size_t(y) * frame.width + x] = (p[0] * 0.299f + p[1] * 0.587f + p[2] * 0.114f) / 255.0f;
                }
                const DepthMap map = line.next(raw.values, raw.width, raw.height, i / 30.0, luma, frame.width, frame.height);
                finishing += clock.nsecsElapsed() / 1e6;
                if (!shots.isEmpty() && (i == 0 || i == frames - 1)) {
                    map.picture(true).save(QString("%1/depth-%2-%3-%4.png").arg(shots, model.device().left(3)).arg(detail).arg(i));
                    QImage(frame.rgbData.data(), frame.width, frame.height, frame.width * 3, QImage::Format_RGB888).copy().convertToFormat(QImage::Format_RGB32).save(QString("%1/depth-frame-%2.png").arg(shots).arg(i));
                }
            }
            check(raw.width > 100 && *std::max_element(raw.values.begin(), raw.values.end()) > *std::min_element(raw.values.begin(), raw.values.end()), "the model returns a map");
            std::printf("bench: %s at %d (%dx%d): load %.0f ms, decode %.1f, inference %.1f, finish %.1f ms a frame\n", qPrintable(model.device()), detail, raw.width, raw.height,
                        loading, decoding / frames, inference / std::max(1, frames - 1), finishing / frames);
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
    // windows slows down processes without a window, which makes a mess of the numbers
    PROCESS_POWER_THROTTLING_STATE full{PROCESS_POWER_THROTTLING_CURRENT_VERSION, PROCESS_POWER_THROTTLING_EXECUTION_SPEED, 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &full, sizeof full);
#endif
    testLine();
    testStore();
    testModel();
    if (ZTest::failures) std::printf("%d FAILURE(S)\n", ZTest::failures);
    return ZTest::failures ? 1 : 0;
}
