#include "server/transaction.hpp"

#include <utility>

namespace raftkv {

ReadResult Transaction::read(const std::string& key) {
    if (!active_) return {.error = ServiceError::Conflict, .value = std::nullopt};
    const auto result = service_.get(key);
    if (!result.ok()) {
        pending_error_ = result.error;
        return result;
    }
    expected_values_.try_emplace(key, result.value.value_or(""));
    return result;
}

void Transaction::write(std::string key, std::string value) {
    if (!active_) return;
    auto expected = expected_values_.find(key);
    if (expected == expected_values_.end()) {
        const auto current = service_.get(key);
        if (!current.ok()) {
            pending_error_ = current.error;
            return;
        }
        expected = expected_values_.emplace(key, current.value.value_or("")).first;
    }
    operations_.push_back({CommandType::Put, std::move(key), std::move(value), expected->second});
}

void Transaction::erase(std::string key) {
    if (!active_) return;
    auto expected = expected_values_.find(key);
    if (expected == expected_values_.end()) {
        const auto current = service_.get(key);
        if (!current.ok()) {
            pending_error_ = current.error;
            return;
        }
        expected = expected_values_.emplace(key, current.value.value_or("")).first;
    }
    operations_.push_back({CommandType::Delete, std::move(key), {}, expected->second});
}

WriteResult Transaction::commit() {
    if (!active_) return {.error = ServiceError::Conflict};
    active_ = false;
    if (pending_error_.has_value()) return {.error = pending_error_.value()};
    return service_.commit_transaction(std::move(operations_));
}

void Transaction::abort() noexcept {
    active_ = false;
    operations_.clear();
    expected_values_.clear();
    pending_error_.reset();
}

} // namespace raftkv
