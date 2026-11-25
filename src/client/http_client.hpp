#pragma once

#include "client/client.hpp"
#include "network/transport.hpp"

#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include <atomic>

namespace raftkv {

class HttpClient final {
public:
    HttpClient(std::vector<NodeId> nodes, std::map<NodeId, TcpEndpoint> endpoints,
               ClientOptions options = {});

    WriteResult put(std::string key, std::string value);
    WriteResult erase(std::string key);
    WriteResult compare_and_set(std::string key, std::string expected_value, std::string new_value);
    WriteResult commit_transaction(const std::vector<TransactionOperation>& operations);
    ReadResult get(const std::string& key);

    std::optional<NodeId> leader_hint() const noexcept;

private:
    struct Response {
        int status{0};
        std::string body;
        std::optional<NodeId> leader_id;
    };

    std::vector<NodeId> nodes_;
    std::map<NodeId, TcpEndpoint> endpoints_;
    ClientOptions options_;
    std::optional<NodeId> leader_hint_;

    std::vector<NodeId> attempt_order() const;
    Response request(NodeId node, const std::string& method, const std::string& target,
                     const std::string& body, const RequestIdentity& identity) const;
    bool retryable(int status) const noexcept;
    void remember_leader(NodeId node);
    RequestIdentity next_identity();
    std::string client_id_;
    std::uint64_t next_request_id_{1};
};

class HttpTransaction final {
public:
    explicit HttpTransaction(HttpClient& client) : client_(client) {}

    ReadResult read(const std::string& key);
    void write(std::string key, std::string value);
    void erase(std::string key);
    WriteResult commit();
    void abort() noexcept;
    bool active() const noexcept { return active_; }

private:
    HttpClient& client_;
    bool active_{true};
    std::vector<TransactionOperation> operations_;
    std::map<std::string, std::string> expected_values_;
    std::optional<ServiceError> pending_error_;
};

} // namespace raftkv
