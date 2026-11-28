#pragma once
#include "CoroutineResume.hpp"

#include <sys/epoll.h>
#include <unistd.h>
#include <coroutine>
#include <stdexcept>
#include <cerrno>
#include <cstdint>
#include <mutex>

class EventLoop {
public:
    EventLoop() {
        fd_ = epoll_create1(EPOLL_CLOEXEC);

        if (fd_ < 0)
            throw std::runtime_error("epoll_create1 failed");
    }

    ~EventLoop() {
        close(fd_);
    }

    EventLoop(const EventLoop&) = delete;
    EventLoop& operator=(const EventLoop&) = delete;

    struct Awaiter {
        EventLoop& loop;
        int socket;
        uint32_t events;

        bool await_ready() const noexcept {
            return false;
        }

        void await_suspend(std::coroutine_handle<> handle) {
            std::lock_guard lock(loop.mutex_);

            epoll_event event{};
            event.events = events | EPOLLONESHOT;
            event.data.ptr = handle.address();

            if (epoll_ctl(loop.fd_, EPOLL_CTL_ADD,
                          socket, &event) < 0) {
                if (errno != EEXIST ||
                    epoll_ctl(loop.fd_, EPOLL_CTL_MOD,
                              socket, &event) < 0) {
                    throw std::runtime_error("epoll_ctl failed");
                }
            }
        }

        void await_resume() const noexcept {}
    };

    Awaiter readable(int socket) {
        return {*this, socket, EPOLLIN};
    }

    Awaiter writable(int socket) {
        return {*this, socket, EPOLLOUT};
    }

    void runOnce(int timeout = 100) {
        epoll_event events[128];

        int count = epoll_wait(fd_, events, 128, timeout);

        if (count < 0) {
            if (errno == EINTR)
                return;

            throw std::runtime_error("epoll_wait failed");
        }

        for (int i = 0; i < count; ++i) {
            std::coroutine_handle<> handle;

            {
                std::lock_guard lock(mutex_);

                handle =
                    std::coroutine_handle<>::from_address(
                        events[i].data.ptr
                    );
            }

            resumeCoroutine(handle);
        }
    }

private:
    int fd_;
    std::mutex mutex_;
};