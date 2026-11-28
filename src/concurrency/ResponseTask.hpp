#pragma once

#include <coroutine>
#include <exception>
#include <optional>
#include <utility>

template<typename T>
class ResponseTask {
public:
    struct promise_type;

    using Handle = std::coroutine_handle<promise_type>;

    struct promise_type {
        std::optional<T> result;
        std::exception_ptr error;
        std::coroutine_handle<> continuation;

        ResponseTask get_return_object() {
            return ResponseTask{
                Handle::from_promise(*this)
            };
        }

        std::suspend_always initial_suspend() noexcept {
            return {};
        }

        struct FinalAwaiter {
            bool await_ready() const noexcept {
                return false;
            }

            std::coroutine_handle<> await_suspend(
                Handle handle
            ) const noexcept {
                return handle.promise().continuation;
            }

            void await_resume() const noexcept {}
        };

        FinalAwaiter final_suspend() noexcept {
            return {};
        }

        void return_value(T value) {
            result.emplace(std::move(value));
        }

        void unhandled_exception() noexcept {
            error = std::current_exception();
        }
    };

    explicit ResponseTask(Handle handle)
        : handle_(handle) {}

    ResponseTask(const ResponseTask&) = delete;
    ResponseTask& operator=(const ResponseTask&) = delete;

    ResponseTask(ResponseTask&& other) noexcept
        : handle_(std::exchange(other.handle_, {})) {}

    ~ResponseTask() {
        if (handle_)
            handle_.destroy();
    }

    bool await_ready() const noexcept {
        return false;
    }

    std::coroutine_handle<> await_suspend(
        std::coroutine_handle<> continuation
    ) noexcept {
        handle_.promise().continuation = continuation;
        return handle_;
    }

    T await_resume() {
        if (handle_.promise().error)
            std::rethrow_exception(handle_.promise().error);

        return std::move(*handle_.promise().result);
    }

private:
    Handle handle_;
};