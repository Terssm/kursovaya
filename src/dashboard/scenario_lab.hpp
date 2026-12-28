#pragma once

#include "network/transport.hpp"

#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace raftkv::dashboard {

struct ScenarioNode {
    NodeId id{0};
    std::string container;
};

struct ScenarioEvent {
    std::uint64_t id{0};
    std::string type;
    std::string severity;
    std::string message;
    std::optional<NodeId> node;
    std::string data{"{}"};
    std::string timestamp;
};

struct VerificationResult {
    std::string operation;
    std::string key;
    std::string expected_value;
    std::string actual_value;
    int http_status{0};
    std::uint64_t duration_ms{0};
    std::string request_id;
    std::string expected_outcome;
    std::string actual_outcome;
    std::string result{"Failed"};
    std::string error;
};

class DockerControl final {
public:
    DockerControl(std::string socket_path, std::string raft_network,
                   std::map<NodeId, std::string> containers);
    bool available() const noexcept { return !socket_path_.empty(); }
    bool stop(NodeId node, std::string& error);
    bool start(NodeId node, std::string& error);
    bool partition(NodeId node, std::string& error);
    bool heal(NodeId node, std::string& error);
    std::optional<bool> running(NodeId node) const;
    std::optional<bool> on_raft_network(NodeId node) const;

private:
    std::string request(const std::string& method, const std::string& path,
                        const std::string& body, int& status) const;
    bool container_action(NodeId node, const char* action, std::string& error);
    bool network_action(NodeId node, const char* action, std::string& error);
    std::string socket_path_;
    std::string raft_network_;
    std::map<NodeId, std::string> containers_;
};

class ScenarioLab final {
public:
    using ClusterSnapshot = std::function<std::string()>;

    ScenarioLab(std::vector<NodeId> node_ids, std::map<NodeId, TcpEndpoint> endpoints,
                ClusterSnapshot snapshot, DockerControl docker, std::string state_path,
                std::chrono::milliseconds freshness = std::chrono::milliseconds{4000});
    ~ScenarioLab();
    ScenarioLab(const ScenarioLab&) = delete;
    ScenarioLab& operator=(const ScenarioLab&) = delete;

    std::string catalog() const;
    std::string status() const;
    std::string events() const;
    std::string start(const std::string& scenario, const std::string& body);
    std::string restore();
    std::string execute_operation(const std::string& body);

private:
    void run(std::string scenario, std::string body, std::uint64_t run_id);
    void recover(std::uint64_t run_id);
    void add_event(const std::string& type, const std::string& severity,
                   const std::string& message, std::optional<NodeId> node = {},
                   std::string data = "{}");
    bool begin(const std::string& scenario, std::uint64_t& run_id);
    bool parse_ids(const std::string& body, const std::string& field,
                   std::vector<NodeId>& result, std::size_t expected) const;
    void persist() const;
    bool fresh_snapshot(const std::string& snapshot, std::string& error) const;
    bool wait_for_cluster(std::function<bool(const std::string&)> predicate,
                          std::chrono::milliseconds timeout, std::string& latest);
    VerificationResult verify_put_get(const std::string& key, const std::string& value,
                                      const std::vector<NodeId>& preferred = {});
    VerificationResult verify_unavailable(const std::string& key, const std::string& value,
                                          const std::vector<NodeId>& preferred);
    void append_verification(VerificationResult result);

    std::vector<NodeId> node_ids_;
    std::map<NodeId, TcpEndpoint> endpoints_;
    ClusterSnapshot snapshot_;
    DockerControl docker_;
    std::string state_path_;
    mutable std::mutex mutex_;
    std::thread worker_;
    std::string scenario_;
    std::string phase_{"Idle"};
    std::string error_;
    std::uint64_t run_id_{0};
    std::vector<NodeId> affected_;
    std::vector<ScenarioEvent> events_;
    std::uint64_t next_event_id_{1};
    std::chrono::milliseconds freshness_;
    std::vector<VerificationResult> verification_;
    std::string request_prefix_;
    std::uint64_t next_request_id_{1};
};

} // namespace raftkv::dashboard
