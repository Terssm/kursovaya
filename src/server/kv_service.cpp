#include "server/kv_service.hpp"

#include <stdexcept>
#include <utility>

namespace raftkv {

namespace {

bool partial_identity(const RequestIdentity& identity) {
    return !identity.client_id.empty() || !identity.request_id.empty();
}

class NodeLock {
public:
    explicit NodeLock(std::mutex* mutex) : mutex_(mutex), lock_() {
        if (mutex_ != nullptr) lock_ = std::unique_lock<std::mutex>(*mutex_);
    }

    void unlock() { if (lock_.owns_lock()) lock_.unlock(); }
    void lock() { if (mutex_ != nullptr) lock_.lock(); }

private:
    std::mutex* mutex_;
    std::unique_lock<std::mutex> lock_;
};

bool same_command(const Command& left, const Command& right) {
    if (left.type != right.type || left.key != right.key || left.value != right.value ||
        left.expected_value != right.expected_value || left.expected_present != right.expected_present ||
        left.request_identity.client_id != right.request_identity.client_id ||
        left.request_identity.request_id != right.request_identity.request_id ||
        left.transaction_operations.size() != right.transaction_operations.size() ||
        left.transaction_read_set.size() != right.transaction_read_set.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.transaction_operations.size(); ++index) {
        const auto& lhs = left.transaction_operations[index];
        const auto& rhs = right.transaction_operations[index];
        if (lhs.type != rhs.type || lhs.key != rhs.key || lhs.value != rhs.value ||
            lhs.expected_value != rhs.expected_value || lhs.expected_present != rhs.expected_present) {
            return false;
        }
    }
    for (std::size_t index = 0; index < left.transaction_read_set.size(); ++index) {
        const auto& lhs = left.transaction_read_set[index];
        const auto& rhs = right.transaction_read_set[index];
        if (lhs.type != rhs.type || lhs.key != rhs.key || lhs.value != rhs.value ||
            lhs.expected_value != rhs.expected_value || lhs.expected_present != rhs.expected_present) {
            return false;
        }
    }
    return true;
}

void replicate_without_holding_node_mutex(RaftNode& raft, Transport& transport,
                                          std::mutex* node_mutex) {
    NodeLock initial_lock(node_mutex);
    const auto rounds = raft.last_log_index() + raft.peers().size() + 2;
    initial_lock.unlock();
    for (LogIndex round = 0; round < rounds; ++round) {
        bool made_progress = false;
        for (const auto peer : raft.peers()) {
            NodeLock lock(node_mutex);
            const auto request = raft.replication_request(peer);
            lock.unlock();
            if (!request.has_value()) continue;

            AppendEntriesResponse response;
            try {
                response = transport.send_append_entries(peer, *request);
            } catch (const TransportError&) {
                continue;
            }

            lock.lock();
            raft.handle_replication_response(peer, *request, response);
            made_progress = true;
        }
        NodeLock lock(node_mutex);
        if (raft.role() != NodeRole::Leader || raft.commit_index() == raft.last_log_index()) return;
        if (!made_progress) return;
    }
}

bool confirm_without_holding_node_mutex(RaftNode& raft, Transport& transport,
                                        std::mutex* node_mutex) {
    NodeLock lock(node_mutex);
    if (raft.failed() || raft.role() != NodeRole::Leader) return false;
    const auto term = raft.current_term();
    const AppendEntriesRequest probe{
        .term = term, .leader_id = raft.id(), .prev_log_index = 0,
        .prev_log_term = 0, .entries = {}, .leader_commit = raft.commit_index()};
    std::size_t acknowledgements = 1;
    for (const auto peer : raft.peers()) {
        lock.unlock();
        AppendEntriesResponse response;
        try {
            response = transport.send_append_entries(peer, probe);
        } catch (const TransportError&) {
            lock.lock();
            continue;
        }
        lock.lock();
        if (response.term > raft.current_term()) {
            raft.observe_higher_term(response.term);
            return false;
        }
        if (raft.role() != NodeRole::Leader || raft.current_term() != term) return false;
        if (response.term == term && response.success) ++acknowledgements;
    }
    return raft.role() == NodeRole::Leader && acknowledgements >= raft.majority();
}

bool establish_read_barrier_without_holding_node_mutex(RaftNode& raft, Transport& transport,
                                                       std::mutex* node_mutex) {
    NodeLock lock(node_mutex);
    if (raft.failed() || raft.role() != NodeRole::Leader) return false;
    bool current_term_entry = false;
    for (const auto& entry : raft.log()) {
        if (entry.term == raft.current_term()) {
            current_term_entry = true;
            break;
        }
    }
    if (!current_term_entry && raft.log().empty()) {
        lock.unlock();
        return confirm_without_holding_node_mutex(raft, transport, node_mutex);
    }
    if (!current_term_entry) {
        raft.append_entry(Command{.type = CommandType::Noop});
    }
    lock.unlock();
    replicate_without_holding_node_mutex(raft, transport, node_mutex);
    lock.lock();
    if (raft.failed() || raft.role() != NodeRole::Leader) return false;
    bool committed = false;
    for (const auto& entry : raft.log()) {
        if (entry.term == raft.current_term() && entry.index <= raft.commit_index()) {
            committed = true;
            break;
        }
    }
    lock.unlock();
    return committed && confirm_without_holding_node_mutex(raft, transport, node_mutex);
}

} // namespace

KvService::KvService(RaftNode& raft, Transport& transport, Storage& storage,
                     std::mutex* node_mutex)
    : raft_(raft), transport_(transport), storage_(storage), node_mutex_(node_mutex) {}

bool KvService::committed_entry_matches(LogIndex index, Term term,
                                        const Command& expected) const {
    if (raft_.commit_index() < index || index == 0 || index > raft_.last_log_index()) {
        return false;
    }
    const auto& entries = raft_.log();
    const auto& actual = entries[static_cast<std::size_t>(index - 1)];
    if (actual.index != index || actual.term != term || !same_command(actual.command, expected)) {
        return false;
    }
    return raft_.apply_result(index).has_value();
}

bool KvService::committed_entry_matches(LogIndex index, const Command& expected) const {
    if (index == 0 || index > raft_.last_log_index()) return false;
    return committed_entry_matches(index, raft_.log()[static_cast<std::size_t>(index - 1)].term, expected);
}

WriteResult KvService::put(std::string key, std::string value, RequestIdentity identity) {
    std::lock_guard lock(mutex_);
    NodeLock node_lock(node_mutex_);
    if (raft_.failed()) return {.error = ServiceError::Timeout};
    if (raft_.role() != NodeRole::Leader) return {.error = ServiceError::NotLeader};
    if (partial_identity(identity) && !identity.valid()) return {.error = ServiceError::InvalidRequest};
    if (!raft_.request_matches(identity, {.type = CommandType::Put, .key = key, .value = value,
                                          .request_identity = identity})) return {.error = ServiceError::InvalidRequest};
    if (const auto previous = raft_.applied_request_result(identity); previous.has_value()) {
        return {.error = previous->second ? ServiceError::None : ServiceError::Conflict, .index = previous->first};
    }
    if (const auto existing = raft_.request_entry(identity); existing.has_value()) {
        node_lock.unlock();
        const auto barrier_ok = establish_read_barrier_without_holding_node_mutex(
            raft_, transport_, node_mutex_);
        node_lock.lock();
        if (!barrier_ok) return {.error = ServiceError::NotCommitted, .index = existing->index};
        if (!committed_entry_matches(existing->index, existing->term, existing->command))
            return {.error = ServiceError::NotCommitted, .index = existing->index};
        return {.error = raft_.apply_result(existing->index).value_or(true) ? ServiceError::None : ServiceError::Conflict,
                .index = existing->index};
    }

    LogEntry entry;
    try {
        entry = raft_.append_entry(
            {.type = CommandType::Put, .key = std::move(key), .value = std::move(value),
             .expected_value = {}, .transaction_operations = {}, .request_identity = std::move(identity)});
    } catch (const std::invalid_argument&) {
        return {.error = ServiceError::InvalidRequest};
    }
    node_lock.unlock();
    replicate_without_holding_node_mutex(raft_, transport_, node_mutex_);
    node_lock.lock();
    if (!committed_entry_matches(entry.index, entry.term, entry.command))
        return {.error = ServiceError::NotCommitted, .index = entry.index};
    return {.error = ServiceError::None, .index = entry.index};
}

WriteResult KvService::erase(std::string key, RequestIdentity identity) {
    std::lock_guard lock(mutex_);
    NodeLock node_lock(node_mutex_);
    if (raft_.failed()) return {.error = ServiceError::Timeout};
    if (raft_.role() != NodeRole::Leader) return {.error = ServiceError::NotLeader};
    if (partial_identity(identity) && !identity.valid()) return {.error = ServiceError::InvalidRequest};
    if (!raft_.request_matches(identity, {.type = CommandType::Delete, .key = key,
                                          .request_identity = identity})) return {.error = ServiceError::InvalidRequest};
    if (const auto previous = raft_.applied_request_result(identity); previous.has_value()) {
        return {.error = previous->second ? ServiceError::None : ServiceError::Conflict, .index = previous->first};
    }
    if (const auto existing = raft_.request_entry(identity); existing.has_value()) {
        node_lock.unlock();
        const auto barrier_ok = establish_read_barrier_without_holding_node_mutex(
            raft_, transport_, node_mutex_);
        node_lock.lock();
        if (!barrier_ok) return {.error = ServiceError::NotCommitted, .index = existing->index};
        if (!committed_entry_matches(existing->index, existing->term, existing->command))
            return {.error = ServiceError::NotCommitted, .index = existing->index};
        return {.error = raft_.apply_result(existing->index).value_or(true) ? ServiceError::None : ServiceError::Conflict,
                .index = existing->index};
    }

    LogEntry entry;
    try {
        entry = raft_.append_entry(
            {.type = CommandType::Delete, .key = std::move(key), .value = {},
             .expected_value = {}, .transaction_operations = {}, .request_identity = std::move(identity)});
    } catch (const std::invalid_argument&) {
        return {.error = ServiceError::InvalidRequest};
    }
    node_lock.unlock();
    replicate_without_holding_node_mutex(raft_, transport_, node_mutex_);
    node_lock.lock();
    if (!committed_entry_matches(entry.index, entry.term, entry.command))
        return {.error = ServiceError::NotCommitted, .index = entry.index};
    return {.error = ServiceError::None, .index = entry.index};
}

WriteResult KvService::compare_and_set(std::string key, std::string expected_value, std::string new_value,
                                        RequestIdentity identity, std::optional<bool> expected_present) {
    std::lock_guard lock(mutex_);
    NodeLock node_lock(node_mutex_);
    if (raft_.failed()) return {.error = ServiceError::Timeout};
    const bool present = expected_present.value_or(!expected_value.empty());
    if (raft_.role() != NodeRole::Leader) return {.error = ServiceError::NotLeader};
    if (partial_identity(identity) && !identity.valid()) return {.error = ServiceError::InvalidRequest};
    if (!raft_.request_matches(identity, {.type = CommandType::CompareAndSet, .key = key,
        .value = new_value, .expected_value = expected_value,
        .transaction_operations = {}, .transaction_read_set = {},
         .request_identity = identity, .expected_present = present})) {
        return {.error = ServiceError::InvalidRequest};
    }
    if (const auto previous = raft_.applied_request_result(identity); previous.has_value()) {
        return {.error = previous->second ? ServiceError::None : ServiceError::Conflict, .index = previous->first};
    }
    if (const auto existing = raft_.request_entry(identity); existing.has_value()) {
        node_lock.unlock();
        const auto barrier_ok = establish_read_barrier_without_holding_node_mutex(
            raft_, transport_, node_mutex_);
        node_lock.lock();
        if (!barrier_ok) return {.error = ServiceError::NotCommitted, .index = existing->index};
        if (!committed_entry_matches(existing->index, existing->term, existing->command))
            return {.error = ServiceError::NotCommitted, .index = existing->index};
        return {.error = raft_.apply_result(existing->index).value_or(false) ? ServiceError::None : ServiceError::Conflict,
                .index = existing->index};
    }

    LogEntry entry;
    try {
        entry = raft_.append_entry({
            .type = CommandType::CompareAndSet,
            .key = std::move(key),
            .value = std::move(new_value),
            .expected_value = expected_value,
            .transaction_operations = {}, .transaction_read_set = {},
            .request_identity = std::move(identity), .expected_present = present});
    } catch (const std::invalid_argument&) {
        return {.error = ServiceError::InvalidRequest};
    }
    node_lock.unlock();
    replicate_without_holding_node_mutex(raft_, transport_, node_mutex_);
    node_lock.lock();
    if (!committed_entry_matches(entry.index, entry.term, entry.command))
        return {.error = ServiceError::NotCommitted, .index = entry.index};
    if (!raft_.apply_result(entry.index).value_or(false)) return {.error = ServiceError::Conflict, .index = entry.index};
    return {.error = ServiceError::None, .index = entry.index};
}

WriteResult KvService::commit_transaction(std::vector<TransactionOperation> operations,
                                           RequestIdentity identity,
                                           std::vector<TransactionOperation> read_set) {
    std::lock_guard lock(mutex_);
    NodeLock node_lock(node_mutex_);
    if (raft_.failed()) return {.error = ServiceError::Timeout};
    if (raft_.role() != NodeRole::Leader) return {.error = ServiceError::NotLeader};
    if (partial_identity(identity) && !identity.valid()) return {.error = ServiceError::InvalidRequest};
    if (!raft_.request_matches(identity, {.type = CommandType::TransactionCommit,
        .transaction_operations = operations, .transaction_read_set = read_set,
        .request_identity = identity})) {
        return {.error = ServiceError::InvalidRequest};
    }
    if (const auto previous = raft_.applied_request_result(identity); previous.has_value()) {
        return {.error = previous->second ? ServiceError::None : ServiceError::Conflict, .index = previous->first};
    }
    if (const auto existing = raft_.request_entry(identity); existing.has_value()) {
        node_lock.unlock();
        const auto barrier_ok = establish_read_barrier_without_holding_node_mutex(
            raft_, transport_, node_mutex_);
        node_lock.lock();
        if (!barrier_ok) return {.error = ServiceError::NotCommitted, .index = existing->index};
        if (!committed_entry_matches(existing->index, existing->term, existing->command))
            return {.error = ServiceError::NotCommitted, .index = existing->index};
        return {.error = raft_.apply_result(existing->index).value_or(false) ? ServiceError::None : ServiceError::Conflict,
                .index = existing->index};
    }
    LogEntry entry;
    try {
        entry = raft_.append_entry({
            .type = CommandType::TransactionCommit,
            .key = {}, .value = {}, .expected_value = {},
            .transaction_operations = std::move(operations),
            .transaction_read_set = std::move(read_set), .request_identity = std::move(identity)});
    } catch (const std::invalid_argument&) {
        return {.error = ServiceError::InvalidRequest};
    }
    node_lock.unlock();
    replicate_without_holding_node_mutex(raft_, transport_, node_mutex_);
    node_lock.lock();
    if (!committed_entry_matches(entry.index, entry.term, entry.command))
        return {.error = ServiceError::NotCommitted, .index = entry.index};
    if (!raft_.apply_result(entry.index).value_or(false)) return {.error = ServiceError::Conflict, .index = entry.index};
    return {.error = ServiceError::None, .index = entry.index};
}

ReadResult KvService::get(const std::string& key) {
    std::lock_guard lock(mutex_);
    NodeLock node_lock(node_mutex_);
    if (raft_.failed()) return {.error = ServiceError::Timeout, .value = std::nullopt};
    if (raft_.role() != NodeRole::Leader) {
        return {.error = ServiceError::NotLeader, .value = std::nullopt};
    }
    node_lock.unlock();
    const auto barrier_ok = establish_read_barrier_without_holding_node_mutex(
        raft_, transport_, node_mutex_);
    node_lock.lock();
    if (!barrier_ok) {
        return {.error = ServiceError::NoQuorum, .value = std::nullopt};
    }
    return {.error = ServiceError::None, .value = storage_.get(key)};
}

bool KvService::ready() {
    std::lock_guard lock(mutex_);
    NodeLock node_lock(node_mutex_);
    if (raft_.failed() || raft_.role() != NodeRole::Leader) return false;
    node_lock.unlock();
    return confirm_without_holding_node_mutex(raft_, transport_, node_mutex_);
}

} // namespace raftkv
