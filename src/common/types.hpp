#pragma once

#include <cstdint>
#include <string>
#include <vector>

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
enum class CommandType { Put, Delete, CompareAndSet, TransactionCommit };

struct TransactionOperation {
    CommandType type{CommandType::Put};
    std::string key;
    std::string value;
    std::string expected_value;
};

struct Command {
    CommandType type{CommandType::Put};
    std::string key;
    std::string value;
    std::string expected_value;
    std::vector<TransactionOperation> transaction_operations;
    RequestIdentity request_identity{};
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

} // namespace raftkv
