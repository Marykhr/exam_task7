#pragma once
#include "ThreadPool.hpp"
#include <coroutine>

struct ScheduleOn {
    ThreadPool& pool;
    bool await_ready() const noexcept { return false; }
    bool await_suspend(std::coroutine_handle<> handle) const noexcept {
        return pool.trySubmit([handle] { handle.resume(); });
    }
    void await_resume() const noexcept {}
};
inline ScheduleOn schedule_on(ThreadPool& pool) { return {pool}; }
