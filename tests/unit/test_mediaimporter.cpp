#include "media/mediaimporter.h"
#include "engine/videodecoder.h"
#include <QFileInfo>
#include <QTemporaryFile>
#include "test_checks.h"
#include <iostream>

int main() {
    const QString source = QStringLiteral("C:/tmp/transparent_clip.png");
    const QString path = MediaImporter::standardizedImportPathForSource(source);

    Z_REQUIRE(path.endsWith(".mov", Qt::CaseInsensitive));
    Z_REQUIRE(path.contains("transparent_clip"));
    Z_REQUIRE(!path.endsWith(".mp4", Qt::CaseInsensitive));

    const QString datamoshPath = MediaImporter::datamoshProxyPathForSource(source);
    Z_REQUIRE(datamoshPath.endsWith("_datamosh.mp4", Qt::CaseInsensitive));
    Z_REQUIRE(datamoshPath.contains("transparent_clip"));
    Z_REQUIRE(datamoshPath != path);
    Z_REQUIRE(!MediaImporter::isDatamoshDirectSourceEligible(source));

    // Neutral settings must not switch decoders.
    Z_REQUIRE(!VideoDecoder::hasEffectiveDatamoshSettings(true, 0.0, 0.0, 1, 0.0));
    Z_REQUIRE(!VideoDecoder::hasEffectiveDatamoshSettings(true, 0.0, 1.0, 1, 0.0));
    Z_REQUIRE(VideoDecoder::hasEffectiveDatamoshSettings(true, 0.0, 1.0, 2, 0.0));
    Z_REQUIRE(VideoDecoder::hasEffectiveDatamoshSettings(true, 1.0, 0.0, 1, 0.0));
    Z_REQUIRE(VideoDecoder::hasEffectiveDatamoshSettings(true, 0.0, 0.0, 1, 0.01));

    // Normal imports retain their own validated source format rather than
    // creating an opaque video-only cache or a YUVA ProRes intermediate.
    Z_REQUIRE(MediaImporter::transcodeToStandardMov(source).isEmpty());

    QTemporaryFile incompleteMedia;
    Z_REQUIRE(incompleteMedia.open());
    Z_REQUIRE(incompleteMedia.write("not a media container") > 0);
    incompleteMedia.flush();
    Z_REQUIRE(!MediaImporter::isUsableVideoFile(incompleteMedia.fileName()));

    std::cout << "[PASS] test_mediaimporter_standardized_mov_output\n";
    return 0;
}
