#pragma once

#include <QFileInfo>
#include <QString>
#include <QStringList>

// what the import dialog offers and drops accept. the decoder has the last word on each file
namespace MediaTypes {

inline const QStringList& videoSuffixes() {
    static const QStringList suffixes{"mp4", "m4v", "mov", "mkv", "avi", "webm", "flv", "ts", "mts", "m2ts",
                                      "mpg", "mpeg", "wmv", "3gp", "mxf", "ogv"};
    return suffixes;
}

// gif and apng play as animations, the rest are stills
inline const QStringList& imageSuffixes() {
    static const QStringList suffixes{"png", "jpg", "jpeg", "jpe", "jfif", "bmp", "tif", "tiff", "webp", "gif", "apng", "tga"};
    return suffixes;
}

inline const QStringList& audioSuffixes() {
    static const QStringList suffixes{"wav", "mp3", "flac", "m4a", "aac", "ogg", "oga", "opus", "aif", "aiff", "wma"};
    return suffixes;
}

inline bool isImportable(const QString& path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    return videoSuffixes().contains(suffix) || imageSuffixes().contains(suffix) || audioSuffixes().contains(suffix);
}

inline QString dialogFilter() {
    const auto patterns = [](const QStringList& suffixes) {
        QStringList out;
        for (const QString& suffix : suffixes) out << "*." + suffix;
        return out.join(' ');
    };
    const QString video = patterns(videoSuffixes());
    const QString images = patterns(imageSuffixes());
    const QString audio = patterns(audioSuffixes());
    return QString("All media (%1 %2 %3);;Video (%1);;Pictures and GIFs (%2);;Audio (%3);;All files (*)")
        .arg(video, images, audio);
}

} // namespace MediaTypes
