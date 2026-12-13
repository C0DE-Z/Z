#ifndef Z_CORE_LOGGING_H
#define Z_CORE_LOGGING_H

#include <atomic>
#include <cstdio>
#include <mutex>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QString>
#include <QtGlobal>

namespace AppLogging {
inline std::atomic_bool& enabledFlag() {
    static std::atomic_bool flag{true};
    return flag;
}

inline bool enabled() {
    return enabledFlag().load(std::memory_order_relaxed);
}

inline void setEnabled(bool value) {
    enabledFlag().store(value, std::memory_order_relaxed);
}

// Platform stderr writer (logging_platform.cpp).
void writeStderr(const char* data, size_t size);

// Messages also go to <app data>/logs/z.log so release builds, which have no
// console window, keep diagnostics. The previous run is kept as z.previous.log.
struct FileSink {
    std::mutex mutex;
    std::FILE* file = nullptr;
    QString path;
};

inline FileSink& fileSink() {
    static FileSink sink;
    return sink;
}

inline QString logFilePath() {
    return fileSink().path;
}

inline void messageHandler(QtMsgType type, const QMessageLogContext&, const QString& message) {
    if (!enabled() && (type == QtDebugMsg || type == QtInfoMsg)) {
        return;
    }

    const QByteArray local = message.toLocal8Bit() + '\n';
    writeStderr(local.constData(), static_cast<size_t>(local.size()));

    FileSink& sink = fileSink();
    std::lock_guard<std::mutex> lock(sink.mutex);
    if (sink.file) {
        const char* level = type == QtCriticalMsg ? "error" : type == QtFatalMsg ? "fatal" :
            type == QtWarningMsg ? "warning" : "info";
        const QByteArray line = QString("%1 [%2] %3\n")
            .arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs), level, message).toUtf8();
        std::fwrite(line.constData(), 1, static_cast<size_t>(line.size()), sink.file);
        std::fflush(sink.file);
    }
}

// Call after QApplication has its name set (the log folder depends on it).
inline void install() {
    FileSink& sink = fileSink();
    {
        std::lock_guard<std::mutex> lock(sink.mutex);
        if (!sink.file) {
            const QString folder = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/logs";
            if (QDir().mkpath(folder)) {
                const QString path = folder + "/z.log";
                const QString previous = folder + "/z.previous.log";
                QFile::remove(previous);
                QFile::rename(path, previous);
                sink.file = std::fopen(QFile::encodeName(path).constData(), "wb");
                if (sink.file) sink.path = path;
            }
        }
    }
    qInstallMessageHandler(messageHandler);
}
} 

#endif // Z_CORE_LOGGING_H
