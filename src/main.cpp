#include "concurrency/IoService.hpp"
#include "concurrency/ScheduleOn.hpp"
#include "concurrency/Task.hpp"
#include "http/HttpParser.hpp"
#include "server/Router.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <iostream>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <mutex>

namespace {
static_assert(std::atomic<bool>::is_always_lock_free,
              "signal handler requires lock-free atomic<bool>");
std::atomic<bool> stopping{false};
void onSignal(int) { stopping.store(true, std::memory_order_relaxed); }
constexpr std::size_t MAX_BUFFER = 1024 * 1024 + 16384;
constexpr int LISTEN_BACKLOG = 16384;

class ActiveConnections {
public:
    void add() { count_.fetch_add(1, std::memory_order_relaxed); }
    void done() {
        std::lock_guard lock(mutex_);
        count_.fetch_sub(1, std::memory_order_release);
        condition_.notify_all();
    }
    void waitUntilZero() {
        std::unique_lock lock(mutex_);
        condition_.wait(lock, [this] {
            return count_.load(std::memory_order_acquire) == 0;
        });
    }
private:
    std::atomic<std::size_t> count_{0};
    std::mutex mutex_;
    std::condition_variable condition_;
};

class ConnectionGuard {
public:
    ConnectionGuard(int fd, ActiveConnections& active) : fd_(fd), active_(active) {}
    ~ConnectionGuard() {
        if (fd_ >= 0) {
            ::shutdown(fd_, SHUT_RDWR);
            ::close(fd_);
        }
        active_.done();
    }
    int fd() const { return fd_; }
private:
    int fd_;
    ActiveConnections& active_;
};

std::string errorResponse(int code, std::string_view reason, std::string_view body) {
    return "HTTP/1.1 " + std::to_string(code) + " " + std::string(reason) +
           "\r\nContent-Type: application/json\r\nContent-Length: " +
           std::to_string(body.size()) +
           "\r\nConnection: close\r\n\r\n" + std::string(body);
}

Task handleConnection(int fd, ThreadPool& pool, IoService& io,
                      Router& router, ActiveConnections& active) {
    co_await schedule_on(pool);
    ConnectionGuard connection(fd, active);
    std::string buffer;
    buffer.reserve(8192);
    bool closeConnection = false;

    while (!closeConnection) {
        ParseResult parsed = HttpParser::parse(buffer);
        if (parsed.status == ParseStatus::bad_request) {
            std::string response = errorResponse(
                400, "Bad Request", "{\"error\":\"Malformed HTTP request\"}");
            // A malformed request gets one best-effort nonblocking response.
            (void)::send(fd, response.data(), response.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
            break;
        }

        if (parsed.status == ParseStatus::incomplete) {
            if (stopping.load(std::memory_order_relaxed)) break;
            bool receivedData = false;
            for (;;) {
                char chunk[8192];
                const ssize_t n = ::recv(fd, chunk, sizeof(chunk), MSG_DONTWAIT);
                if (n > 0) {
                    receivedData = true;
                    buffer.append(chunk, static_cast<std::size_t>(n));
                    if (buffer.size() > MAX_BUFFER) {
                        std::string response = errorResponse(
                            400, "Bad Request", "{\"error\":\"Request too large\"}");
                        (void)::send(fd, response.data(), response.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
                        closeConnection = true;
                        break;
                    }
                    continue;
                }
                if (n == 0) { closeConnection = true; break; }
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                closeConnection = true;
                break;
            }
            if (closeConnection) break;
            if (receivedData) continue;
            if (stopping.load(std::memory_order_relaxed)) break;
            co_await io.readable(fd);
            // Shutdown cancels idle and incomplete reads, but lets a request
            // already being routed finish and write its response.
            if (stopping.load(std::memory_order_relaxed)) break;
            continue;
        }

        const bool keepAlive = parsed.request.keepAlive;
        std::string response;
        try {
            co_await schedule_on(pool);
            response = router.handle(parsed.request);
        } catch (...) {
            response = errorResponse(
                500, "Internal Server Error", "{\"error\":\"Internal server error\"}");
        }

        std::size_t sent = 0;
        while (sent < response.size()) {
            const ssize_t n = ::send(fd, response.data() + sent,
                                     response.size() - sent,
                                     MSG_NOSIGNAL | MSG_DONTWAIT);
            if (n > 0) { sent += static_cast<std::size_t>(n); continue; }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                co_await io.writable(fd);
                continue;
            }
            closeConnection = true;
            break;
        }
        if (closeConnection) break;
        buffer.erase(0, parsed.consumed);
        if (!keepAlive || stopping.load(std::memory_order_relaxed)) break;
    }
}

void rejectBusy(int fd) {
    const auto response = errorResponse(
        503, "Service Unavailable", "{\"error\":\"Server busy\"}");
    (void)::send(fd, response.data(), response.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
    ::close(fd);
}

bool parseNumber(const char* text, unsigned long long& value) {
    std::string_view input(text);
    auto result = std::from_chars(input.data(), input.data() + input.size(), value);
    return !input.empty() && result.ec == std::errc{} &&
           result.ptr == input.data() + input.size();
}
}

int main(int argc, char** argv) {
    unsigned long long port = 8080;
    unsigned long long threads = std::max(1u, std::thread::hardware_concurrency());
    for (int i = 1; i < argc; ++i) {
        std::string_view argument(argv[i]);
        if ((argument == "--port" || argument == "--threads") && i + 1 < argc) {
            unsigned long long value;
            if (!parseNumber(argv[++i], value) || value == 0) {
                std::cerr << "Invalid value for " << argument << '\n';
                return 2;
            }
            if (argument == "--port") port = value;
            else threads = value;
        } else {
            std::cerr << "Usage: " << argv[0] << " --port PORT --threads COUNT\n";
            return 2;
        }
    }
    if (port > 65535 || threads > 512) {
        std::cerr << "Port must be <=65535 and threads <=512\n";
        return 2;
    }

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    const int listener = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (listener < 0) { std::perror("socket"); return 1; }
    int reuse = 1;
    (void)::setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0 ||
        ::listen(listener, LISTEN_BACKLOG) < 0) {
        std::perror("bind/listen"); ::close(listener); return 1;
    }

    try {
        Storage storage;
        Router router(storage);
        ThreadPool pool(static_cast<std::size_t>(threads));
        IoService io(pool);
        ActiveConnections active;
        std::cout << "Listening on 0.0.0.0:" << port << " with " << threads
                  << " worker threads\n" << std::flush;

        while (!stopping.load(std::memory_order_relaxed)) {
            pollfd descriptor{listener, POLLIN, 0};
            const int ready = ::poll(&descriptor, 1, 250);
            if (ready < 0) {
                if (errno == EINTR) continue;
                std::perror("poll");
                break;
            }
            if (ready == 0) continue;
            for (;;) {
                const int fd = ::accept4(listener, nullptr, nullptr,
                                         SOCK_CLOEXEC | SOCK_NONBLOCK);
                if (fd < 0) {
                    if (errno == EINTR) continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    break;
                }
                if (stopping.load(std::memory_order_relaxed)) {
                    ::close(fd);
                    break;
                }
                active.add();
                Task task = handleConnection(fd, pool, io, router, active);
                auto handle = task.release();
                if (!pool.trySubmit([handle] { handle.resume(); })) {
                    handle.destroy();
                    active.done();
                    rejectBusy(fd);
                }
            }
        }

        ::close(listener);
        io.cancelReadWaiters();
        active.waitUntilZero();
        io.stop();
        pool.shutdown();
    } catch (const std::exception& error) {
        ::close(listener);
        std::cerr << "Server error: " << error.what() << '\n';
        return 1;
    }
    std::cout << "Server stopped cleanly\n";
    return 0;
}
