#pragma once

#include <array>
#include <mutex>
#include <coroutine>
#include <functional>

inline std::recursive_mutex& coroutineMutex(
    std::coroutine_handle<> handle
) {
    static std::array<std::recursive_mutex, 4096> mutexes;

    auto index = std::hash<void*>{}(handle.address())
                 % mutexes.size();

    return mutexes[index];
}

inline void resumeCoroutine(
    std::coroutine_handle<> handle
) {
    std::lock_guard lock(coroutineMutex(handle));
    handle.resume();
}
