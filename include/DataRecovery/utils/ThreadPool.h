// =============================================================================
//  DataRecovery/utils/ThreadPool.h
//
//  Fixed-size worker pool with a single MPMC queue. Tasks are enqueued via
//  submit() and run on one of N worker threads. Suitable for Stage 2's
//  per-file parallelism (one task per fragmented file).
// =============================================================================
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace DataRecovery {

class ThreadPool {
public:
    // n_threads = 0 means "use hardware_concurrency, but at least 1".
    explicit ThreadPool(std::size_t n_threads = 0);
    ~ThreadPool();

    ThreadPool(const ThreadPool&)            = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    // Enqueue a callable. Returns a future for the callable's result. If
    // the pool has been shut down, the returned future is already in a
    // broken state and .get() will throw std::future_error.
    template <class F>
    auto submit(F&& f) -> std::future<std::invoke_result_t<F>>;

    // Block until every queued task has finished AND no thread is mid-task.
    // Does NOT shut the pool down.
    void wait_for_all();

    // Stop accepting new tasks; drain anything still queued; join all
    // workers. Idempotent.
    void shutdown() noexcept;

    [[nodiscard]] std::size_t thread_count()  const noexcept { return workers_.size(); }
    [[nodiscard]] std::size_t pending_count() const;
    [[nodiscard]] bool        running()        const noexcept {
        return running_.load(std::memory_order_acquire);
    }

private:
    void worker_loop();

    std::vector<std::thread>            workers_;
    std::queue<std::function<void()>>   tasks_;
    mutable std::mutex                  mutex_;
    std::condition_variable             cv_;
    std::condition_variable             cv_done_;
    std::atomic<bool>                   running_{false};
    std::size_t                         active_tasks_{0};   // protected by mutex_
};

// -----------------------------------------------------------------------------
//  Template definition
// -----------------------------------------------------------------------------
template <class F>
auto ThreadPool::submit(F&& f) -> std::future<std::invoke_result_t<F>> {
    using Ret = std::invoke_result_t<F>;

    auto task = std::make_shared<std::packaged_task<Ret()>>(std::forward<F>(f));
    std::future<Ret> fut = task->get_future();

    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (!running_.load(std::memory_order_acquire)) {
            // Pool already shutting down: drop the task. Returned future
            // becomes broken when `task` goes out of scope.
            return fut;
        }
        tasks_.emplace([task] { (*task)(); });
    }
    cv_.notify_one();
    return fut;
}

} // namespace DataRecovery
