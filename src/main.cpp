#include <iostream>
#include <string>
#include <atomic>
#include <mutex>
#include <unordered_set>
#include <csignal>
#include <cerrno>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include "http/HttpParser.hpp"
#include "storage/Storage.hpp"
#include "server/Router.hpp"

#include "concurrency/ThreadPool.hpp"
#include "concurrency/Task.hpp"
#include "concurrency/ScheduleOn.hpp"
#include "concurrency/EventLoop.hpp"
#include "concurrency/AsyncSocket.hpp"
#include "concurrency/ResponseTask.hpp"

static_assert(std::atomic<bool>::is_always_lock_free);

std::atomic<bool> stopServer{false};

std::mutex clientsMutex;
std::unordered_set<int> clients;

void stopHandler(int) {
    stopServer.store(true);
}

void closeClient(int client) {
    std::lock_guard lock(clientsMutex);
    clients.erase(client);
    close(client);
}

using Response = std::string;

ResponseTask<Response> processRequest(
    Router& router,
    const HttpRequest& request
) {
    co_return router.handle(request);
}

Task handleClient(
    int client,
    Router& router,
    ThreadPool& pool,
    EventLoop& loop
) {
    try {
        std::string buffer;
        char chunk[4096];

        while (!stopServer.load()) {
            auto parsed = HttpParser::parse(buffer);

            if (parsed.status == ParseStatus::incomplete) {
                ssize_t n = recv(
                    client, chunk, sizeof(chunk), 0
                );

                if (n < 0) {
                    if (errno == EINTR)
                        continue;

                    if (errno == EAGAIN ||
                        errno == EWOULDBLOCK) {
                        co_await async_read(loop, client);
                        continue;
                    }

                    break;
                }

                if (n == 0)
                    break;

                buffer.append(
                    chunk, static_cast<std::size_t>(n)
                );

                continue;
            }

            std::string response;
            bool keepAlive = false;

            if (parsed.status == ParseStatus::bad_request) {
                response =
                    "HTTP/1.1 400 Bad Request\r\n"
                    "Content-Length: 0\r\n"
                    "Connection: close\r\n\r\n";
            } else {
                HttpRequest request = parsed.request;

                buffer.erase(0, parsed.consumed);
                keepAlive = request.keepAlive;

                co_await schedule_on(pool);

                response = co_await processRequest(router, request);
            }

            std::size_t sent = 0;

            while (sent < response.size() &&
                   !stopServer.load()) {

                ssize_t n = send(
                    client,
                    response.data() + sent,
                    response.size() - sent,
                    MSG_NOSIGNAL
                );

                if (n < 0) {
                    if (errno == EINTR)
                        continue;

                    if (errno == EAGAIN ||
                        errno == EWOULDBLOCK) {
                        co_await async_write(loop, client);
                        continue;
                    }

                    break;
                }

                if (n == 0)
                    break;

                sent += static_cast<std::size_t>(n);
            }

            if (sent != response.size() || !keepAlive)
                break;
        }
    } catch (...) {
        // Соединение закрывается при ошибке.
    }

    closeClient(client);
}

Task acceptClients(
    int server,
    Router& router,
    ThreadPool& pool,
    EventLoop& loop,
    bool& finished
) {
    try {
        while (!stopServer.load()) {
            int client = accept4(
                server,
                nullptr,
                nullptr,
                SOCK_NONBLOCK | SOCK_CLOEXEC
            );

            if (client < 0) {
                if (errno == EINTR)
                    continue;

                if (errno == EAGAIN ||
                    errno == EWOULDBLOCK) {
                    co_await async_accept(loop, server);
                    continue;
                }

                break;
            }

            {
                std::lock_guard lock(clientsMutex);
                clients.insert(client);
            }

            handleClient(client, router, pool, loop);
        }
    } catch (...) {
        stopServer.store(true);
    }

    finished = true;
    stopServer.store(true);
}

int main(int argc, char* argv[]) {
    int port = 8080;
    int threads = 8;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];

        if ((arg == "--port" || arg == "--threads")
            && i + 1 < argc) {

            int value = std::stoi(argv[++i]);

            if (arg == "--port")
                port = value;
            else
                threads = value;
        } else {
            std::cerr
                << "Usage: server [--port PORT]"
                << " [--threads N]\n";

            return 1;
        }
    }

    if (port <= 0 || port > 65535 || threads <= 0)
        return 1;

    std::signal(SIGINT, stopHandler);
    std::signal(SIGTERM, stopHandler);

    int server = socket(
        AF_INET,
        SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC,
        0
    );

    if (server < 0)
        return 1;

    int reuse = 1;

    setsockopt(
        server,
        SOL_SOCKET,
        SO_REUSEADDR,
        &reuse,
        sizeof(reuse)
    );

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(port);

    if (bind(
            server,
            reinterpret_cast<sockaddr*>(&address),
            sizeof(address)
        ) < 0 ||
        listen(server, SOMAXCONN) < 0) {

        std::cerr << "bind/listen error\n";
        close(server);
        return 1;
    }

    Storage storage;
    Router router(storage);
    EventLoop loop;
    ThreadPool pool(threads);

    std::cout << "Server listening on port "
              << port << '\n';

    std::cout << "Worker threads: "
              << threads << '\n';

    std::cout << "Concurrency: epoll + coroutines"
              << " + thread pool\n";

    bool acceptFinished = false;

    acceptClients(
        server, router, pool, loop, acceptFinished
    );

    while (!stopServer.load()) {
        loop.runOnce(100);
    }

    shutdown(server, SHUT_RDWR);

    {
        std::lock_guard lock(clientsMutex);

        for (int client : clients) {
            shutdown(client, SHUT_RDWR);
        }
    }

    while (true) {
        bool empty;

        {
            std::lock_guard lock(clientsMutex);
            empty = clients.empty();
        }

        if (empty && acceptFinished)
            break;

        loop.runOnce(100);
    }

    close(server);

    std::cout << "Server stopped\n";

    return 0;
}