#pragma once

// Crash recovery: per-session lock files and autosave snapshots.
//
// Every running editor holds a lock file in the recovery folder. A clean exit
// removes it together with the session's snapshots. A lock whose process is
// gone means that session ended unexpectedly (crash, power loss, killed);
// its snapshots are then offered for recovery on the next start. Snapshots
// are written atomically (QSaveFile) and never touch the user's project file.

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

    // Writes this session's lock file. Returns false if the folder is not
    // writable (recovery is then unavailable; the caller should say so).
    bool beginSession();
    // Clean exit: removes the lock and this session's snapshots.
    void endSession();

    // Snapshots left by sessions whose process is no longer running, newest
    // first. Sessions that left no snapshot are cleaned up silently.
    std::vector<Snapshot> orphanedSnapshots();
    // Deletes a snapshot (and its session's lock once it has no snapshots).
    void discard(const Snapshot& snapshot);

    // Atomically writes this session's snapshot for `originalPath`.
    // Thread-safe with respect to other calls for this session.
    bool writeSnapshot(const QByteArray& projectJson, const QString& originalPath, QString* error = nullptr);
    // Removes this session's snapshot for a project (after a manual save).
    void removeSnapshot(const QString& originalPath);

    // Reads a snapshot file: returns the project JSON object.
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
