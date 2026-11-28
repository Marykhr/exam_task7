#pragma once

#include <thread>
#include <vector>
#include <queue>
#include <mutex>
#include <condition_variable>
#include <functional>
#include <stdexcept>
#include <utility>
#include <cstddef>

class ThreadPool {
public:
    explicit ThreadPool(std::size_t count) {
        if (count == 0)
            throw std::invalid_argument("Empty thread pool");

        try {
            for (std::size_t i = 0; i < count; ++i) {
                workers_.emplace_back([this] {
                    worker();
                });
            }
        } catch (...) {
            shutdown();
            throw;
        }
    }

    ~ThreadPool() {
        shutdown();
    }

    void submit(std::function<void()> task) {
        {
            std::lock_guard lock(mutex_);

            if (stopping_)
                throw std::runtime_error("Pool stopped");

            tasks_.push(std::move(task));
        }

        cv_.notify_one();
    }

private:
    void shutdown() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }

        cv_.notify_all();

        for (auto& thread : workers_) {
            if (thread.joinable())
                thread.join();
        }
    }

    void worker() {
        while (true) {
            std::function<void()> task;

            {
                std::unique_lock lock(mutex_);

                cv_.wait(lock, [this] {
                    return stopping_ || !tasks_.empty();
                });

                if (stopping_ && tasks_.empty())
                    return;

                task = std::move(tasks_.front());
                tasks_.pop();
            }

            task();
        }
    }

    std::vector<std::thread> workers_;
    std::queue<std::function<void()>> tasks_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool stopping_ = false;
};