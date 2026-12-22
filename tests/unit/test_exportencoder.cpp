#include "media/exportencoder.h"
#include "test_checks.h"
#include <QCoreApplication>
#include <iostream>

namespace {
// true when the arguments hold `values` next to each other, in that order
bool hasRun(const QStringList& arguments, const QStringList& values) {
    for (qsizetype i = 0; i + values.size() <= arguments.size(); ++i) {
        if (arguments.mid(i, values.size()) == values) return true;
    }
    return false;
}

EncoderSpec specFor(ExportEncoder encoder) {
    EncoderSpec spec;
    spec.width = 1920;
    spec.height = 1080;
    spec.fps = 30.0;
    spec.crf = 18;
    spec.encoder = encoder;
    spec.input = ExportPixelInput::Yuv420;
    spec.outputPath = "out.mp4";
    return spec;
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    // the two encoders that shipped before keep their exact settings, so old and new exports match
    const QStringList x264 = ExportEncoding::buildArguments(specFor(ExportEncoder::X264));
    Z_REQUIRE(hasRun(x264, {"-c:v", "libx264", "-preset", "medium", "-crf", "18", "-pix_fmt", "yuv420p", "-threads", "0",
                           "-movflags", "+faststart", "out.mp4"}));
    const QStringList nvenc = ExportEncoding::buildArguments(specFor(ExportEncoder::Nvenc));
    Z_REQUIRE(hasRun(nvenc, {"-c:v", "h264_nvenc", "-preset", "p5", "-tune", "hq", "-rc", "vbr", "-cq", "19", "-b:v", "0",
                            "-pix_fmt", "yuv420p", "-movflags", "+faststart", "out.mp4"}));

    const QStringList quickSync = ExportEncoding::buildArguments(specFor(ExportEncoder::QuickSync));
    Z_REQUIRE(hasRun(quickSync, {"-c:v", "h264_qsv"}) && hasRun(quickSync, {"-global_quality", "18"}) &&
              hasRun(quickSync, {"-pix_fmt", "nv12"}));
    const QStringList amf = ExportEncoding::buildArguments(specFor(ExportEncoder::Amf));
    Z_REQUIRE(hasRun(amf, {"-c:v", "h264_amf"}) && hasRun(amf, {"-rc", "cqp", "-qp_i", "18", "-qp_p", "18", "-qp_b", "20"}));
    const QStringList videoToolbox = ExportEncoding::buildArguments(specFor(ExportEncoder::VideoToolbox));
    Z_REQUIRE(hasRun(videoToolbox, {"-c:v", "h264_videotoolbox", "-q:v", "64"}));

    // every encoder tags the same colour and writes one output
    for (const QStringList& arguments : {x264, nvenc, quickSync, amf, videoToolbox}) {
        Z_REQUIRE(hasRun(arguments, {"-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709"}));
        Z_REQUIRE(arguments.count("-c:v") == 1 && arguments.last() == "out.mp4");
    }

    // quality stays in the range each encoder accepts
    Z_REQUIRE(hasRun(ExportEncoding::videoArguments(ExportEncoder::QuickSync, 0), {"-global_quality", "1"}));
    Z_REQUIRE(hasRun(ExportEncoding::videoArguments(ExportEncoder::Amf, 51), {"-qp_b", "51"}));
    Z_REQUIRE(hasRun(ExportEncoding::videoArguments(ExportEncoder::VideoToolbox, 51), {"-q:v", "1"}));
    Z_REQUIRE(ExportEncoding::nvencCqForCrf(51) == 51);

    // transparency is always ProRes, whatever was picked
    EncoderSpec alpha = specFor(ExportEncoder::QuickSync);
    alpha.preserveAlpha = true;
    alpha.outputPath = "out.mov";
    const QStringList prores = ExportEncoding::buildArguments(alpha);
    Z_REQUIRE(hasRun(prores, {"-c:v", "prores_ks", "-profile:v", "4444"}) && !prores.contains("h264_qsv"));

    Z_REQUIRE(ExportEncoding::label(ExportEncoder::X264) == "x264" && ExportEncoding::label(ExportEncoder::Nvenc) == "NVENC");
    Z_REQUIRE(ExportEncoding::label(ExportEncoder::QuickSync) == "Quick Sync");

    // no probe is needed for these, so no ffmpeg either
    const QString missing = "z-test-no-such-ffmpeg";
    Z_REQUIRE(ExportEncoding::resolve(ExportEncoder::X264, false, missing) == ExportEncoder::X264);
    Z_REQUIRE(ExportEncoding::resolve(ExportEncoder::Nvenc, true, missing) == ExportEncoder::X264);
    // an encoder that cannot even start falls back, and the failure is not remembered as a verdict
    for (int attempt = 0; attempt < 2; ++attempt) {
        for (const ExportEncoder choice : {ExportEncoder::Auto, ExportEncoder::Nvenc, ExportEncoder::QuickSync,
                                           ExportEncoder::Amf, ExportEncoder::VideoToolbox}) {
            Z_REQUIRE(ExportEncoding::resolve(choice, false, missing) == ExportEncoder::X264);
        }
    }
    Z_REQUIRE(!ExportEncoding::resolveNvenc(ExportEncoder::QuickSync, false, missing));
    // a cancelled probe gives up straight away
    Z_REQUIRE(ExportEncoding::resolve(ExportEncoder::Nvenc, false, missing, [] { return true; }) == ExportEncoder::X264);

    std::cout << "[PASS] test_exportencoder\n";
    return 0;
}
