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
    KvService(RaftNode& raft, Transport& transport, Storage& storage);

    WriteResult put(std::string key, std::string value, RequestIdentity identity = {});
    WriteResult erase(std::string key, RequestIdentity identity = {});
    WriteResult compare_and_set(std::string key, std::string expected_value, std::string new_value,
                                RequestIdentity identity = {});
    WriteResult commit_transaction(std::vector<TransactionOperation> operations, RequestIdentity identity = {});
    ReadResult get(const std::string& key);

private:
    RaftNode& raft_;
    Transport& transport_;
    Storage& storage_;
    mutable std::mutex mutex_;
};

} // namespace raftkv
