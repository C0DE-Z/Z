#ifndef Z_CORE_LOGGING_H
#define Z_CORE_LOGGING_H

#include <atomic>
#include <cstdio>
#include <cstring>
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

// last step startup or shutdown reached, so a hang can say where it is.
// only pass string literals, the pointer outlives everything
inline std::atomic<const char*>& stepFlag() {
    static std::atomic<const char*> step{"starting"};
    return step;
}

inline void markStep(const char* step) {
    stepFlag().store(step, std::memory_order_relaxed);
}

inline const char* lastStep() {
    return stepFlag().load(std::memory_order_relaxed);
}

// platform stderr writer (logging_platform.cpp)
void writeStderr(const char* data, size_t size);

struct FileSink {
    std::mutex mutex;
    std::FILE* file = nullptr;
    QString path;
    long long bytes = 0;
};

inline FileSink& fileSink() {
    static FileSink sink;
    return sink;
}

inline QString logFilePath() {
    return fileSink().path;
}

constexpr long long kMaxLogBytes = 16LL * 1024 * 1024;
constexpr int kRotatedLogs = 2;

inline std::FILE* openLogFile(const QString& path) {
#ifdef _WIN32
    // the narrow fopen cant open a profile folder with characters outside the ansi code page
    return _wfopen(path.toStdWString().c_str(), L"wb");
#else
    return std::fopen(QFile::encodeName(path).constData(), "wb");
#endif
}

inline void rotateLocked(FileSink& sink) {
    if (sink.file) {
        std::fclose(sink.file);
        sink.file = nullptr;
    }
    for (int i = kRotatedLogs; i >= 1; --i) {
        const QString older = QString(sink.path).replace(".log", QString(".%1.log").arg(i));
        const QString newer = i == 1 ? sink.path : QString(sink.path).replace(".log", QString(".%1.log").arg(i - 1));
        QFile::remove(older);
        QFile::rename(newer, older);
    }
    sink.file = openLogFile(sink.path);
    sink.bytes = 0;
}

inline void messageHandler(QtMsgType type, const QMessageLogContext& context, const QString& message) {
    if (!enabled() && (type == QtDebugMsg || type == QtInfoMsg)) {
        return;
    }

    const QByteArray local = message.toLocal8Bit() + '\n';
    writeStderr(local.constData(), static_cast<size_t>(local.size()));

    FileSink& sink = fileSink();
    std::lock_guard<std::mutex> lock(sink.mutex);
    if (sink.file) {
        const char* level = type == QtCriticalMsg ? "error" : type == QtFatalMsg ? "fatal" :
            type == QtWarningMsg ? "warning" : type == QtInfoMsg ? "info" : "debug";
        // timestamp [level] [category] message. subsystems tag their messages
        // ("[Export] ...", "[Autosave] ..."); qt's own use their category
        const char* category = context.category && std::strcmp(context.category, "default") != 0 ? context.category : nullptr;
        const QByteArray line = (category
            ? QString("%1 [%2] [%3] %4\n").arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs), level,
                  QString::fromLatin1(category), message)
            : QString("%1 [%2] %3\n").arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs), level, message)).toUtf8();
        // a failed write (disk full, file removed) is ignored: logging must
        // never take the editor down
        if (std::fwrite(line.constData(), 1, static_cast<size_t>(line.size()), sink.file) == static_cast<size_t>(line.size())) {
            sink.bytes += line.size();
        }
        std::fflush(sink.file);
        if (sink.bytes > kMaxLogBytes) rotateLocked(sink);
    }
}

// call after QApplication has its name set (the log folder depends on it)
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
                sink.file = openLogFile(path);
                if (sink.file) sink.path = path;
            }
        }
    }
    qInstallMessageHandler(messageHandler);
}
} 

#endif // Z_CORE_LOGGING_H
