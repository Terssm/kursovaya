#include "raft/raft_node.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>
#include <string>

namespace raftkv {

RaftNode::RaftNode(
    NodeId id,
    std::vector<NodeId> peers,
    std::chrono::milliseconds election_timeout_min,
    std::chrono::milliseconds election_timeout_max,
    std::chrono::milliseconds heartbeat_interval,
    RaftPersistence* persistence)
    : id_(id),
      peers_(std::move(peers)),
      election_timeout_min_(election_timeout_min),
      election_timeout_max_(election_timeout_max),
      heartbeat_interval_(heartbeat_interval),
      persistence_(persistence),
      random_engine_(std::random_device{}()) {
    if (election_timeout_min_ > election_timeout_max_) {
        std::swap(election_timeout_min_, election_timeout_max_);
    }
    if (heartbeat_interval_ <= std::chrono::milliseconds::zero()) {
        heartbeat_interval_ = std::chrono::milliseconds{1};
    }
    if (persistence_ != nullptr) {
        const auto state = persistence_->load();
        current_term_ = state.current_term;
        voted_for_ = state.voted_for;
        commit_index_ = std::min(state.commit_index, static_cast<LogIndex>(state.log.size()));
        log_ = state.log;
    }
    reset_election_timer();
}

NodeId RaftNode::id() const noexcept { return id_; }
Term RaftNode::current_term() const noexcept { return current_term_; }
NodeRole RaftNode::role() const noexcept { return role_; }
std::optional<NodeId> RaftNode::voted_for() const noexcept { return voted_for_; }
std::optional<NodeId> RaftNode::leader_id() const noexcept { return leader_id_; }
LogIndex RaftNode::commit_index() const noexcept { return commit_index_; }
LogIndex RaftNode::last_applied() const noexcept { return last_applied_; }
LogIndex RaftNode::last_log_index() const noexcept {
    return log_.empty() ? 0 : log_.back().index;
}
Term RaftNode::last_log_term() const noexcept {
    return log_.empty() ? 0 : log_.back().term;
}
const std::vector<LogEntry>& RaftNode::log() const noexcept { return log_; }
const std::vector<LogEntry>& RaftNode::applied_entries() const noexcept { return applied_entries_; }
std::optional<bool> RaftNode::apply_result(LogIndex index) const {
    const auto result = apply_results_.find(index);
    return result == apply_results_.end() ? std::nullopt : std::optional{result->second};
}
std::optional<std::pair<LogIndex, bool>> RaftNode::applied_request_result(const RequestIdentity& identity) const {
    if (!identity.valid()) return std::nullopt;
    const auto result = applied_request_results_.find(request_key(identity));
    return result == applied_request_results_.end() ? std::nullopt : std::optional{result->second};
}
std::optional<LogEntry> RaftNode::request_entry(const RequestIdentity& identity) const {
    if (!identity.valid()) return std::nullopt;
    for (const auto& entry : log_) {
        if (entry.command.request_identity.client_id == identity.client_id &&
            entry.command.request_identity.request_id == identity.request_id) {
            return entry;
        }
    }
    return std::nullopt;
}
void RaftNode::attach_state_machine(StateMachine& state_machine) noexcept {
    state_machine_ = &state_machine;
    apply_committed_entries();
}

void RaftNode::save_state() const { persist_state(); }

RequestVoteRequest RaftNode::start_election() {
    ++current_term_;
    role_ = NodeRole::Candidate;
    voted_for_ = id_;
    leader_id_.reset();
    votes_received_.clear();
    votes_received_.insert(id_);
    reset_election_timer();
    persist_state();

    return RequestVoteRequest{
        .term = current_term_,
        .candidate_id = id_,
        .last_log_index = last_log_index(),
        .last_log_term = last_log_term(),
    };
}

LogEntry RaftNode::append_entry(Command command) {
    if (role_ != NodeRole::Leader) {
        throw std::logic_error("only leader can append log entries");
    }
    LogEntry entry{
        .term = current_term_,
        .index = last_log_index() + 1,
        .command = std::move(command)};
    log_.push_back(entry);
    persist_state();
    return entry;
}

void RaftNode::run_election_round(Transport& transport) {
    send_request_votes(transport, start_election());
}

void RaftNode::send_request_votes(Transport& transport, const RequestVoteRequest& request) {
    for (const auto peer : peers_) {
        try {
            handle_request_vote_response(peer, transport.send_request_vote(peer, request));
        } catch (const TransportError&) {
            // An unavailable peer contributes no vote to this election round.
        }
    }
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

void RaftNode::send_heartbeat(Transport& transport, const AppendEntriesRequest& heartbeat) {
    for (const auto peer : peers_) {
        try {
            const auto response = transport.send_append_entries(peer, heartbeat);
            if (response.term > current_term_) observe_higher_term(response.term);
        } catch (const TransportError&) {
            // A failed heartbeat will be retried during the next heartbeat interval.
        }
    }
}

bool RaftNode::confirm_leadership(Transport& transport) {
    if (role_ != NodeRole::Leader) return false;

    const AppendEntriesRequest probe{
        .term = current_term_,
        .leader_id = id_,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {},
        .leader_commit = commit_index_};
    std::size_t acknowledgements = 1;
    for (const auto peer : peers_) {
        try {
            const auto response = transport.send_append_entries(peer, probe);
            if (response.term > current_term_) {
                observe_higher_term(response.term);
                return false;
            }
            if (response.term == current_term_ && response.success) ++acknowledgements;
        } catch (const TransportError&) {
            // An unavailable peer cannot confirm the current leadership.
        }
    }
    return role_ == NodeRole::Leader && acknowledgements >= majority();
}

void RaftNode::replicate_log(Transport& transport) {
    if (role_ != NodeRole::Leader) return;
    for (const auto peer : peers_) {
        const auto next = next_index_[peer];
        const auto previous = next == 0 ? 0 : next - 1;
        AppendEntriesRequest request{
            .term = current_term_,
            .leader_id = id_,
            .prev_log_index = previous,
            .prev_log_term = previous == 0 ? 0 : log_[previous - 1].term,
            .entries = {},
            .leader_commit = commit_index_};
        if (next <= last_log_index()) {
            request.entries.assign(log_.begin() + static_cast<std::ptrdiff_t>(next - 1), log_.end());
        }
        try {
            const auto response = transport.send_append_entries(peer, request);
            if (response.term > current_term_) {
                observe_higher_term(response.term);
                return;
            }
            if (response.success) {
                match_index_[peer] = request.entries.empty() ? previous : request.entries.back().index;
                next_index_[peer] = match_index_[peer] + 1;
                advance_commit_index();
            } else if (next_index_[peer] > 1) {
                --next_index_[peer];
            }
        } catch (const TransportError&) {
            // The next scheduler tick retries the same entry.
        }
    }
}

RequestVoteResponse RaftNode::handle_request_vote(const RequestVoteRequest& request) {
    if (request.term < current_term_) {
        return RequestVoteResponse{.term = current_term_, .vote_granted = false};
    }

    if (request.term > current_term_) {
        observe_higher_term(request.term);
    }

    const bool candidate_log_is_current = request.last_log_term > last_log_term() ||
        (request.last_log_term == last_log_term() && request.last_log_index >= last_log_index());
    const bool can_vote = candidate_log_is_current &&
        (!voted_for_.has_value() || voted_for_.value() == request.candidate_id);
    if (can_vote) {
        voted_for_ = request.candidate_id;
        reset_election_timer();
        persist_state();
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

    if (request.prev_log_index > last_log_index() ||
        (request.prev_log_index != 0 && log_[request.prev_log_index - 1].term != request.prev_log_term)) {
        return AppendEntriesResponse{.term = current_term_, .success = false};
    }

    std::size_t entry_offset = 0;
    while (entry_offset < request.entries.size()) {
        const auto& incoming = request.entries[entry_offset];
        if (incoming.index == 0 || incoming.index != request.prev_log_index + entry_offset + 1) {
            return AppendEntriesResponse{.term = current_term_, .success = false};
        }
        const auto position = static_cast<std::size_t>(incoming.index - 1);
        if (position > log_.size()) {
            return AppendEntriesResponse{.term = current_term_, .success = false};
        }
        if (position < log_.size() && log_[position].term != incoming.term) {
            log_.resize(position);
            break;
        }
        if (position == log_.size()) break;
        ++entry_offset;
    }
    for (; entry_offset < request.entries.size(); ++entry_offset) {
        log_.push_back(request.entries[entry_offset]);
    }

    if (request.leader_commit > commit_index_) {
        commit_index_ = std::min(request.leader_commit, last_log_index());
        apply_committed_entries();
    }
    persist_state();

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
    next_index_.clear();
    match_index_.clear();
    for (const auto peer : peers_) {
        next_index_[peer] = last_log_index() + 1;
        match_index_[peer] = 0;
    }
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
    persist_state();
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

void RaftNode::persist_state() const {
    if (persistence_ == nullptr) return;
    persistence_->save(PersistentState{
        .current_term = current_term_,
        .voted_for = voted_for_,
        .commit_index = commit_index_,
        .log = log_});
}

void RaftNode::advance_commit_index() {
    if (role_ != NodeRole::Leader) return;
    for (LogIndex candidate = last_log_index(); candidate > commit_index_; --candidate) {
        if (log_[candidate - 1].term != current_term_) continue;
        std::size_t replicated = 1;
        for (const auto peer : peers_) {
            if (match_index_[peer] >= candidate) ++replicated;
        }
        if (replicated >= majority()) {
            commit_index_ = candidate;
            apply_committed_entries();
            persist_state();
            return;
        }
    }
}

void RaftNode::apply_committed_entries() {
    while (last_applied_ < commit_index_) {
        const auto& entry = log_[last_applied_];
        ApplyResult result{};
        const auto identity_key = request_key(entry.command.request_identity);
        const auto previous = identity_key.empty() ? applied_request_results_.end() :
            applied_request_results_.find(identity_key);
        if (previous != applied_request_results_.end()) {
            result.success = previous->second.second;
        } else {
            result = state_machine_ == nullptr ? ApplyResult{} : state_machine_->apply(entry);
            if (!identity_key.empty()) applied_request_results_[identity_key] = {entry.index, result.success};
        }
        apply_results_[entry.index] = result.success;
        applied_entries_.push_back(entry);
        ++last_applied_;
    }
}

std::string RaftNode::request_key(const RequestIdentity& identity) {
    if (!identity.valid()) return {};
    return identity.client_id + '\n' + identity.request_id;
}

} // namespace raftkv
