#include "test_checks.h"
#include "media/datamoshtransition.h"
#include "media/mediaimporter.h"
#include "engine/videodecoder.h"
#include "engine/builtintransitions.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <cmath>
#include <cstdio>

namespace {
using ZTest::check;
using ZTest::failures;
bool makeClip(const QString& path, const QString& source, double seconds) {
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-y", "-hide_banner", "-loglevel", "error", "-f", "lavfi", "-i",
                            QString("%1=size=320x240:rate=30").arg(source), "-t", QString::number(seconds),
                            "-c:v", "libx264", "-pix_fmt", "yuv420p", "-g", "15", path});
    return ffmpeg.waitForFinished(60000) && ffmpeg.exitCode() == 0;
}

struct Picture {
    std::vector<uint8_t> rgb;
    int width = 0;
    int height = 0;
};

bool frameAt(const QString& path, double time, Picture& out) {
    VideoDecoder decoder;
    if (!decoder.openFile(path.toStdString(), false, false)) return false;
    DecodedVideoFrame frame;
    if (!decoder.decodeFrameAt(time, frame) || frame.rgbData.empty()) return false;
    out.rgb = frame.rgbData;
    out.width = frame.width;
    out.height = frame.height;
    return true;
}

double difference(const Picture& a, const Picture& b) {
    if (a.rgb.size() != b.rgb.size() || a.rgb.empty()) return 1e9;
    double sum = 0.0;
    for (size_t i = 0; i < a.rgb.size(); ++i) sum += std::abs(int(a.rgb[i]) - int(b.rgb[i]));
    return sum / static_cast<double>(a.rgb.size());
}

double meanLevel(const Picture& p) {
    double sum = 0.0;
    for (uint8_t v : p.rgb) sum += v;
    return p.rgb.empty() ? 0.0 : sum / p.rgb.size();
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true); // cache goes to a test location
    QTemporaryDir temp;
    const QString a = temp.filePath("a.mp4");
    const QString b = temp.filePath("b.mp4");
    // a: still-ish colour bars; B: strongly moving content (motion vectors to steal)
    if (!makeClip(a, "testsrc2", 4.0) || !makeClip(b, "mandelbrot", 4.0)) {
        std::printf("skip: FFmpeg CLI not available to generate test clips\n");
        return 0;
    }

    // the engine reads datamosh eligibility off its own probe instead of opening every import twice.
    // it has to agree with the importer, which still decides for proxies
    {
        const QString plain = temp.filePath("plain.mp4");
        const QString matroska = temp.filePath("plain.mkv");
        QProcess ffmpeg;
        ffmpeg.start("ffmpeg", {"-y", "-hide_banner", "-loglevel", "error", "-f", "lavfi", "-i", "testsrc2=size=320x240:rate=30",
                                "-t", "1", "-c:v", "libx264", "-bf", "0", "-pix_fmt", "yuv420p", plain});
        const bool made = ffmpeg.waitForFinished(60000) && ffmpeg.exitCode() == 0;
        ffmpeg.start("ffmpeg", {"-y", "-hide_banner", "-loglevel", "error", "-i", plain, "-c", "copy", matroska});
        const bool remuxed = made && ffmpeg.waitForFinished(60000) && ffmpeg.exitCode() == 0;
        check(remuxed, "clips for the eligibility check were written");
        for (const QString& path : {a, plain, matroska}) {
            VideoDecoder decoder;
            const bool probed = decoder.probeFile(path.toStdString(), false);
            const bool direct = probed && decoder.allowsPacketEdits() && path.endsWith(".mp4", Qt::CaseInsensitive);
            check(probed && direct == MediaImporter::isDatamoshDirectSourceEligible(path),
                  "the decoder's probe and the importer agree on packet datamosh eligibility");
        }
        check(MediaImporter::isDatamoshDirectSourceEligible(plain) && !MediaImporter::isDatamoshDirectSourceEligible(a) &&
              !MediaImporter::isDatamoshDirectSourceEligible(matroska), "eligible and ineligible sources were both covered");
    }

    // catalogue: codec transitions have parameters and are distinct ids
    check(BuiltinTransitions::find("datamosh_melt") && BuiltinTransitions::find("datamosh_bloom_transition"), "datamosh transitions registered");
    check(BuiltinTransitions::isRetiredPluginId("datamosh_transition"), "fake shader datamosh is retired");

    DatamoshTransition::Request request;
    request.leftPath = a;
    request.leftSourceStart = 2.0;
    request.leftDuration = 1.0;
    request.rightPath = b;
    request.rightSourceStart = 0.0;
    request.rightDuration = 1.0;
    request.fps = 30.0;
    request.width = 320;
    request.height = 240;
    request.moshLength = 0.6;

    const auto layout = DatamoshTransition::plan(request);
    check(layout.totalFrames() == 60 && layout.keyframeB == 30 && layout.recoveryKeyframe == 48, "frame plan: 30 A + 30 B, recovery at 48");

    for (int styleIndex = 0; styleIndex < 2; ++styleIndex) {
        request.style = styleIndex == 0 ? DatamoshTransition::Style::Melt : DatamoshTransition::Style::Bloom;
        const char* styleName = styleIndex == 0 ? "melt" : "bloom";
        QFile::remove(DatamoshTransition::cachePath(request));
        const auto result = DatamoshTransition::render(request);
        std::printf("info: %s: ok=%d frames=%d dropped=%d repeated=%d error='%s'\n", styleName, result.ok, result.frames,
                    result.droppedPackets, result.repeatedPackets, qPrintable(result.error));
        check(result.ok, "datamosh render succeeds");
        if (!result.ok) continue;
        if (const QString shots = qEnvironmentVariable("Z_TEST_SNAPSHOT_DIR"); !shots.isEmpty()) {
            QFile::remove(shots + QString("/datamosh_%1.mp4").arg(styleName));
            QFile::copy(result.path, shots + QString("/datamosh_%1.mp4").arg(styleName));
        }
        check(result.frames == 60, "rendered frame count matches the transition length (no lost or extra frames)");

        Picture lastA, cleanB0, cleanB10, cleanRecovery, moshed2, moshed10, recovered, firstOut;
        const double f = 1.0 / 30.0;
        frameAt(a, 2.0 + 29 * f + 0.5 * f, lastA);
        frameAt(b, 0.0 + 0.5 * f, cleanB0);
        frameAt(b, 10 * f + 0.5 * f, cleanB10);
        frameAt(b, 18 * f + 0.5 * f, cleanRecovery);
        frameAt(result.path, 0.5 * f, firstOut);
        frameAt(result.path, 32 * f + 0.5 * f, moshed2);
        frameAt(result.path, 40 * f + 0.5 * f, moshed10);
        frameAt(result.path, 50 * f + 0.5 * f, recovered);
        Picture cleanB20;
        frameAt(b, 20 * f + 0.5 * f, cleanB20);
        const double dMoshVsB = difference(moshed2, cleanB0);
        const double dMoshVsA = difference(moshed2, lastA);
        const double dLaterVsB = difference(moshed10, cleanB10);
        const double dRecovered = difference(recovered, cleanB20);
        std::printf("info: %s: after cut |mosh-A|=%.1f |mosh-B|=%.1f; 10 frames in |mosh-B|=%.1f; after recovery |out-B|=%.1f; mean levels %.1f %.1f\n",
                    styleName, dMoshVsA, dMoshVsB, dLaterVsB, dRecovered, meanLevel(moshed2), meanLevel(moshed10));
        check(meanLevel(firstOut) > 10.0 && meanLevel(moshed2) > 10.0 && meanLevel(moshed10) > 10.0, "no black frames in the transition");
        check(dMoshVsA < dMoshVsB, "after the cut the picture is still built from A (B's keyframe was removed)");
        check(dLaterVsB > 8.0, "moshed frames differ from clean B (B's motion is applied to the wrong picture)");
        check(difference(moshed2, moshed10) > 2.0, "the mosh moves (motion vectors keep being applied)");
        check(dRecovered < 6.0, "the recovery keyframe restores clean B");
        // cache reuse
        const auto again = DatamoshTransition::render(request);
        check(again.ok && again.path == result.path, "a second render reuses the cached clip");
    }

    // melt with a hold: a's picture stays for the held frames, then moves
    request.style = DatamoshTransition::Style::Melt;
    request.holdOutgoing = 6;
    QFile::remove(DatamoshTransition::cachePath(request));
    const auto held = DatamoshTransition::render(request);
    check(held.ok && held.frames == 60, "melt with hold renders every frame");
    if (held.ok) {
        const double f = 1.0 / 30.0;
        Picture lastA, heldFrame, afterHold;
        frameAt(a, 2.0 + 29 * f + 0.5 * f, lastA);
        frameAt(held.path, 34 * f + 0.5 * f, heldFrame);
        frameAt(held.path, 44 * f + 0.5 * f, afterHold);
        std::printf("info: hold: |held-A|=%.1f |after-held|=%.1f\n", difference(heldFrame, lastA), difference(afterHold, heldFrame));
        check(difference(heldFrame, lastA) < 3.0, "held frames show A's last picture");
        check(difference(afterHold, heldFrame) > 2.0, "after the hold B's motion moves the picture");
    }
    request.holdOutgoing = 0;

    // missing source: a clear error, no crash
    request.leftPath = temp.filePath("missing.mp4");
    const auto missing = DatamoshTransition::render(request);
    check(!missing.ok && !missing.error.isEmpty(), "missing source reports an error");

    std::printf(failures ? "%d FAILURE(S)\n" : "All transition tests passed\n", failures);
    return failures ? 1 : 0;
}
