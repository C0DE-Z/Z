#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QStandardPaths>

namespace FFmpegProcess {

// the ffmpeg cli does the encoding. the copy shipped with the app wins
inline QString executable() {
#ifdef Q_OS_WIN
    const QString name = QStringLiteral("ffmpeg.exe");
#else
    const QString name = QStringLiteral("ffmpeg");
#endif
    const QDir appDir(QCoreApplication::applicationDirPath());
    // a mac bundle may keep helpers in resources next to the shaders
    for (const QString& bundled : {appDir.filePath(name), appDir.filePath("../Resources/" + name)}) {
        if (QFileInfo(bundled).isFile()) return QDir::cleanPath(bundled);
    }
    QString found = QStandardPaths::findExecutable(name);
#ifndef Q_OS_WIN
    // apps started from finder or a launcher dont get the shells path
    if (found.isEmpty()) {
        found = QStandardPaths::findExecutable(name, {"/opt/homebrew/bin", "/usr/local/bin", "/usr/bin", "/opt/local/bin"});
    }
#endif
    // let QProcess report the failure if its nowhere to be found
    return found.isEmpty() ? name : found;
}

inline QProcessEnvironment environment() {
    return QProcessEnvironment::systemEnvironment();
}

} // namespace FFmpegProcess
