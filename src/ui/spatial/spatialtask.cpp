#include "ui/spatial/spatialtask.h"

#include <QElapsedTimer>

SpatialTask::~SpatialTask() {
    stop = true;
    if (thread) thread->wait();
}

bool SpatialTask::start(std::function<std::function<void()>(const SpatialJobs::Progress&)> work) {
    if (busy) return false;
    if (thread) thread->wait();
    busy = true;
    stop = false;
    SpatialJobs::fullSpeed(true);
    emit changed();
    thread.reset(QThread::create([this, work = std::move(work)] {
        QElapsedTimer clock;
        clock.start();
        qint64 last = -1000;
        const auto after = work([&](double at, const QString& what) {
            // a few times a second is plenty
            if (clock.elapsed() - last > 60) {
                last = clock.elapsed();
                QMetaObject::invokeMethod(this, [this, at, what] { emit progressed(at, what); });
            }
            return !stop.load();
        });
        QMetaObject::invokeMethod(this, [this, after] {
            busy = false;
            SpatialJobs::fullSpeed(false);
            if (after) after();
            emit changed();
        });
    }));
    thread->start();
    return true;
}
