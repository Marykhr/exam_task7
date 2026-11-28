#pragma once

#include <coroutine>
#include "ThreadPool.hpp"
#include "CoroutineResume.hpp"

struct ScheduleOn {
    ThreadPool& pool;

    bool await_ready() const noexcept {
        return false;
    }

    void await_suspend(std::coroutine_handle<> handle) {
        pool.submit([handle] {
            resumeCoroutine(handle);
        });
    }

    void await_resume() const noexcept {}
};

inline ScheduleOn schedule_on(ThreadPool& pool) {
    return ScheduleOn{pool};
}