#include "Router.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <cstdint>
#include <exception>
#include <limits>
#include <optional>
#include <string_view>

namespace {
using Json = nlohmann::json;

Json itemToJson(const Item& item) {
    return {{"id", item.id}, {"name", item.name},
            {"value", item.value}, {"version", item.version}};
}

std::string makeResponse(const HttpRequest& request, int code,
                         std::string_view reason, const Json& body) {
    if (code == 204) {
        return "HTTP/1.1 204 No Content\r\nContent-Length: 0\r\n" +
               std::string(request.keepAlive
                   ? "Connection: keep-alive\r\n\r\n"
                   : "Connection: close\r\n\r\n");
    }

    const std::string text = body.dump();
    std::string response = "HTTP/1.1 " + std::to_string(code) + " " +
        std::string(reason) + "\r\nContent-Type: application/json\r\n" +
        "Content-Length: " + std::to_string(text.size()) + "\r\n";
    response += request.keepAlive
        ? "Connection: keep-alive\r\n\r\n"
        : "Connection: close\r\n\r\n";
    return response + text;
}

std::string errorResponse(const HttpRequest& request, int code,
                          std::string_view reason, std::string_view message) {
    return makeResponse(request, code, reason, Json{{"error", std::string(message)}});
}

bool parseJsonObject(const std::string& text, Json& result) {
    try {
        result = Json::parse(text);
        return result.is_object();
    } catch (const Json::exception&) {
        return false;
    }
}

bool readInt64(const Json& value, std::int64_t& result) {
    if (value.is_number_unsigned()) {
        const auto number = value.get<std::uint64_t>();
        if (number > static_cast<std::uint64_t>(
                         std::numeric_limits<std::int64_t>::max())) {
            return false;
        }
        result = static_cast<std::int64_t>(number);
        return true;
    }
    if (!value.is_number_integer()) return false;
    result = value.get<std::int64_t>();
    return true;
}

bool readUint64(const Json& value, std::uint64_t& result) {
    if (value.is_number_unsigned()) {
        result = value.get<std::uint64_t>();
        return true;
    }
    if (!value.is_number_integer()) return false;
    const auto number = value.get<std::int64_t>();
    if (number < 0) return false;
    result = static_cast<std::uint64_t>(number);
    return true;
}

std::optional<std::uint64_t> readExpectedVersion(const Json& body,
                                                 bool& valid) {
    valid = true;
    const Json* version = body.contains("version") ? &body["version"] : nullptr;
    const Json* alias = body.contains("expectedVersion")
        ? &body["expectedVersion"] : nullptr;

    std::uint64_t first = 0;
    std::uint64_t second = 0;
    if (version && !readUint64(*version, first)) valid = false;
    if (alias && !readUint64(*alias, second)) valid = false;
    if (!valid || (version && alias && first != second)) {
        valid = false;
        return std::nullopt;
    }
    if (version) return first;
    if (alias) return second;
    return std::nullopt;
}

bool parseUnsigned(std::string_view text, std::uint64_t& result) {
    if (text.empty()) return false;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

bool parseItemPath(std::string_view path, std::uint64_t& id,
                   std::string_view suffix = {}) {
    constexpr std::string_view prefix = "/items/";
    if (!path.starts_with(prefix) || !path.ends_with(suffix)) return false;
    const auto idText = path.substr(prefix.size(),
                                    path.size() - prefix.size() - suffix.size());
    return parseUnsigned(idText, id);
}

bool parsePaginationValue(std::string_view query, std::string_view name,
                          std::size_t& result) {
    while (!query.empty()) {
        const auto ampersand = query.find('&');
        const auto part = query.substr(0, ampersand);
        const auto equals = part.find('=');
        if (equals != std::string_view::npos && part.substr(0, equals) == name) {
            const auto digits = part.substr(equals + 1);
            if (digits.empty()) return false;
            const auto parsed = std::from_chars(
                digits.data(), digits.data() + digits.size(), result);
            return parsed.ec == std::errc{} &&
                   parsed.ptr == digits.data() + digits.size();
        }
        if (ampersand == std::string_view::npos) break;
        query.remove_prefix(ampersand + 1);
    }
    return true;
}

}

std::string Router::handle(const HttpRequest& request) {
    const auto question = request.path.find('?');
    const std::string_view path(request.path.data(),
        question == std::string::npos ? request.path.size() : question);
    const auto send = [&](int code, std::string_view reason, const Json& body) {
        return makeResponse(request, code, reason, body);
    };
    const auto error = [&](int code, std::string_view reason,
                           std::string_view message) {
        return errorResponse(request, code, reason, message);
    };

    if (request.method == "GET" && path == "/health") {
        return send(200, "OK", Json{{"status", "ok"}});
    }

    if (path == "/items" && request.method == "GET") {
        std::size_t offset = 0;
        std::size_t limit = 100;
        if (question != std::string::npos) {
            const std::string_view query(request.path.data() + question + 1,
                request.path.size() - question - 1);
            if (!parsePaginationValue(query, "offset", offset) ||
                !parsePaginationValue(query, "limit", limit) || limit == 0) {
                return error(400, "Bad Request", "Invalid pagination parameters");
            }
        }
        Json items = Json::array();
        for (const auto& item : storage_.getAll(offset, limit)) {
            items.push_back(itemToJson(item));
        }
        return send(200, "OK", items);
    }

    if (path == "/items" && request.method == "POST") {
        Json body;
        if (!parseJsonObject(request.body, body)) {
            return error(400, "Bad Request", "Expected a JSON object");
        }
        if (!body.contains("name") || !body["name"].is_string()) {
            return error(400, "Bad Request", "name must be a string");
        }
        std::int64_t value;
        if (!body.contains("value") || !readInt64(body["value"], value)) {
            return error(400, "Bad Request", "value must be an integer");
        }
        try {
            return makeResponse(request, 201, "Created",
                itemToJson(storage_.create(body["name"].get<std::string>(), value)));
        } catch (const std::exception&) {
            return error(500, "Internal Server Error", "Unable to create item");
        }
    }

    std::uint64_t id = 0;
    if (parseItemPath(path, id, "/increment")) {
        if (request.method != "POST") {
            return error(405, "Method Not Allowed", "Method not allowed");
        }
        Json body;
        std::int64_t delta;
        if (!parseJsonObject(request.body, body) ||
            !body.contains("delta") || !readInt64(body["delta"], delta)) {
            return error(400, "Bad Request", "delta must be an integer");
        }
        const auto result = storage_.increment(id, delta);
        if (result.status == StorageStatus::not_found) {
            return error(404, "Not Found", "Item not found");
        }
        if (result.status == StorageStatus::overflow) {
            return error(400, "Bad Request", "Value or version overflow");
        }
        return send(200, "OK", itemToJson(result.item));
    }

    if (parseItemPath(path, id)) {
        if (request.method == "GET") {
            const auto item = storage_.get(id);
            return item ? send(200, "OK", itemToJson(*item))
                        : error(404, "Not Found", "Item not found");
        }
        if (request.method == "DELETE") {
            return storage_.remove(id)
                ? makeResponse(request, 204, "No Content", Json{})
                : error(404, "Not Found", "Item not found");
        }
        if (request.method == "PUT" || request.method == "PATCH") {
            Json body;
            if (!parseJsonObject(request.body, body)) {
                return error(400, "Bad Request", "Expected a JSON object");
            }
            bool validVersion;
            const auto version = readExpectedVersion(body, validVersion);
            if (!validVersion) {
                return error(400, "Bad Request", "Invalid version");
            }

            StorageResult result{};
            if (request.method == "PUT") {
                if (!body.contains("name") || !body["name"].is_string()) {
                    return error(400, "Bad Request", "name must be a string");
                }
                std::int64_t value;
                if (!body.contains("value") || !readInt64(body["value"], value)) {
                    return error(400, "Bad Request", "value must be an integer");
                }
                result = storage_.replace(id, body["name"].get<std::string>(),
                                          value, version);
            } else {
                std::optional<std::string> name;
                std::optional<std::int64_t> value;
                if (body.contains("name")) {
                    if (!body["name"].is_string()) {
                        return error(400, "Bad Request", "name must be a string");
                    }
                    name = body["name"].get<std::string>();
                }
                if (body.contains("value")) {
                    std::int64_t parsedValue;
                    if (!readInt64(body["value"], parsedValue)) {
                        return error(400, "Bad Request", "value must be an integer");
                    }
                    value = parsedValue;
                }
                if (!name && !value) {
                    return error(400, "Bad Request", "PATCH requires name or value");
                }
                result = storage_.patch(id, name, value, version);
            }

            if (result.status == StorageStatus::not_found) {
                return error(404, "Not Found", "Item not found");
            }
            if (result.status == StorageStatus::version_conflict) {
                return error(409, "Conflict", "Version conflict");
            }
            if (result.status == StorageStatus::overflow) {
                return error(400, "Bad Request", "Version overflow");
            }
            return send(200, "OK", itemToJson(result.item));
        }
        return error(405, "Method Not Allowed", "Method not allowed");
    }

    if (path == "/items" || path == "/health") {
        return error(405, "Method Not Allowed", "Method not allowed");
    }
    if (path.starts_with("/items/")) {
        return error(400, "Bad Request", "Invalid item path");
    }
    return error(404, "Not Found", "Route not found");
}
