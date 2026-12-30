#pragma once

#include "engine/spatialjobs.h"

#include <QObject>
#include <QThread>

#include <atomic>
#include <functional>
#include <memory>

// one long job at a time, off the gui thread
class SpatialTask : public QObject {
    Q_OBJECT
public:
    explicit SpatialTask(QObject* parent = nullptr) : QObject(parent) {}
    ~SpatialTask() override;
    bool running() const { return busy; }
    // `work` runs on the thread, what it returns runs here afterwards
    bool start(std::function<std::function<void()>(const SpatialJobs::Progress&)> work);
    void cancel() { stop = true; }

signals:
    void progressed(double at, const QString& what);
    void changed();

private:
    std::unique_ptr<QThread> thread;
    std::atomic<bool> stop{false};
    bool busy = false;
};
