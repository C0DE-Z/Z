#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QStringList>

namespace AppPaths {

// the bundled shader library, wherever this kind of install keeps it
inline QString pluginsDirectory() {
    const QDir appDir(QCoreApplication::applicationDirPath());
    const QStringList candidates = {
        appDir.filePath("plugins"),              // windows packages and build trees
        appDir.filePath("../Resources/plugins"), // mac bundle
        appDir.filePath("../share/z/plugins"),   // unix install prefix
        QDir::current().filePath("plugins"),     // started from the source tree
    };
    for (const QString& candidate : candidates) {
        if (QDir(candidate).exists()) return QDir::cleanPath(candidate);
    }
    return QDir::cleanPath(candidates.front());
}

} // namespace AppPaths
