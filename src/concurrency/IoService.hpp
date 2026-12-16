#pragma once

#include "ThreadPool.hpp"
#include <array>
#include <atomic>
#include <cerrno>
#include <coroutine>
#include <cstdint>
#include <stdexcept>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <unordered_map>
#include <mutex>
#include <thread>
#include <vector>

class IoService {
public:
    explicit IoService(ThreadPool& pool) : pool_(pool) {
        epollFd_ = ::epoll_create1(EPOLL_CLOEXEC);
        if (epollFd_ < 0) throw std::runtime_error("epoll_create1 failed");
        wakeFd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (wakeFd_ < 0) { ::close(epollFd_); throw std::runtime_error("eventfd failed"); }
        epoll_event event{};
        event.events = EPOLLIN;
        event.data.fd = wakeFd_;
        if (::epoll_ctl(epollFd_, EPOLL_CTL_ADD, wakeFd_, &event) < 0) {
            ::close(wakeFd_); ::close(epollFd_);
            throw std::runtime_error("epoll_ctl wake fd failed");
        }
        reactor_ = std::thread([this] { run(); });
    }

    ~IoService() { stop(); }
    IoService(const IoService&) = delete;
    IoService& operator=(const IoService&) = delete;

    struct Awaiter {
        IoService& service;
        int fd;
        std::uint32_t events;
        bool await_ready() const noexcept { return false; }
        bool await_suspend(std::coroutine_handle<> handle) {
            return service.arm(fd, events, handle);
        }
        void await_resume() const noexcept {}
    };

    Awaiter readable(int fd) { return {*this, fd, EPOLLIN}; }
    Awaiter writable(int fd) { return {*this, fd, EPOLLOUT}; }

    void cancelReadWaiters() {
        std::vector<std::coroutine_handle<>> cancelled;
        {
            std::lock_guard lock(mutex_);
            cancellingReads_ = true;
            for (auto it = waiters_.begin(); it != waiters_.end();) {
                if (it->second.events & EPOLLIN) {
                    ::epoll_ctl(epollFd_, EPOLL_CTL_DEL, it->first, nullptr);
                    cancelled.push_back(it->second.handle);
                    it = waiters_.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto handle : cancelled) dispatch(handle);
    }

    void stop() {
        if (stopping_.exchange(true, std::memory_order_acq_rel)) return;
        wake();
        if (reactor_.joinable()) reactor_.join();
        if (wakeFd_ >= 0) { ::close(wakeFd_); wakeFd_ = -1; }
        if (epollFd_ >= 0) { ::close(epollFd_); epollFd_ = -1; }
    }

private:
    struct Waiter {
        std::coroutine_handle<> handle;
        std::uint32_t events;
    };

    bool arm(int fd, std::uint32_t events, std::coroutine_handle<> handle) {
        std::lock_guard lock(mutex_);
        if (stopping_.load(std::memory_order_acquire) || (cancellingReads_ && (events & EPOLLIN))) return false;
        epoll_event event{};
        event.events = events | EPOLLONESHOT | EPOLLRDHUP;
        event.data.fd = fd;
        int op = waiters_.contains(fd) ? EPOLL_CTL_MOD : EPOLL_CTL_ADD;
        if (::epoll_ctl(epollFd_, op, fd, &event) < 0) {
            if (op == EPOLL_CTL_ADD && errno == EEXIST &&
                ::epoll_ctl(epollFd_, EPOLL_CTL_MOD, fd, &event) == 0) {
                waiters_[fd] = {handle, events};
                return true;
            }
            if (op == EPOLL_CTL_MOD && errno == ENOENT &&
                ::epoll_ctl(epollFd_, EPOLL_CTL_ADD, fd, &event) == 0) {
                waiters_[fd] = {handle, events};
                return true;
            }
            throw std::runtime_error("epoll_ctl socket registration failed");
        }
        waiters_[fd] = {handle, events};
        return true;
    }

    void dispatch(std::coroutine_handle<> handle) {
        if (!pool_.trySubmit([handle] { handle.resume(); })) {
            
            handle.resume();
        }
    }

    void wake() {
        if (wakeFd_ < 0) return;
        std::uint64_t one = 1;
        (void)::write(wakeFd_, &one, sizeof(one));
    }

    void run() {
        std::array<epoll_event, 256> events{};
        while (!stopping_.load(std::memory_order_acquire)) {
            int count = ::epoll_wait(epollFd_, events.data(), events.size(), -1);
            if (count < 0) {
                if (errno == EINTR) continue;
                break;
            }
            for (int i = 0; i < count; ++i) {
                const int fd = events[static_cast<std::size_t>(i)].data.fd;
                if (fd == wakeFd_) {
                    std::uint64_t value;
                    while (::read(wakeFd_, &value, sizeof(value)) > 0) {}
                    continue;
                }
                std::coroutine_handle<> handle;
                {
                    std::lock_guard lock(mutex_);
                    auto it = waiters_.find(fd);
                    if (it == waiters_.end()) continue;
                    handle = it->second.handle;
                    waiters_.erase(it);
                }
                dispatch(handle);
            }
        }
    }

    ThreadPool& pool_;
    int epollFd_ = -1;
    int wakeFd_ = -1;
    std::thread reactor_;
    std::mutex mutex_;
    std::unordered_map<int, Waiter> waiters_;
    bool cancellingReads_ = false;
    std::atomic<bool> stopping_{false};
};
