#include "Storage.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>
#include <string>

Item Storage::create(const std::string& name, std::int64_t value) {
    std::lock_guard lock(mutex_);
    if (nextId_ == 0) throw std::overflow_error("item id exhausted");
    Item item{nextId_++, name, value, 1};
    items_.emplace(item.id, item);
    return item;
}
std::optional<Item> Storage::get(std::uint64_t id) const {
    std::lock_guard lock(mutex_);
    auto it = items_.find(id);
    return it == items_.end() ? std::nullopt : std::optional<Item>(it->second);
}
std::vector<Item> Storage::getAll(std::size_t offset, std::size_t limit) const {
    std::lock_guard lock(mutex_);
    std::vector<Item> all;
    all.reserve(items_.size());
    for (const auto& pair : items_) all.push_back(pair.second);
    std::sort(all.begin(), all.end(), [](const Item& a, const Item& b) { return a.id < b.id; });
    if (offset >= all.size() || limit == 0) return {};
    const auto end = offset + std::min(limit, all.size() - offset);
    return {all.begin() + static_cast<std::ptrdiff_t>(offset), all.begin() + static_cast<std::ptrdiff_t>(end)};
}
StorageResult Storage::replace(std::uint64_t id, const std::string& name, std::int64_t value,
                               std::optional<std::uint64_t> expected) {
    std::lock_guard lock(mutex_);
    auto it = items_.find(id);
    if (it == items_.end()) return {StorageStatus::not_found, {}};
    auto& item = it->second;
    if (expected && *expected != item.version) return {StorageStatus::version_conflict, item};
    if (item.version == std::numeric_limits<std::uint64_t>::max()) return {StorageStatus::overflow, item};
    item.name = name; item.value = value; ++item.version;
    return {StorageStatus::ok, item};
}
StorageResult Storage::patch(std::uint64_t id, std::optional<std::string> name,
                             std::optional<std::int64_t> value,
                             std::optional<std::uint64_t> expected) {
    std::lock_guard lock(mutex_);
    auto it = items_.find(id);
    if (it == items_.end()) return {StorageStatus::not_found, {}};
    auto& item = it->second;
    if (expected && *expected != item.version) return {StorageStatus::version_conflict, item};
    if (item.version == std::numeric_limits<std::uint64_t>::max()) return {StorageStatus::overflow, item};
    if (name) item.name = std::move(*name);
    if (value) item.value = *value;
    ++item.version;
    return {StorageStatus::ok, item};
}
bool Storage::remove(std::uint64_t id) {
    std::lock_guard lock(mutex_);
    return items_.erase(id) != 0;
}
StorageResult Storage::increment(std::uint64_t id, std::int64_t delta) {
    std::lock_guard lock(mutex_);
    auto it = items_.find(id);
    if (it == items_.end()) return {StorageStatus::not_found, {}};
    auto& item = it->second;
    if ((delta > 0 && item.value > std::numeric_limits<std::int64_t>::max() - delta) ||
        (delta < 0 && item.value < std::numeric_limits<std::int64_t>::min() - delta) ||
        item.version == std::numeric_limits<std::uint64_t>::max())
        return {StorageStatus::overflow, item};
    item.value += delta; ++item.version;
    return {StorageStatus::ok, item};
}
