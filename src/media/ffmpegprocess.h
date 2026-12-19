#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcessEnvironment>

namespace FFmpegProcess {
inline QString executable() {
#ifdef _WIN32
    const QString bundled = QDir(QCoreApplication::applicationDirPath()).filePath("ffmpeg.exe");
    return QFileInfo(bundled).isFile() ? bundled : QStringLiteral("ffmpeg.exe");
#else
    return QStringLiteral("ffmpeg");
#endif
}

inline QProcessEnvironment environment() {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
#ifdef _WIN32
    env.insert("PATH", "C:\\msys64\\mingw64\\bin;C:\\msys64\\usr\\bin;" + env.value("PATH"));
#else
    env.insert("PATH", "/usr/local/bin:/opt/homebrew/bin:/usr/bin:" + env.value("PATH"));
#endif
    return env;
}
} // namespace FFmpegProcess
