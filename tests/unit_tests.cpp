#include "http/HttpParser.hpp"
#include "storage/Storage.hpp"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

}

int main() {

    const auto incomplete = HttpParser::parse(
        "GET /health HTTP/1.1\r\nHost: local\r\n");
    check(incomplete.status == ParseStatus::incomplete,
          "parser must report incomplete headers");

    const auto request = HttpParser::parse(
        "POST /items HTTP/1.1\r\nContent-Length: 2\r\n\r\n{}"
        "GET /health HTTP/1.1\r\n\r\n");
    check(request.status == ParseStatus::complete &&
              request.request.body == "{}" && request.consumed > 0,
          "parser must parse a request and leave the next one in the buffer");

    const auto malformed = HttpParser::parse("G?T / HTTP/1.1\r\n\r\n");
    check(malformed.status == ParseStatus::bad_request,
          "parser must reject an invalid method");

    Storage storage;
    const Item item = storage.create("counter", 0);
    check(item.id == 1 && item.version == 1,
          "new items must start with id 1 and version 1");

    constexpr int threadCount = 8;
    constexpr int incrementsPerThread = 2500;
    std::atomic<bool> incrementsSucceeded{true};
    std::vector<std::thread> workers;

    for (int thread = 0; thread < threadCount; ++thread) {
        workers.emplace_back([&] {
            for (int increment = 0; increment < incrementsPerThread; ++increment) {
                if (storage.increment(item.id, 1).status != StorageStatus::ok) {
                    incrementsSucceeded.store(false, std::memory_order_relaxed);
                }
            }
        });
    }

    for (auto& worker : workers) {
        worker.join();
    }

    check(incrementsSucceeded.load(std::memory_order_relaxed),
          "concurrent increments must succeed");

    const auto updated = storage.get(item.id);
    check(updated.has_value() &&
              updated->value == threadCount * incrementsPerThread &&
              updated->version == 1 + threadCount * incrementsPerThread,
          "concurrent increments must update value and version exactly");

    const auto conflict = storage.replace(item.id, "x", 1, 1);
    check(conflict.status == StorageStatus::version_conflict,
          "replace must detect a stale version");

    const auto patch = storage.patch(
        item.id, std::string("renamed"), {}, updated->version);
    check(patch.status == StorageStatus::ok && patch.item.name == "renamed",
          "patch must update the requested field");

    check(storage.remove(item.id), "remove must delete an existing item");
    check(!storage.get(item.id).has_value(),
          "removed item must no longer be found");

    std::cout << "All unit tests passed\n";
    return EXIT_SUCCESS;
}
