#pragma once

#include "common/types.hpp"

#include <chrono>
#include <cstdint>
#include <random>
#include <optional>
#include <unordered_set>
#include <vector>

namespace raftkv {

class RaftNode {
public:
    RaftNode(
        NodeId id,
        std::vector<NodeId> peers,
        std::chrono::milliseconds election_timeout_min = std::chrono::milliseconds{150},
        std::chrono::milliseconds election_timeout_max = std::chrono::milliseconds{300},
        std::chrono::milliseconds heartbeat_interval = std::chrono::milliseconds{50});

    NodeId id() const noexcept;
    Term current_term() const noexcept;
    NodeRole role() const noexcept;
    std::optional<NodeId> voted_for() const noexcept;
    std::optional<NodeId> leader_id() const noexcept;
    LogIndex commit_index() const noexcept;

    RequestVoteRequest start_election();
    std::optional<RequestVoteRequest> tick(std::chrono::milliseconds elapsed);
    std::optional<AppendEntriesRequest> tick_heartbeat(std::chrono::milliseconds elapsed);
    RequestVoteResponse handle_request_vote(const RequestVoteRequest& request);
    AppendEntriesResponse handle_append_entries(const AppendEntriesRequest& request);
    void handle_request_vote_response(NodeId voter, const RequestVoteResponse& response);
    void become_leader();
    void observe_leader(Term term, NodeId leader_id);
    void observe_higher_term(Term term);

    std::size_t votes_received() const noexcept;
    std::size_t majority() const noexcept;
    std::chrono::milliseconds election_timeout() const noexcept;
    std::chrono::milliseconds election_elapsed() const noexcept;
    std::chrono::milliseconds heartbeat_elapsed() const noexcept;

private:
    NodeId id_;
    std::vector<NodeId> peers_;
    Term current_term_{0};
    NodeRole role_{NodeRole::Follower};
    std::optional<NodeId> voted_for_;
    std::optional<NodeId> leader_id_;
    LogIndex commit_index_{0};
    std::unordered_set<NodeId> votes_received_;
    std::chrono::milliseconds election_timeout_min_;
    std::chrono::milliseconds election_timeout_max_;
    std::chrono::milliseconds election_timeout_{0};
    std::chrono::milliseconds election_elapsed_{0};
    std::chrono::milliseconds heartbeat_interval_;
    std::chrono::milliseconds heartbeat_elapsed_{0};
    std::mt19937 random_engine_;

    void reset_election_timer();
    void reset_heartbeat_timer();
};

} // namespace raftkv
