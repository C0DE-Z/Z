#ifndef MEDIAIMPORTER_H
#define MEDIAIMPORTER_H

#include <QString>
#include <atomic>
#include <functional>

class MediaImporter {
public:
    using ProgressCallback = std::function<void(double progress)>;

    // normal editing reads the validated source directly. this legacy-named
    // entry point remains so existing project/import code keeps its api
    static QString transcodeToStandardMov(const QString& sourcePath, ProgressCallback progressCallback = {});
    static QString standardizedImportDir();
    static QString standardizedImportPathForSource(const QString& sourcePath);
    static bool isUsableVideoFile(const QString& path);
    // a separate opaque interframe proxy used only by datamosh. normal
    // editing continues to use the original media, including source alpha
    static QString datamoshProxyPathForSource(const QString& sourcePath);
    // compatible h.264 I/P streams need no proxy
    static bool isDatamoshDirectSourceEligible(const QString& sourcePath);
    static QString transcodeToDatamoshProxy(const QString& sourcePath, ProgressCallback progressCallback = {},
                                             const std::atomic_bool* cancel = nullptr);
};

#endif // MEDIAIMPORTER_H
