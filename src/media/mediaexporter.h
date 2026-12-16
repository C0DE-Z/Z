#ifndef MEDIAEXPORTER_H
#define MEDIAEXPORTER_H

#include <QString>
#include <QSize>
#include <functional>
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
    // Loudness normalization (Premiere's export Effects > Loudness
    // Normalization): the soundtrack is measured (ITU-R BS.1770) and its
    // master gain set so the integrated loudness reaches the target, unless
    // that would push the sample peak above the ceiling.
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
    static void exportVideo(
        QWidget* parentWindow,
        const QString& activeClipId,
        const QString& activeFilePath,
        GLWidget* glWidget,
        std::function<void(double)> scrubCallback,
        std::function<void()> togglePlaybackCallback,
        bool wasPlaying,
        double markIn = -1.0,
        double markOut = -1.0,
        // The sequence frame and rate (Sequence Settings); invalid/0: the
        // active clip's.
        QSize sequenceSize = QSize(),
        double sequenceFps = 0.0
    );
};

#endif // MEDIAEXPORTER_H
