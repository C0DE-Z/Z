#ifndef MEDIAEXPORTER_H
#define MEDIAEXPORTER_H

#include <QString>
#include <QSize>
#include <functional>
#include <optional>
#include <QWidget>
#include "media/exportencoder.h"

class GLWidget;

struct ExportSettings {
    QString outputPath;
    int width = 1920;
    int height = 1080;
    double fps = 30.0;
    int crf = 22;
    double startTime = 0.0;
    double duration = 0.0;
    bool includeAudio = true;
    // The sample peak ceiling takes priority over the loudness target.
    bool normalizeLoudness = false;
    double loudnessTarget = -23.0;   // LUFS
    double peakCeiling = -1.0;       // dBFS (sample peak)
    // Sequence markers in the range become chapters (MP4 / MOV), named after
    // the markers; each runs to the next marker or the end.
    bool chapters = false;
    bool preserveAlpha = false;
    ExportEncoder encoder = ExportEncoder::Auto;
};

class MediaExporter {
public:
    using FramePreparation = std::function<QString(double, QSize, const std::function<bool()>&)>;
    using SpaceProbe = std::function<qint64(const QString&)>;
    static void exportVideo(
        QWidget* parentWindow,
        const QString& activeClipId,
        const QString& projectPath,
        GLWidget* glWidget,
        std::function<void(double)> scrubCallback,
        std::function<void()> togglePlaybackCallback,
        bool wasPlaying,
        double markIn = -1.0,
        double markOut = -1.0,
        // The sequence frame and rate (Sequence Settings); invalid/0: the
        // active clip's.
        QSize sequenceSize = QSize(),
        double sequenceFps = 0.0,
        FramePreparation prepareFrame = {},
        std::function<void(const QString&, const QString&)> published = {},
        std::function<void()> canceled = {},
        SpaceProbe availableBytes = {}
    );

private:
    static std::optional<ExportSettings> chooseDestination(QWidget* parent, const QString& projectPath,
        int width, int height, double fps, double duration, double markIn, double markOut);
};

#endif // MEDIAEXPORTER_H
