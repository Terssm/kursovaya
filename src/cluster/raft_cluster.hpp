#pragma once

#include "network/transport.hpp"
#include "raft/raft_node.hpp"

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <vector>
#include <mutex>

namespace raftkv {

class RaftCluster {
public:
    explicit RaftCluster(std::size_t node_count);
    ~RaftCluster();

    RaftCluster(const RaftCluster&) = delete;
    RaftCluster& operator=(const RaftCluster&) = delete;

    void tick(std::chrono::milliseconds elapsed);
    void stop_node(NodeId id);
    void set_link_blocked(NodeId from, NodeId to, bool blocked);
    void set_link_delay(NodeId from, NodeId to, std::chrono::milliseconds delay);
    std::optional<NodeId> leader_id() const;
    RaftNode& node(NodeId id);
    const RaftNode& node(NodeId id) const;

private:
    struct Member {
        NodeId id;
        bool active{true};
        std::unique_ptr<RaftNode> node;
        std::unique_ptr<TcpTransport> transport;
        std::shared_ptr<std::mutex> mutex{std::make_shared<std::mutex>()};
    };

    std::vector<Member> members_;
    Member& member(NodeId id);
    const Member& member(NodeId id) const;
};

} // namespace raftkv
