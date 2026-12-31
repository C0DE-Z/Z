#include "ui/spatial/depthmodels.h"

#include "ui/dialoglayout.h"

#include <QComboBox>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QLocale>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace {

QString& folderOverride() {
    static QString path;
    return path;
}

} // namespace

#define Z_DEPTH_V3 "https://huggingface.co/Jens-Duttke/Depth-Anything-3-MONO-ONNX/resolve/17ee0593a09b26b69e0922f1e794fa32b025349e/"
#define Z_DEPTH_V2 "https://huggingface.co/onnx-community/depth-anything-v2-small/resolve/4472b7362082ad9968fee890ca0f1e5aca36b93d/onnx/"

const std::vector<DepthModels::Known>& DepthModels::known() {
    static const std::vector<Known> list = {
        {"depth-anything-v3-large.onnx", "Depth Anything V3 Large", "The most exact. Wants a graphics card, it takes seconds a frame without one. Apache 2.0 license",
         Z_DEPTH_V3 "da-v3-mono-large_fp16_opset21_optimized.onnx", 687732291, "33f7e4e609bb13ba7874edcc274a92a6ca5cbea8d1c54abeb1dbb2e7441fb764"},
        {"depth-anything-v3-large-q4.onnx", "Depth Anything V3 Large, compact", "Half the download and half the graphics memory, nearly the same maps. Apache 2.0 license",
         Z_DEPTH_V3 "da-v3-mono-large_q4f16_opset21_optimized.onnx", 352473291, "a910dddbae9572da268efba6cf3d3c0cca83cffcfabfa6b31d13debf4cab268d"},
        {"depth-anything-v2-small.onnx", "Depth Anything V2 Small", "Older and much smaller. The one to take without a graphics card. Apache 2.0 license", Z_DEPTH_V2 "model.onnx", 99060839,
         "afb6a5c28f3b6bf1618c6e43f02073ef9dfdc70e937502d51603e57b0a1df10c"},
        {"depth-anything-v2-small-int8.onnx", "Depth Anything V2 Small, compact", "A quarter of the size, a little less exact. Apache 2.0 license", Z_DEPTH_V2 "model_uint8.onnx",
         27258801, "fcf51f1b230362b28690bb9d1809bf0431f29cad20534e3f589bd7285547f20d"},
    };
    return list;
}

DepthModels::DepthModels(QObject* parent) : QObject(parent) {}
DepthModels::~DepthModels() = default;

QString DepthModels::folder() {
    if (!folderOverride().isEmpty()) return folderOverride();
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/depth-models";
}

void DepthModels::setFolder(const QString& path) { folderOverride() = path; }

QStringList DepthModels::installed() const {
    QStringList out;
    const QDir dir(folder());
    for (const Known& k : known()) if (dir.exists(QString::fromLatin1(k.file))) out << dir.filePath(QString::fromLatin1(k.file));
    for (const QFileInfo& f : dir.entryInfoList({"*.onnx"}, QDir::Files, QDir::Name)) if (!out.contains(f.absoluteFilePath())) out << f.absoluteFilePath();
    for (const QString& path : QSettings().value("Spatial/DepthModels").toStringList()) if (QFileInfo::exists(path) && !out.contains(path)) out << path;
    return out;
}

QString DepthModels::label(const QString& path) {
    const QString name = QFileInfo(path).fileName();
    for (const Known& k : known()) if (name == QLatin1String(k.file)) return QString::fromLatin1(k.name);
    return QFileInfo(path).completeBaseName();
}

QString DepthModels::pick(const QString& wanted) const {
    const QStringList all = installed();
    // projects remember the name, the folder is different on every machine
    for (const QString& path : all) if (QFileInfo(path).fileName() == QFileInfo(wanted).fileName()) return path;
    return all.value(0);
}

DepthModel::Backend DepthModels::backend() const {
    return static_cast<DepthModel::Backend>(std::clamp(QSettings().value("Spatial/DepthBackend", 0).toInt(), 0, 2));
}

void DepthModels::setBackend(DepthModel::Backend b) { QSettings().setValue("Spatial/DepthBackend", int(b)); }

void DepthModels::download(int which, const QUrl& from) {
    if (file || which < 0 || which >= int(known().size())) return;
    const Known& k = known()[size_t(which)];
    index = which;
    received = 0;
    trouble.clear();
    QDir().mkpath(folder());
    file = std::make_unique<QSaveFile>(QDir(folder()).filePath(QString::fromLatin1(k.file)));
    if (!file->open(QIODevice::WriteOnly)) {
        const QString why = "The model cannot be saved: " + file->errorString();
        file.reset();
        emit finished({}, why);
        return;
    }
    hash = std::make_unique<QCryptographicHash>(QCryptographicHash::Sha256);
    if (!network) network = new QNetworkAccessManager(this);
    QNetworkRequest request(from.isEmpty() ? QUrl(QString::fromLatin1(k.url)) : from);
    request.setTransferTimeout(60000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    reply = network->get(request);
    connect(reply, &QNetworkReply::readyRead, this, &DepthModels::drain);
    connect(reply, &QNetworkReply::finished, this, &DepthModels::done);
    emit progressed(0);
}

void DepthModels::cancel() {
    if (reply) reply->abort();
}

void DepthModels::drain() {
    if (!reply || !file || !trouble.isEmpty()) return;
    const QByteArray bytes = reply->readAll();
    const qint64 whole = known()[size_t(index)].bytes;
    if (received + bytes.size() > whole || file->write(bytes) != bytes.size()) {
        trouble = "The model is larger than expected or the disk is full. Nothing was installed.";
        reply->abort();
        return;
    }
    hash->addData(bytes);
    received += bytes.size();
    emit progressed(int(received * 100 / whole));
}

void DepthModels::done() {
    QNetworkReply* finishedReply = reply;
    if (finishedReply->error() == QNetworkReply::NoError) drain();
    reply = nullptr;
    finishedReply->deleteLater();
    const Known& k = known()[size_t(index)];
    const QString path = QDir(folder()).filePath(QString::fromLatin1(k.file));
    auto saving = std::move(file);
    QString error = trouble;
    if (!error.isEmpty()) {
    } else if (finishedReply->error() == QNetworkReply::OperationCanceledError) {
        error = "Download cancelled. Nothing was installed.";
    } else if (finishedReply->error() != QNetworkReply::NoError) {
        error = "The download failed. " + finishedReply->errorString();
    } else if (received != k.bytes || hash->result().toHex() != k.sha256) {
        error = "The downloaded model is damaged and was not installed. Try again.";
    } else if (!saving->commit()) {
        error = "The model could not be saved. Check the free space.";
    }
    emit finished(error.isEmpty() ? path : QString(), error);
    if (error.isEmpty()) emit changed();
}

QString DepthModels::manage(QWidget* parent, const QString& wanted) {
    QDialog dialog(parent);
    dialog.setObjectName("depthModels");
    dialog.setWindowTitle("Depth Models");
    auto* layout = new QVBoxLayout(&dialog);
    auto* list = new QTreeWidget(&dialog);
    list->setObjectName("depthModelList");
    list->setHeaderLabels({"Model", "Size", "Status"});
    list->setRootIsDecorated(false);
    layout->addWidget(list, 1);
    auto* about = new QLabel(&dialog);
    about->setWordWrap(true);
    about->setProperty("zRole", "hint");
    layout->addWidget(about);
    auto* bar = new QProgressBar(&dialog);
    bar->hide();
    layout->addWidget(bar);
    auto* form = new QFormLayout;
    auto* where = new QComboBox(&dialog);
    where->setObjectName("depthBackend");
    where->addItems(DepthModel::backends());
    where->setEnabled(where->count() > 0);
    where->setCurrentIndex(int(backend()));
    connect(where, &QComboBox::activated, this, [this](int i) { setBackend(static_cast<DepthModel::Backend>(i)); });
    form->addRow("Run on", where);
    layout->addLayout(form);
    auto* note = new QLabel(DepthModel::backends().isEmpty() ? "This build of Z came without ONNX Runtime, so it cannot run depth models."
                                                             : "Footage never leaves this computer. Only the model itself is downloaded, and only when you ask for it.", &dialog);
    note->setWordWrap(true);
    note->setProperty("zRole", "hint");
    layout->addWidget(note);
    auto* buttons = new QDialogButtonBox(&dialog);
    auto* get = buttons->addButton("Download", QDialogButtonBox::ActionRole);
    get->setObjectName("depthDownload");
    auto* other = buttons->addButton("Add File…", QDialogButtonBox::ActionRole);
    auto* remove = buttons->addButton("Remove", QDialogButtonBox::ActionRole);
    auto* use = buttons->addButton("Use", QDialogButtonBox::AcceptRole);
    buttons->addButton(QDialogButtonBox::Close);
    layout->addWidget(buttons);

    const auto fill = [&](const QString& chosen) {
        list->clear();
        const QStringList all = installed();
        const auto row = [&](const QString& path, const QString& name, qint64 size, bool here, const QString& text, int id) {
            auto* item = new QTreeWidgetItem(list, {name, QLocale().formattedDataSize(size), here ? "Installed" : "Not installed"});
            item->setData(0, Qt::UserRole, path);
            item->setData(0, Qt::UserRole + 1, here);
            item->setData(0, Qt::UserRole + 2, id);
            item->setData(0, Qt::UserRole + 3, text);
            if (path == chosen) list->setCurrentItem(item);
        };
        for (int i = 0; i < int(known().size()); ++i) {
            const Known& k = known()[size_t(i)];
            const QString path = QDir(folder()).filePath(QString::fromLatin1(k.file));
            row(path, QString::fromLatin1(k.name), k.bytes, all.contains(path), QString::fromLatin1(k.about), i);
        }
        for (const QString& path : all) {
            if (!list->findItems(label(path), Qt::MatchExactly).isEmpty()) continue;
            row(path, label(path), QFileInfo(path).size(), true, path, -1);
        }
        if (!list->currentItem() && list->topLevelItemCount()) list->setCurrentItem(list->topLevelItem(0));
        for (int c = 0; c < 3; ++c) list->resizeColumnToContents(c);
    };
    const auto update = [&] {
        const auto* item = list->currentItem();
        const bool here = item && item->data(0, Qt::UserRole + 1).toBool();
        about->setText(item ? item->data(0, Qt::UserRole + 3).toString() : QString());
        get->setText(downloading() ? "Cancel Download" : "Download");
        get->setEnabled(downloading() || (item && !here && item->data(0, Qt::UserRole + 2).toInt() >= 0));
        use->setEnabled(here);
        remove->setEnabled(here && !downloading());
    };
    connect(list, &QTreeWidget::currentItemChanged, &dialog, update);
    connect(get, &QPushButton::clicked, &dialog, [&] {
        if (downloading()) {
            cancel();
            return;
        }
        if (const auto* item = list->currentItem()) download(item->data(0, Qt::UserRole + 2).toInt());
        update();
    });
    connect(this, &DepthModels::progressed, &dialog, [&](int percent) {
        bar->show();
        bar->setValue(percent);
        update();
    });
    connect(this, &DepthModels::finished, &dialog, [&](const QString& path, const QString& error) {
        bar->hide();
        fill(path);
        update();
        if (!error.isEmpty()) about->setText(error);
    });
    connect(other, &QPushButton::clicked, &dialog, [&] {
        const QString path = QFileDialog::getOpenFileName(&dialog, "Add a Depth Model", {}, "ONNX models (*.onnx)");
        if (path.isEmpty()) return;
        // find out now, not halfway into a shot
        DepthModel probe;
        QString error;
        if (!probe.load(path, DepthModel::Backend::Cpu, &error)) {
            about->setText(error);
            return;
        }
        QSettings settings;
        QStringList mine = settings.value("Spatial/DepthModels").toStringList();
        if (!mine.contains(path)) mine << path;
        settings.setValue("Spatial/DepthModels", mine);
        emit changed();
        fill(path);
        update();
    });
    connect(remove, &QPushButton::clicked, &dialog, [&] {
        const auto* item = list->currentItem();
        if (!item) return;
        const QString path = item->data(0, Qt::UserRole).toString();
        QSettings settings;
        QStringList mine = settings.value("Spatial/DepthModels").toStringList();
        // files from elsewhere are only forgotten
        if (mine.removeAll(path)) settings.setValue("Spatial/DepthModels", mine);
        else QFile::remove(path);
        emit changed();
        fill({});
        update();
    });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    fill(pick(wanted));
    update();
    DialogLayout::fit(&dialog, QSize(560, 380));
    const bool taken = dialog.exec() == QDialog::Accepted;
    if (downloading()) cancel();
    return taken && list->currentItem() ? list->currentItem()->data(0, Qt::UserRole).toString() : QString();
}
