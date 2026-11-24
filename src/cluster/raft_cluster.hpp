#pragma once

#include "network/transport.hpp"
#include "raft/raft_node.hpp"

#include <chrono>
#include <cstddef>
#include <memory>
#include <vector>

namespace raftkv {

class RaftCluster {
public:
    explicit RaftCluster(std::size_t node_count);
    ~RaftCluster();

    RaftCluster(const RaftCluster&) = delete;
    RaftCluster& operator=(const RaftCluster&) = delete;

    void tick(std::chrono::milliseconds elapsed);
    void stop_node(NodeId id);
    RaftNode& node(NodeId id);
    const RaftNode& node(NodeId id) const;

private:
    struct Member {
        NodeId id;
        bool active{true};
        std::unique_ptr<RaftNode> node;
        std::unique_ptr<TcpTransport> transport;
    };

    std::vector<Member> members_;
    Member& member(NodeId id);
    const Member& member(NodeId id) const;
};

} // namespace raftkv
