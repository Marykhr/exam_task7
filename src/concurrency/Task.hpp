#pragma once

#include <coroutine>
#include <exception>
#include "CoroutineResume.hpp"

class Task {
public:
    struct promise_type {
        Task get_return_object() noexcept {
            return Task{
                std::coroutine_handle<promise_type>
                    ::from_promise(*this)
            };
        }

        std::suspend_always initial_suspend() noexcept {
            return {};
        }

        std::suspend_never final_suspend() noexcept {
            return {};
        }

        void return_void() noexcept {}

        void unhandled_exception() noexcept {
            std::terminate();
        }
    };

    explicit Task(
        std::coroutine_handle<promise_type> handle
    ) noexcept : handle_(handle) {}

    Task(const Task&) = delete;
    Task& operator=(const Task&) = delete;

    ~Task() {
        resumeCoroutine(handle_);
    }

private:
    std::coroutine_handle<promise_type> handle_;
};