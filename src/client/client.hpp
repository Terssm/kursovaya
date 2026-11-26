#pragma once

#include "server/kv_service.hpp"

#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace raftkv {

struct ClientOptions {
    std::size_t max_attempts{3};
    std::chrono::milliseconds timeout{500};
    std::chrono::milliseconds backoff{0};
};

class Client {
public:
    Client(std::vector<NodeId> nodes, std::map<NodeId, KvService*> services,
           ClientOptions options = {});

    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    Client(Client&&) = delete;
    Client& operator=(Client&&) = delete;

    WriteResult put(std::string key, std::string value);
    WriteResult erase(std::string key);
    WriteResult compare_and_set(std::string key, std::string expected_value, std::string new_value);
    WriteResult compare_and_set_with_presence(std::string key, std::string expected_value,
                                               std::string new_value, bool expected_present);
    ReadResult get(const std::string& key);

    std::optional<NodeId> leader_hint() const noexcept;

private:
    std::vector<NodeId> nodes_;
    std::map<NodeId, KvService*> services_;
    ClientOptions options_;
    std::optional<NodeId> leader_hint_;
    std::string client_id_;
    std::uint64_t next_request_id_{1};

    std::vector<NodeId> attempt_order() const;
    bool retryable(ServiceError error) const noexcept;
    void remember_leader(NodeId node);
    RequestIdentity next_identity();
};

} // namespace raftkv
