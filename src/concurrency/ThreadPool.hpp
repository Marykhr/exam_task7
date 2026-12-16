#pragma once
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

class ThreadPool {
public:
    explicit ThreadPool(std::size_t count, std::size_t capacity = 65536)
        : capacity_(capacity) {
        if (count == 0 || capacity == 0) throw std::invalid_argument("invalid pool size");
        try {
            for (std::size_t i = 0; i < count; ++i) workers_.emplace_back([this] { worker(); });
        } catch (...) { shutdown(); throw; }
    }
    ~ThreadPool() { shutdown(); }
    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    bool trySubmit(std::function<void()> task) {
        {
            std::lock_guard lock(mutex_);
            if (stopping_ || tasks_.size() >= capacity_) return false;
            tasks_.push(std::move(task));
        }
        cv_.notify_one();
        return true;
    }
    void submit(std::function<void()> task) {
        if (!trySubmit(std::move(task))) throw std::runtime_error("pool stopped or queue full");
    }
    void shutdown() {
        {
            std::lock_guard lock(mutex_);
            if (stopping_) return;
            stopping_ = true;
        }
        cv_.notify_all();
        for (auto& thread : workers_) if (thread.joinable()) thread.join();
    }
private:
    void worker() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock lock(mutex_);
                cv_.wait(lock, [this] { return stopping_ || !tasks_.empty(); });
                if (stopping_ && tasks_.empty()) return;
                task = std::move(tasks_.front()); tasks_.pop();
            }
            try { task(); } catch (...) {  }
        }
    }
    std::vector<std::thread> workers_;
    std::queue<std::function<void()>> tasks_;
    std::mutex mutex_;
    std::condition_variable cv_;
    const std::size_t capacity_;
    bool stopping_ = false;
};
