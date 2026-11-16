#include "raft/raft_node.hpp"

#include <utility>

namespace raftkv {

RaftNode::RaftNode(
    NodeId id,
    std::vector<NodeId> peers,
    std::chrono::milliseconds election_timeout_min,
    std::chrono::milliseconds election_timeout_max,
    std::chrono::milliseconds heartbeat_interval)
    : id_(id),
      peers_(std::move(peers)),
      election_timeout_min_(election_timeout_min),
      election_timeout_max_(election_timeout_max),
      heartbeat_interval_(heartbeat_interval),
      random_engine_(id) {
    if (election_timeout_min_ > election_timeout_max_) {
        std::swap(election_timeout_min_, election_timeout_max_);
    }
    if (heartbeat_interval_ <= std::chrono::milliseconds::zero()) {
        heartbeat_interval_ = std::chrono::milliseconds{1};
    }
    reset_election_timer();
}

NodeId RaftNode::id() const noexcept { return id_; }
Term RaftNode::current_term() const noexcept { return current_term_; }
NodeRole RaftNode::role() const noexcept { return role_; }
std::optional<NodeId> RaftNode::voted_for() const noexcept { return voted_for_; }
std::optional<NodeId> RaftNode::leader_id() const noexcept { return leader_id_; }
LogIndex RaftNode::commit_index() const noexcept { return commit_index_; }

RequestVoteRequest RaftNode::start_election() {
    ++current_term_;
    role_ = NodeRole::Candidate;
    voted_for_ = id_;
    leader_id_.reset();
    votes_received_.clear();
    votes_received_.insert(id_);
    reset_election_timer();

    return RequestVoteRequest{
        .term = current_term_,
        .candidate_id = id_,
        .last_log_index = 0,
        .last_log_term = 0,
    };
}

std::optional<RequestVoteRequest> RaftNode::tick(std::chrono::milliseconds elapsed) {
    if (elapsed <= std::chrono::milliseconds::zero() || role_ == NodeRole::Leader) {
        return std::nullopt;
    }

    election_elapsed_ += elapsed;
    if (election_elapsed_ < election_timeout_) {
        return std::nullopt;
    }

    return start_election();
}

std::optional<AppendEntriesRequest> RaftNode::tick_heartbeat(
    std::chrono::milliseconds elapsed) {
    if (elapsed <= std::chrono::milliseconds::zero() || role_ != NodeRole::Leader) {
        return std::nullopt;
    }

    heartbeat_elapsed_ += elapsed;
    if (heartbeat_elapsed_ < heartbeat_interval_) {
        return std::nullopt;
    }

    reset_heartbeat_timer();
    return AppendEntriesRequest{
        .term = current_term_,
        .leader_id = id_,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {},
        .leader_commit = commit_index_,
    };
}

RequestVoteResponse RaftNode::handle_request_vote(const RequestVoteRequest& request) {
    if (request.term < current_term_) {
        return RequestVoteResponse{.term = current_term_, .vote_granted = false};
    }

    if (request.term > current_term_) {
        observe_higher_term(request.term);
    }

    const bool can_vote = !voted_for_.has_value() || voted_for_.value() == request.candidate_id;
    if (can_vote) {
        voted_for_ = request.candidate_id;
        reset_election_timer();
    }

    return RequestVoteResponse{.term = current_term_, .vote_granted = can_vote};
}

AppendEntriesResponse RaftNode::handle_append_entries(const AppendEntriesRequest& request) {
    if (request.term < current_term_) {
        return AppendEntriesResponse{.term = current_term_, .success = false};
    }

    if (request.term > current_term_) {
        observe_higher_term(request.term);
    }

    if (!request.entries.empty()) {
        return AppendEntriesResponse{.term = current_term_, .success = false};
    }

    role_ = NodeRole::Follower;
    leader_id_ = request.leader_id;
    reset_election_timer();
    return AppendEntriesResponse{.term = current_term_, .success = true};
}

void RaftNode::handle_request_vote_response(NodeId voter, const RequestVoteResponse& response) {
    if (response.term > current_term_) {
        observe_higher_term(response.term);
        return;
    }

    if (role_ != NodeRole::Candidate || response.term != current_term_ || !response.vote_granted) {
        return;
    }

    votes_received_.insert(voter);
    if (votes_received_.size() >= majority()) {
        become_leader();
    }
}

void RaftNode::become_leader() {
    role_ = NodeRole::Leader;
    leader_id_ = id_;
    reset_election_timer();
    reset_heartbeat_timer();
}

void RaftNode::observe_leader(Term term, NodeId leader_id) {
    if (term < current_term_) {
        return;
    }

    if (term > current_term_) {
        observe_higher_term(term);
    }

    role_ = NodeRole::Follower;
    leader_id_ = leader_id;
    reset_election_timer();
}

void RaftNode::observe_higher_term(Term term) {
    if (term <= current_term_) {
        return;
    }
    current_term_ = term;
    role_ = NodeRole::Follower;
    voted_for_.reset();
    leader_id_.reset();
    votes_received_.clear();
    reset_election_timer();
    reset_heartbeat_timer();
}

std::size_t RaftNode::votes_received() const noexcept { return votes_received_.size(); }

std::size_t RaftNode::majority() const noexcept { return (peers_.size() + 1U) / 2U + 1U; }

std::chrono::milliseconds RaftNode::election_timeout() const noexcept {
    return election_timeout_;
}

std::chrono::milliseconds RaftNode::election_elapsed() const noexcept {
    return election_elapsed_;
}

std::chrono::milliseconds RaftNode::heartbeat_elapsed() const noexcept {
    return heartbeat_elapsed_;
}

void RaftNode::reset_election_timer() {
    std::uniform_int_distribution<std::int64_t> distribution(
        election_timeout_min_.count(), election_timeout_max_.count());
    election_timeout_ = std::chrono::milliseconds{distribution(random_engine_)};
    election_elapsed_ = std::chrono::milliseconds::zero();
}

void RaftNode::reset_heartbeat_timer() {
    heartbeat_elapsed_ = std::chrono::milliseconds::zero();
}

} // namespace raftkv
