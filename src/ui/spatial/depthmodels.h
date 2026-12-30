#pragma once

#include "engine/depthmodel.h"

#include <QObject>
#include <QStringList>
#include <QUrl>

#include <memory>

class QCryptographicHash;
class QNetworkAccessManager;
class QNetworkReply;
class QSaveFile;

// the depth networks on this machine, and getting one when asked to
class DepthModels : public QObject {
    Q_OBJECT
public:
    struct Known {
        const char* file;
        const char* name;
        const char* about;
        const char* remote;
        qint64 bytes;
        const char* sha256;
    };
    explicit DepthModels(QObject* parent = nullptr);
    ~DepthModels() override;
    static const std::vector<Known>& known();
    static QString folder();
    static void setFolder(const QString& path); // for tests

    // full paths, the known ones first
    QStringList installed() const;
    static QString label(const QString& path);
    // the chosen one when it still exists, else the first there is
    QString pick(const QString& wanted) const;

    DepthModel::Backend backend() const;
    void setBackend(DepthModel::Backend backend);

    bool downloading() const { return bool(file); }
    void download(int index, const QUrl& from = {});
    void cancel();

    // everything about models in one window. `wanted` is selected, returns the chosen path
    QString manage(QWidget* parent, const QString& wanted);

signals:
    void progressed(int percent);
    void finished(const QString& path, const QString& error);
    void changed();

private:
    QNetworkAccessManager* network = nullptr;
    QNetworkReply* reply = nullptr;
    std::unique_ptr<QSaveFile> file;
    std::unique_ptr<QCryptographicHash> hash;
    qint64 received = 0;
    int index = -1;
    QString trouble;
    void drain();
    void done();
};
