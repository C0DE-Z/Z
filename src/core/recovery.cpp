#include "core/recovery.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <QtGlobal>
#include <algorithm>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace {
constexpr const char* kFormat = "z-recovery";
constexpr int kFormatVersion = 1;

QJsonObject readJsonObject(const QString& path, QString* error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = file.errorString();
        return {};
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (!doc.isObject()) {
        if (error) *error = parseError.errorString();
        return {};
    }
    return doc.object();
}
} // namespace

RecoveryManager::RecoveryManager(QString directory) : dir(std::move(directory)) {
    session = QStringLiteral("%1-%2").arg(QCoreApplication::applicationPid()).arg(currentProcessStartMs());
}

QString RecoveryManager::defaultDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/recovery");
}

QString RecoveryManager::lockPath() const {
    return dir + QStringLiteral("/session-%1.lock").arg(session);
}

QString RecoveryManager::projectKey(const QString& originalPath) {
    const QString key = originalPath.isEmpty() ? QStringLiteral("untitled") : QFileInfo(originalPath).absoluteFilePath();
    return QString::fromLatin1(QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha1).toHex().left(12));
}

QString RecoveryManager::snapshotPath(const QString& originalPath) const {
    return dir + QStringLiteral("/autosave-%1-%2.json").arg(session, projectKey(originalPath));
}

bool RecoveryManager::beginSession() {
    if (!QDir().mkpath(dir)) return false;
    QSaveFile lock(lockPath());
    if (!lock.open(QIODevice::WriteOnly)) return false;
    QJsonObject info;
    info["pid"] = static_cast<qint64>(QCoreApplication::applicationPid());
    info["startedMs"] = currentProcessStartMs();
    info["app"] = QCoreApplication::applicationName();
    info["version"] = QCoreApplication::applicationVersion();
    lock.write(QJsonDocument(info).toJson(QJsonDocument::Compact));
    return lock.commit();
}

void RecoveryManager::endSession() {
    QDir folder(dir);
    for (const QString& name : folder.entryList({QStringLiteral("autosave-%1-*.json").arg(session)}, QDir::Files)) {
        folder.remove(name);
    }
    QFile::remove(lockPath());
}

bool RecoveryManager::writeSnapshot(const QByteArray& projectJson, const QString& originalPath, QString* error) {
    if (!QDir().mkpath(dir)) {
        if (error) *error = QStringLiteral("Cannot create %1").arg(dir);
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument projectDoc = QJsonDocument::fromJson(projectJson, &parseError);
    if (!projectDoc.isObject()) {
        if (error) *error = parseError.errorString();
        return false;
    }
    QJsonObject root;
    root["format"] = kFormat;
    root["version"] = kFormatVersion;
    root["originalPath"] = originalPath;
    root["savedAt"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    root["appVersion"] = QCoreApplication::applicationVersion();
    root["project"] = projectDoc.object();
    QSaveFile file(snapshotPath(originalPath));
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
    if (file.write(bytes) != bytes.size()) {
        if (error) *error = file.errorString();
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        if (error) *error = file.errorString();
        return false;
    }
    return true;
}

void RecoveryManager::removeSnapshot(const QString& originalPath) {
    QFile::remove(snapshotPath(originalPath));
}

bool RecoveryManager::readSnapshot(const QString& file, QJsonObject& project, QString* originalPath,
                                   QDateTime* savedAt, QString* error) {
    const QJsonObject root = readJsonObject(file, error);
    if (root.value("format").toString() != QLatin1String(kFormat) || !root.value("project").isObject()) {
        if (error && error->isEmpty()) *error = QStringLiteral("Not a Z recovery snapshot");
        return false;
    }
    project = root.value("project").toObject();
    if (originalPath) *originalPath = root.value("originalPath").toString();
    if (savedAt) *savedAt = QDateTime::fromString(root.value("savedAt").toString(), Qt::ISODateWithMs);
    return true;
}

std::vector<RecoveryManager::Snapshot> RecoveryManager::orphanedSnapshots() {
    std::vector<Snapshot> result;
    QDir folder(dir);
    if (!folder.exists()) return result;
    for (const QString& lockName : folder.entryList({QStringLiteral("session-*.lock")}, QDir::Files)) {
        const QString otherSession = lockName.mid(8, lockName.size() - 8 - 5);
        if (otherSession == session) continue;
        QString ignored;
        const QJsonObject info = readJsonObject(folder.filePath(lockName), &ignored);
        const qint64 pid = info.value("pid").toInteger(-1);
        const qint64 started = info.value("startedMs").toInteger(0);
        if (pid > 0 && processAlive(pid, started)) continue; // another running editor
        const QStringList snapshots = folder.entryList({QStringLiteral("autosave-%1-*.json").arg(otherSession)}, QDir::Files);
        if (snapshots.isEmpty()) {
            folder.remove(lockName); // ended unexpectedly with nothing to recover
            continue;
        }
        for (const QString& name : snapshots) {
            Snapshot snapshot;
            snapshot.file = folder.filePath(name);
            snapshot.sessionId = otherSession;
            snapshot.bytes = QFileInfo(snapshot.file).size();
            QJsonObject project;
            if (readSnapshot(snapshot.file, project, &snapshot.originalPath, &snapshot.savedAt)) {
                result.push_back(snapshot);
            }
        }
    }
    std::sort(result.begin(), result.end(), [](const Snapshot& a, const Snapshot& b) { return a.savedAt > b.savedAt; });
    return result;
}

void RecoveryManager::discard(const Snapshot& snapshot) {
    QFile::remove(snapshot.file);
    QDir folder(dir);
    if (folder.entryList({QStringLiteral("autosave-%1-*.json").arg(snapshot.sessionId)}, QDir::Files).isEmpty()) {
        folder.remove(QStringLiteral("session-%1.lock").arg(snapshot.sessionId));
    }
}

qint64 RecoveryManager::currentProcessStartMs() {
#ifdef _WIN32
    FILETIME creation, exitTime, kernel, user;
    if (GetProcessTimes(GetCurrentProcess(), &creation, &exitTime, &kernel, &user)) {
        ULARGE_INTEGER value;
        value.LowPart = creation.dwLowDateTime;
        value.HighPart = creation.dwHighDateTime;
        return static_cast<qint64>(value.QuadPart / 10000ULL); // 100 ns -> ms since 1601
    }
    return 0;
#else
    static const qint64 started = QDateTime::currentMSecsSinceEpoch();
    return started;
#endif
}

bool RecoveryManager::processAlive(qint64 pid, qint64 startedMs) {
#ifdef _WIN32
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (!process) return false;
    bool alive = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    if (alive && startedMs > 0) {
        // same pid reused by an unrelated process?
        FILETIME creation, exitTime, kernel, user;
        if (GetProcessTimes(process, &creation, &exitTime, &kernel, &user)) {
            ULARGE_INTEGER value;
            value.LowPart = creation.dwLowDateTime;
            value.HighPart = creation.dwHighDateTime;
            const qint64 created = static_cast<qint64>(value.QuadPart / 10000ULL);
            alive = std::llabs(created - startedMs) < 2000;
        }
    }
    CloseHandle(process);
    return alive;
#else
    Q_UNUSED(startedMs);
    return ::kill(static_cast<pid_t>(pid), 0) == 0;
#endif
}
