#pragma once

#include <QThread>

#include <chrono>
#include <future>
#include <memory>
#include <type_traits>
#include <utility>

// a std::thread for anything that touches qt, even just a QFile. plain ones crash in
// qt's cleanup when they end (qt 6.10 with mingw), or hang the app while windows writes a report
class WorkerThread {
public:
    WorkerThread() = default;
    template <typename Work, typename = std::enable_if_t<!std::is_same_v<std::decay_t<Work>, WorkerThread>>>
    explicit WorkerThread(Work&& work) : thread(QThread::create(std::forward<Work>(work))) { thread->start(); }
    WorkerThread(WorkerThread&&) noexcept = default;
    WorkerThread& operator=(WorkerThread&& other) noexcept {
        join();
        thread = std::move(other.thread);
        return *this;
    }
    ~WorkerThread() { join(); }

    bool joinable() const { return thread != nullptr; }
    void join() {
        if (!thread) return;
        thread->wait();
        thread.reset();
    }

private:
    std::unique_ptr<QThread> thread;
};

// std::async on one of these. waits for the end when it goes out of scope
template <typename Result>
class WorkerResult {
public:
    template <typename Work>
    explicit WorkerResult(Work&& work) {
        auto task = std::make_shared<std::packaged_task<Result()>>(std::forward<Work>(work));
        future = task->get_future();
        thread = WorkerThread([task] { (*task)(); });
    }
    template <typename Rep, typename Period>
    std::future_status wait_for(const std::chrono::duration<Rep, Period>& time) const { return future.wait_for(time); }
    bool valid() const { return future.valid(); }
    void wait() const { future.wait(); }
    Result get() { return future.get(); }

private:
    std::future<Result> future;
    WorkerThread thread;
};

template <typename Work>
auto runAsync(Work&& work) { return WorkerResult<std::invoke_result_t<std::decay_t<Work>&>>(std::forward<Work>(work)); }
