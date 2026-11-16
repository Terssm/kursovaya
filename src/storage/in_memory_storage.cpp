#include "storage/storage.hpp"

#include <unordered_map>
#include <utility>

namespace raftkv {

void InMemoryStorage::put(std::string key, std::string value) {
    values_[std::move(key)] = std::move(value);
}

bool InMemoryStorage::erase(const std::string& key) {
    return values_.erase(key) != 0;
}

std::optional<std::string> InMemoryStorage::get(const std::string& key) const {
    const auto it = values_.find(key);
    return it == values_.end() ? std::nullopt : std::optional{it->second};
}

bool InMemoryStorage::contains(const std::string& key) const {
    return values_.contains(key);
}

std::size_t InMemoryStorage::size() const {
    return values_.size();
}

} // namespace raftkv
