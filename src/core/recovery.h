#pragma once

// recover only abandoned sessions. snapshots never replace the project file

#include <QByteArray>
#include <QDateTime>
#include <QJsonObject>
#include <QString>
#include <vector>

class RecoveryManager {
public:
    struct Snapshot {
        QString file;          // snapshot path in the recovery folder
        QString originalPath;  // project file it belongs to (empty: untitled)
        QDateTime savedAt;
        QString sessionId;
        qint64 bytes = 0;
    };

    explicit RecoveryManager(QString directory = defaultDirectory());

    // <app local data>/recovery
    static QString defaultDirectory();
    QString directory() const { return dir; }
    QString sessionId() const { return session; }

    // writes this session's lock file. returns false if the folder is not
    // writable (recovery is then unavailable; the caller should say so)
    bool beginSession();
    // clean exit: removes the lock and this session's snapshots
    void endSession();

    // snapshots left by sessions whose process is no longer running, newest
    // first. sessions that left no snapshot are cleaned up silently
    std::vector<Snapshot> orphanedSnapshots();
    // deletes a snapshot (and its session's lock once it has no snapshots)
    void discard(const Snapshot& snapshot);

    // atomically writes this session's snapshot for `originalPath`.
    // thread-safe with respect to other calls for this session
    bool writeSnapshot(const QByteArray& projectJson, const QString& originalPath, QString* error = nullptr);
    // removes this session's snapshot for a project (after a manual save)
    void removeSnapshot(const QString& originalPath);

    // reads a snapshot file: returns the project json object
    static bool readSnapshot(const QString& file, QJsonObject& project, QString* originalPath = nullptr,
                             QDateTime* savedAt = nullptr, QString* error = nullptr);

    static bool processAlive(qint64 pid, qint64 startedMs);
    static qint64 currentProcessStartMs();

private:
    QString dir;
    QString session;
    QString lockPath() const;
    QString snapshotPath(const QString& originalPath) const;
    static QString projectKey(const QString& originalPath);
};
