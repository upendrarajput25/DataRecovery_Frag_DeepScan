// =============================================================================
//  DataRecovery/utils/ThreadPool.cpp
// =============================================================================
#include "DataRecovery/utils/ThreadPool.h"
#include "DataRecovery/utils/Logger.h"

namespace DataRecovery {

ThreadPool::ThreadPool(std::size_t n_threads) {
    if (n_threads == 0) {
        n_threads = std::thread::hardware_concurrency();
        if (n_threads == 0) n_threads = 1;
    }
    running_.store(true, std::memory_order_release);
    workers_.reserve(n_threads);
    for (std::size_t i = 0; i < n_threads; ++i) {
        workers_.emplace_back(&ThreadPool::worker_loop, this);
    }
    DATARECOVERY_LOG_INFO("ThreadPool: " << n_threads << " worker(s) up");
}

ThreadPool::~ThreadPool() {
    shutdown();
}

void ThreadPool::shutdown() noexcept {
    if (!running_.exchange(false, std::memory_order_acq_rel)) return;

    cv_.notify_all();
    for (auto& t : workers_) {
        if (t.joinable()) {
            try { t.join(); } catch (...) {}
        }
    }
    workers_.clear();

    // Discard anything still queued; their futures will go broken.
    std::lock_guard<std::mutex> lk(mutex_);
    while (!tasks_.empty()) tasks_.pop();
    cv_done_.notify_all();
}

void ThreadPool::wait_for_all() {
    std::unique_lock<std::mutex> lk(mutex_);
    cv_done_.wait(lk, [this] {
        return tasks_.empty() && active_tasks_ == 0;
    });
}

std::size_t ThreadPool::pending_count() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return tasks_.size() + active_tasks_;
}

void ThreadPool::worker_loop() {
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> lk(mutex_);
            cv_.wait(lk, [this] {
                return !running_.load(std::memory_order_acquire) || !tasks_.empty();
            });

            if (!running_.load(std::memory_order_acquire) && tasks_.empty()) {
                return;
            }
            job = std::move(tasks_.front());
            tasks_.pop();
            ++active_tasks_;
        }

        try {
            job();
        } catch (const std::exception& e) {
            DATARECOVERY_LOG_ERROR("ThreadPool: task threw std::exception: " << e.what());
        } catch (...) {
            DATARECOVERY_LOG_ERROR("ThreadPool: task threw unknown exception");
        }

        {
            std::lock_guard<std::mutex> lk(mutex_);
            --active_tasks_;
            if (tasks_.empty() && active_tasks_ == 0) {
                cv_done_.notify_all();
            }
        }
    }
}

} // namespace DataRecovery
