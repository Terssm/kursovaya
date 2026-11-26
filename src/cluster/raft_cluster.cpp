#include "cluster/raft_cluster.hpp"

#include <stdexcept>

namespace raftkv {

RaftCluster::RaftCluster(std::size_t node_count) {
    if (node_count < 3) throw std::invalid_argument("RaftCluster needs at least three nodes");

    members_.reserve(node_count);
    for (std::size_t index = 0; index < node_count; ++index) {
        const auto id = static_cast<NodeId>(index + 1);
        std::vector<NodeId> peers;
        for (std::size_t peer_index = 0; peer_index < node_count; ++peer_index) {
            if (peer_index != index) peers.push_back(static_cast<NodeId>(peer_index + 1));
        }
        members_.push_back(Member{
            .id = id,
            .node = std::make_unique<RaftNode>(id, std::move(peers),
                                                std::chrono::milliseconds{150},
                                                std::chrono::milliseconds{300},
                                                std::chrono::milliseconds{50}),
            .transport = std::make_unique<TcpTransport>(
                id, TcpEndpoint{"127.0.0.1", 0}, std::map<NodeId, TcpEndpoint>{})});
    }

    for (auto& member_value : members_) {
        const auto mutex = member_value.mutex;
        auto* node = member_value.node.get();
        member_value.transport->set_request_vote_handler(
            [node, mutex](const RequestVoteRequest& request) {
                std::lock_guard lock(*mutex);
                return node->handle_request_vote(request);
            });
        member_value.transport->set_append_entries_handler(
            [node, mutex](const AppendEntriesRequest& request) {
                std::lock_guard lock(*mutex);
                return node->handle_append_entries(request);
            });
        member_value.transport->start();
    }

    for (auto& member_value : members_) {
        for (const auto& peer : members_) {
            if (member_value.id != peer.id) {
                member_value.transport->set_peer_endpoint(
                    peer.id, TcpEndpoint{"127.0.0.1", peer.transport->port()});
            }
        }
    }
}

RaftCluster::~RaftCluster() {
    for (auto& member_value : members_) member_value.transport->stop();
}

void RaftCluster::tick(std::chrono::milliseconds elapsed) {
    for (auto& member_value : members_) {
        if (!member_value.active) continue;
        std::lock_guard lock(*member_value.mutex);

        if (const auto request = member_value.node->tick(elapsed); request.has_value()) {
            member_value.node->send_request_votes(*member_value.transport, request.value());
        }

        if (const auto heartbeat = member_value.node->tick_heartbeat(elapsed); heartbeat.has_value()) {
            member_value.node->replicate_log(*member_value.transport);
        }
    }
}

void RaftCluster::stop_node(NodeId id) {
    auto& member_value = member(id);
    if (!member_value.active) return;
    member_value.active = false;
    member_value.transport->stop();
}

void RaftCluster::set_link_blocked(NodeId from, NodeId to, bool blocked) {
    member(from).transport->set_link_blocked(to, blocked);
}

void RaftCluster::set_link_delay(NodeId from, NodeId to, std::chrono::milliseconds delay) {
    member(from).transport->set_link_delay(to, delay);
}

std::optional<NodeId> RaftCluster::leader_id() const {
    for (const auto& member_value : members_) {
        std::lock_guard lock(*member_value.mutex);
        if (member_value.active && member_value.node->role() == NodeRole::Leader) {
            return member_value.id;
        }
    }
    return std::nullopt;
}

RaftNode& RaftCluster::node(NodeId id) { return *member(id).node; }
const RaftNode& RaftCluster::node(NodeId id) const { return *member(id).node; }

RaftCluster::Member& RaftCluster::member(NodeId id) {
    for (auto& member_value : members_) if (member_value.id == id) return member_value;
    throw std::out_of_range("unknown cluster node");
}

const RaftCluster::Member& RaftCluster::member(NodeId id) const {
    for (const auto& member_value : members_) if (member_value.id == id) return member_value;
    throw std::out_of_range("unknown cluster node");
}

} // namespace raftkv
