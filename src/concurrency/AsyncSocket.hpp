#pragma once

#include "EventLoop.hpp"

inline auto async_accept(EventLoop& loop, int fd) {
    return loop.readable(fd);
}

inline auto async_read(EventLoop& loop, int fd) {
    return loop.readable(fd);
}

inline auto async_write(EventLoop& loop, int fd) {
    return loop.writable(fd);
}