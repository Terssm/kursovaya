#include "server/kv_service.hpp"

#include <utility>

namespace raftkv {

KvService::KvService(RaftNode& raft, Transport& transport, Storage& storage)
    : raft_(raft), transport_(transport), storage_(storage) {}

WriteResult KvService::put(std::string key, std::string value, RequestIdentity identity) {
    std::lock_guard lock(mutex_);
    if (raft_.role() != NodeRole::Leader) return {.error = ServiceError::NotLeader};
    if (const auto previous = raft_.applied_request_result(identity); previous.has_value()) {
        return {.error = previous->second ? ServiceError::None : ServiceError::Conflict, .index = previous->first};
    }
    if (const auto existing = raft_.request_entry(identity); existing.has_value()) {
        raft_.replicate_log(transport_);
        if (raft_.commit_index() < existing->index) return {.error = ServiceError::NotCommitted, .index = existing->index};
        return {.error = raft_.apply_result(existing->index).value_or(true) ? ServiceError::None : ServiceError::Conflict,
                .index = existing->index};
    }

    const auto entry = raft_.append_entry(
        {.type = CommandType::Put, .key = std::move(key), .value = std::move(value),
         .expected_value = {}, .transaction_operations = {}, .request_identity = std::move(identity)});
    raft_.replicate_log(transport_);
    if (raft_.commit_index() < entry.index) return {.error = ServiceError::NotCommitted, .index = entry.index};
    return {.error = ServiceError::None, .index = entry.index};
}

WriteResult KvService::erase(std::string key, RequestIdentity identity) {
    std::lock_guard lock(mutex_);
    if (raft_.role() != NodeRole::Leader) return {.error = ServiceError::NotLeader};
    if (const auto previous = raft_.applied_request_result(identity); previous.has_value()) {
        return {.error = previous->second ? ServiceError::None : ServiceError::Conflict, .index = previous->first};
    }
    if (const auto existing = raft_.request_entry(identity); existing.has_value()) {
        raft_.replicate_log(transport_);
        if (raft_.commit_index() < existing->index) return {.error = ServiceError::NotCommitted, .index = existing->index};
        return {.error = raft_.apply_result(existing->index).value_or(true) ? ServiceError::None : ServiceError::Conflict,
                .index = existing->index};
    }

    const auto entry = raft_.append_entry(
        {.type = CommandType::Delete, .key = std::move(key), .value = {},
         .expected_value = {}, .transaction_operations = {}, .request_identity = std::move(identity)});
    raft_.replicate_log(transport_);
    if (raft_.commit_index() < entry.index) return {.error = ServiceError::NotCommitted, .index = entry.index};
    return {.error = ServiceError::None, .index = entry.index};
}

WriteResult KvService::compare_and_set(std::string key, std::string expected_value, std::string new_value,
                                      RequestIdentity identity) {
    std::lock_guard lock(mutex_);
    if (raft_.role() != NodeRole::Leader) return {.error = ServiceError::NotLeader};
    if (const auto previous = raft_.applied_request_result(identity); previous.has_value()) {
        return {.error = previous->second ? ServiceError::None : ServiceError::Conflict, .index = previous->first};
    }
    if (const auto existing = raft_.request_entry(identity); existing.has_value()) {
        raft_.replicate_log(transport_);
        if (raft_.commit_index() < existing->index) return {.error = ServiceError::NotCommitted, .index = existing->index};
        return {.error = raft_.apply_result(existing->index).value_or(false) ? ServiceError::None : ServiceError::Conflict,
                .index = existing->index};
    }

    const auto entry = raft_.append_entry({
        .type = CommandType::CompareAndSet,
        .key = std::move(key),
        .value = std::move(new_value),
         .expected_value = std::move(expected_value), .transaction_operations = {},
         .request_identity = std::move(identity)});
    raft_.replicate_log(transport_);
    if (raft_.commit_index() < entry.index) return {.error = ServiceError::NotCommitted, .index = entry.index};
    if (!raft_.apply_result(entry.index).value_or(false)) return {.error = ServiceError::Conflict, .index = entry.index};
    return {.error = ServiceError::None, .index = entry.index};
}

WriteResult KvService::commit_transaction(std::vector<TransactionOperation> operations, RequestIdentity identity) {
    std::lock_guard lock(mutex_);
    if (raft_.role() != NodeRole::Leader) return {.error = ServiceError::NotLeader};
    if (const auto previous = raft_.applied_request_result(identity); previous.has_value()) {
        return {.error = previous->second ? ServiceError::None : ServiceError::Conflict, .index = previous->first};
    }
    if (const auto existing = raft_.request_entry(identity); existing.has_value()) {
        raft_.replicate_log(transport_);
        if (raft_.commit_index() < existing->index) return {.error = ServiceError::NotCommitted, .index = existing->index};
        return {.error = raft_.apply_result(existing->index).value_or(false) ? ServiceError::None : ServiceError::Conflict,
                .index = existing->index};
    }
    const auto entry = raft_.append_entry({
        .type = CommandType::TransactionCommit,
        .key = {}, .value = {}, .expected_value = {},
         .transaction_operations = std::move(operations), .request_identity = std::move(identity)});
    raft_.replicate_log(transport_);
    if (raft_.commit_index() < entry.index) return {.error = ServiceError::NotCommitted, .index = entry.index};
    if (!raft_.apply_result(entry.index).value_or(false)) return {.error = ServiceError::Conflict, .index = entry.index};
    return {.error = ServiceError::None, .index = entry.index};
}

ReadResult KvService::get(const std::string& key) {
    std::lock_guard lock(mutex_);
    if (raft_.role() != NodeRole::Leader) {
        return {.error = ServiceError::NotLeader, .value = std::nullopt};
    }
    if (!raft_.confirm_leadership(transport_)) {
        return {.error = ServiceError::NoQuorum, .value = std::nullopt};
    }
    return {.error = ServiceError::None, .value = storage_.get(key)};
}

} // namespace raftkv
