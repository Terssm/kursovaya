#pragma once

#include "network/transport.hpp"
#include "raft/raft_node.hpp"
#include "storage/storage.hpp"

#include <optional>
#include <string>
#include <vector>
#include <mutex>

namespace raftkv {

enum class ServiceError {
    None,
    NotLeader,
    NotCommitted,
    NoQuorum,
    Conflict,
    Timeout,
    InvalidRequest,
};

struct WriteResult {
    ServiceError error{ServiceError::None};
    LogIndex index{0};

    bool ok() const noexcept { return error == ServiceError::None; }
};

struct ReadResult {
    ServiceError error{ServiceError::None};
    std::optional<std::string> value;

    bool ok() const noexcept { return error == ServiceError::None; }
};

class KvService {
public:
    KvService(RaftNode& raft, Transport& transport, Storage& storage,
              std::mutex* node_mutex = nullptr);

    WriteResult put(std::string key, std::string value, RequestIdentity identity = {});
    WriteResult erase(std::string key, RequestIdentity identity = {});
    WriteResult compare_and_set(std::string key, std::string expected_value, std::string new_value,
                                RequestIdentity identity = {}, std::optional<bool> expected_present = std::nullopt);
    WriteResult commit_transaction(std::vector<TransactionOperation> operations,
                                   RequestIdentity identity = {},
                                   std::vector<TransactionOperation> read_set = {});
    ReadResult get(const std::string& key);
    bool ready();

private:
    RaftNode& raft_;
    Transport& transport_;
    Storage& storage_;
    mutable std::mutex mutex_;
    std::mutex* node_mutex_{nullptr};

    bool committed_entry_matches(LogIndex index, const Command& expected) const;
    bool committed_entry_matches(LogIndex index, Term term, const Command& expected) const;
};

} // namespace raftkv
