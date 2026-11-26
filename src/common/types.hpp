#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <limits>
#include <optional>

namespace raftkv {

using NodeId = std::uint32_t;
using Term = std::uint64_t;
using LogIndex = std::uint64_t;

struct RequestIdentity {
    std::string client_id;
    std::string request_id;

    bool valid() const noexcept { return !client_id.empty() && !request_id.empty(); }
};

enum class NodeRole { Follower, Candidate, Leader };
enum class CommandType { Put, Delete, CompareAndSet, TransactionCommit, Noop };

struct TransactionOperation {
    CommandType type{CommandType::Put};
    std::string key;
    std::string value;
    std::string expected_value;
    bool expected_present{false};
};

struct Command {
    CommandType type{CommandType::Put};
    std::string key;
    std::string value;
    std::string expected_value;
    std::vector<TransactionOperation> transaction_operations;
    std::vector<TransactionOperation> transaction_read_set;
    RequestIdentity request_identity{};
    bool expected_present{true};
};

struct LogEntry {
    Term term{0};
    LogIndex index{0};
    Command command{};
};

struct RequestVoteRequest {
    Term term{0};
    NodeId candidate_id{0};
    LogIndex last_log_index{0};
    Term last_log_term{0};
};

struct RequestVoteResponse {
    Term term{0};
    bool vote_granted{false};
};

struct AppendEntriesRequest {
    Term term{0};
    NodeId leader_id{0};
    LogIndex prev_log_index{0};
    Term prev_log_term{0};
    std::vector<LogEntry> entries;
    LogIndex leader_commit{0};
};

struct AppendEntriesResponse {
    Term term{0};
    bool success{false};
};

// Keep admission and batching below the transport frame limit so a command
// accepted by the leader can always be sent to followers.
inline constexpr std::size_t kMaxRpcFrameSize = 1024U * 1024U;
inline constexpr std::size_t kMaxAppendEntriesPayload = 900U * 1024U;
inline constexpr std::size_t kMaxTransactionItems = 10000;
inline constexpr std::size_t kMaxPersistentLogEntries = 1000000;
inline constexpr std::size_t kMaxAppliedHistoryEntries = 10000;

inline bool add_size_checked(std::size_t& total, std::size_t value) noexcept {
    if (value > std::numeric_limits<std::size_t>::max() - total) return false;
    total += value;
    return true;
}

inline bool add_string_size(std::size_t& total, const std::string& value) noexcept {
    return value.size() <= std::numeric_limits<std::uint32_t>::max() &&
        add_size_checked(total, sizeof(std::uint32_t) + value.size());
}

inline std::optional<std::size_t> command_wire_size(const Command& command) noexcept {
    std::size_t total = sizeof(std::uint8_t);
    if (!add_string_size(total, command.key) || !add_string_size(total, command.value) ||
        !add_string_size(total, command.expected_value) ||
        !add_string_size(total, command.request_identity.client_id) ||
        !add_string_size(total, command.request_identity.request_id) ||
        command.transaction_operations.size() > std::numeric_limits<std::uint32_t>::max() ||
        !add_size_checked(total, sizeof(std::uint32_t))) return std::nullopt;
    for (const auto& operation : command.transaction_operations) {
        if (!add_size_checked(total, sizeof(std::uint8_t) + sizeof(std::uint8_t)) ||
            !add_string_size(total, operation.key) || !add_string_size(total, operation.value) ||
            !add_string_size(total, operation.expected_value)) return std::nullopt;
    }
    if (command.transaction_read_set.size() > std::numeric_limits<std::uint32_t>::max() ||
        !add_size_checked(total, sizeof(std::uint32_t))) return std::nullopt;
    for (const auto& dependency : command.transaction_read_set) {
        if (!add_string_size(total, dependency.key) ||
            !add_size_checked(total, sizeof(std::uint8_t)) ||
            !add_string_size(total, dependency.expected_value)) return std::nullopt;
    }
    return total;
}

inline std::optional<std::size_t> append_entries_payload_size(
    const std::vector<LogEntry>& entries) noexcept {
    std::size_t total = sizeof(std::uint8_t) + sizeof(Term) + sizeof(NodeId) +
        sizeof(LogIndex) + sizeof(Term) + sizeof(std::uint32_t) + sizeof(LogIndex);
    if (entries.size() > std::numeric_limits<std::uint32_t>::max()) return std::nullopt;
    for (const auto& entry : entries) {
        const auto command_size = command_wire_size(entry.command);
        if (!command_size.has_value() ||
            !add_size_checked(total, sizeof(Term) + sizeof(LogIndex) + command_size.value())) {
            return std::nullopt;
        }
    }
    return total;
}

} // namespace raftkv
