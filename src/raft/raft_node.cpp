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
bool RaftNode::failed() const noexcept { return failed_; }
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

bool RaftNode::request_matches(const RequestIdentity& identity, const Command& command) const {
    const auto entry = request_entry(identity);
    if (!entry.has_value()) return true;
    const auto& stored = entry->command;
    if (stored.type != command.type || stored.key != command.key || stored.value != command.value ||
        stored.expected_value != command.expected_value || stored.expected_present != command.expected_present ||
            stored.transaction_operations.size() != command.transaction_operations.size() ||
            stored.transaction_read_set.size() != command.transaction_read_set.size()) return false;
    for (std::size_t index = 0; index < stored.transaction_operations.size(); ++index) {
        const auto& left = stored.transaction_operations[index];
        const auto& right = command.transaction_operations[index];
        if (left.type != right.type || left.key != right.key || left.value != right.value ||
             left.expected_value != right.expected_value || left.expected_present != right.expected_present) return false;
    }
    for (std::size_t index = 0; index < stored.transaction_read_set.size(); ++index) {
        if (stored.transaction_read_set[index].key != command.transaction_read_set[index].key ||
            stored.transaction_read_set[index].expected_value != command.transaction_read_set[index].expected_value ||
            stored.transaction_read_set[index].expected_present != command.transaction_read_set[index].expected_present) return false;
    }
        return true;
    }
void RaftNode::attach_state_machine(StateMachine& state_machine) {
    state_machine_ = &state_machine;
    apply_committed_entries();
}

void RaftNode::save_state() { persist_state(); }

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
    if (failed_ || role_ != NodeRole::Leader) {
        throw std::logic_error("only leader can append log entries");
    }
    if (command.transaction_operations.size() > kMaxTransactionItems ||
        command.transaction_read_set.size() > kMaxTransactionItems) {
        throw std::invalid_argument("transaction contains too many items");
    }
    const auto command_size = command_wire_size(command);
    if (!command_size.has_value() ||
        command_size.value() + sizeof(Term) + sizeof(LogIndex) > kMaxAppendEntriesPayload) {
        throw std::invalid_argument("Raft command exceeds transport payload limit");
    }
    LogEntry entry{
        .term = current_term_,
        .index = last_log_index() + 1,
        .command = std::move(command)};
    log_.push_back(entry);
    try {
        persist_state();
    } catch (...) {
        log_.pop_back();
        failed_ = true;
        role_ = NodeRole::Follower;
        throw;
    }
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
    if (failed_ || elapsed <= std::chrono::milliseconds::zero() || role_ == NodeRole::Leader) {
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
    if (failed_ || elapsed <= std::chrono::milliseconds::zero() || role_ != NodeRole::Leader) {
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
            if (role_ != NodeRole::Leader || current_term_ != heartbeat.term) return;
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
    const auto probe_term = current_term_;
    std::size_t acknowledgements = 1;
    for (const auto peer : peers_) {
        try {
            const auto response = transport.send_append_entries(peer, probe);
            if (response.term > current_term_) {
                observe_higher_term(response.term);
                return false;
            }
            if (role_ != NodeRole::Leader || current_term_ != probe_term) return false;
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
        for (std::size_t batch = 0; batch <= log_.size() && role_ == NodeRole::Leader; ++batch) {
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
                constexpr std::size_t max_entries_per_batch = 256;
                const auto begin = log_.begin() + static_cast<std::ptrdiff_t>(next - 1);
                std::size_t batch_size = 0;
                for (auto iterator = begin; iterator != log_.end() &&
                     request.entries.size() < max_entries_per_batch; ++iterator) {
                    const std::vector<LogEntry> candidate{*iterator};
                    const auto candidate_size = append_entries_payload_size(candidate);
                    const auto next_size = candidate_size.has_value() ?
                        batch_size + candidate_size.value() -
                            (sizeof(std::uint8_t) + sizeof(Term) + sizeof(NodeId) +
                             sizeof(LogIndex) + sizeof(Term) + sizeof(std::uint32_t) + sizeof(LogIndex)) :
                        kMaxAppendEntriesPayload + 1;
                    if (!candidate_size.has_value() || next_size > kMaxAppendEntriesPayload) break;
                    request.entries.push_back(*iterator);
                    batch_size = next_size;
                }
            }
            try {
                const auto response = transport.send_append_entries(peer, request);
                if (response.term > current_term_) {
                    observe_higher_term(response.term);
                    return;
                }
                if (role_ != NodeRole::Leader || current_term_ != request.term) return;
                if (response.success) {
                    match_index_[peer] = request.entries.empty() ? previous : request.entries.back().index;
                    next_index_[peer] = match_index_[peer] + 1;
                    advance_commit_index();
                    if (next_index_[peer] > last_log_index()) break;
                } else if (next_index_[peer] > 1) {
                    --next_index_[peer];
                } else {
                    break;
                }
            } catch (const TransportError&) {
                break;
            }
        }
    }
}

RequestVoteResponse RaftNode::handle_request_vote(const RequestVoteRequest& request) {
    if (failed_) return {.term = current_term_, .vote_granted = false};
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
    if (failed_) return {.term = current_term_, .success = false};
    if (request.term < current_term_) {
        return AppendEntriesResponse{.term = current_term_, .success = false};
    }

    if (request.term > current_term_) {
        observe_higher_term(request.term);
    }

    // A current-term leader contact is valid even when the log does not match.
    // Role and election timer handling must not depend on log reconciliation.
    role_ = NodeRole::Follower;
    leader_id_ = request.leader_id;
    reset_election_timer();

    if (request.prev_log_index > last_log_index() ||
        (request.prev_log_index != 0 && log_[request.prev_log_index - 1].term != request.prev_log_term)) {
        return AppendEntriesResponse{.term = current_term_, .success = false};
    }

    const auto valid_command_type = [](CommandType type) {
        switch (type) {
        case CommandType::Put:
        case CommandType::Delete:
        case CommandType::CompareAndSet:
        case CommandType::TransactionCommit:
        case CommandType::Noop:
            return true;
        }
        return false;
    };
    const auto same_identity = [](const RequestIdentity& left, const RequestIdentity& right) {
        return left.client_id == right.client_id && left.request_id == right.request_id;
    };
    const auto same_command = [&same_identity](const Command& left, const Command& right) {
        if (left.type != right.type || left.key != right.key || left.value != right.value ||
            left.expected_value != right.expected_value || left.expected_present != right.expected_present ||
            !same_identity(left.request_identity, right.request_identity) ||
             left.transaction_operations.size() != right.transaction_operations.size() ||
             left.transaction_read_set.size() != right.transaction_read_set.size()) {
            return false;
        }
        for (std::size_t index = 0; index < left.transaction_operations.size(); ++index) {
            const auto& lhs = left.transaction_operations[index];
            const auto& rhs = right.transaction_operations[index];
         if (lhs.type != rhs.type || lhs.key != rhs.key || lhs.value != rhs.value ||
             lhs.expected_value != rhs.expected_value || lhs.expected_present != rhs.expected_present) {
                return false;
            }
        }
        for (std::size_t index = 0; index < left.transaction_read_set.size(); ++index) {
            const auto& lhs = left.transaction_read_set[index];
            const auto& rhs = right.transaction_read_set[index];
            if (lhs.key != rhs.key || lhs.expected_value != rhs.expected_value ||
                lhs.expected_present != rhs.expected_present) return false;
        }
        return true;
    };

    // Validate the complete batch before changing the local log. This keeps a
    // malformed suffix from partially modifying the follower.
    for (std::size_t entry_offset = 0; entry_offset < request.entries.size(); ++entry_offset) {
        const auto& incoming = request.entries[entry_offset];
        if (incoming.index == 0 || incoming.term == 0 || incoming.term > request.term ||
            incoming.index != request.prev_log_index + entry_offset + 1 ||
            !valid_command_type(incoming.command.type)) {
            return AppendEntriesResponse{.term = current_term_, .success = false};
        }
        const auto position = static_cast<std::size_t>(incoming.index - 1);
        if (position < log_.size() && position < commit_index_ &&
            (log_[position].term != incoming.term ||
             !same_command(log_[position].command, incoming.command))) {
            // A committed prefix is immutable. A leader with an inconsistent
            // committed prefix must not make this node diverge further.
            return AppendEntriesResponse{.term = current_term_, .success = false};
        }
    }

    std::size_t entry_offset = 0;
    while (entry_offset < request.entries.size()) {
        const auto position = static_cast<std::size_t>(request.entries[entry_offset].index - 1);
        if (position == log_.size()) break;
        if (log_[position].term != request.entries[entry_offset].term) {
            log_.resize(position);
            break;
        }
        ++entry_offset;
    }
    for (; entry_offset < request.entries.size(); ++entry_offset) {
        log_.push_back(request.entries[entry_offset]);
    }

    const auto matched_index = request.prev_log_index + request.entries.size();
    const auto confirmed_commit = std::min(request.leader_commit, matched_index);
    // A short or delayed RPC cannot revoke an already committed prefix.
    if (confirmed_commit > commit_index_) {
        commit_index_ = confirmed_commit;
        apply_committed_entries();
    }
    persist_state();

    return AppendEntriesResponse{.term = current_term_, .success = true};
}

bool RaftNode::establish_current_term_barrier(Transport& transport) {
    if (failed_ || role_ != NodeRole::Leader) return false;

    bool has_current_term_entry = false;
    for (const auto& entry : log_) {
        if (entry.term == current_term_) {
            has_current_term_entry = true;
            if (entry.index <= commit_index_ && last_applied_ >= commit_index_) return true;
        }
    }

    if (!has_current_term_entry && !log_.empty()) {
        append_entry(Command{.type = CommandType::Noop, .key = {}, .value = {},
                             .expected_value = {}, .transaction_operations = {},
                             .request_identity = {}});
    }
    // A follower may need several rounds to walk nextIndex back to the
    // matching prefix before accepting the barrier entry.
    for (std::size_t attempt = 0; attempt <= log_.size() && role_ == NodeRole::Leader; ++attempt) {
        replicate_log(transport);
    }

    bool has_committed_current_term_entry = false;
    for (const auto& entry : log_) {
        if (entry.term == current_term_ && entry.index <= commit_index_) {
            has_committed_current_term_entry = true;
            break;
        }
    }
    return role_ == NodeRole::Leader && has_committed_current_term_entry &&
        last_applied_ >= commit_index_;
}

bool RaftNode::establish_read_barrier(Transport& transport) {
    if (failed_ || role_ != NodeRole::Leader) return false;
    bool has_current_term_entry = false;
    for (const auto& entry : log_) {
        if (entry.term == current_term_) {
            has_current_term_entry = true;
            break;
        }
    }
    if (!has_current_term_entry && log_.empty()) {
        return confirm_leadership(transport);
    }
    if (!has_current_term_entry) {
        append_entry(Command{.type = CommandType::Noop, .key = {}, .value = {},
                             .expected_value = {}, .transaction_operations = {},
                             .request_identity = {}});
    }
    return establish_current_term_barrier(transport);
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
const std::vector<NodeId>& RaftNode::peers() const noexcept { return peers_; }

std::optional<AppendEntriesRequest> RaftNode::replication_request(NodeId peer) const {
    if (role_ != NodeRole::Leader) return std::nullopt;
    const auto found = next_index_.find(peer);
    if (found == next_index_.end()) return std::nullopt;
    const auto next = found->second;
    const auto previous = next == 0 ? 0 : next - 1;
    AppendEntriesRequest request{
        .term = current_term_, .leader_id = id_, .prev_log_index = previous,
        .prev_log_term = previous == 0 ? 0 : log_[previous - 1].term,
        .entries = {}, .leader_commit = commit_index_};
    if (next <= last_log_index()) {
        constexpr std::size_t max_entries_per_batch = 256;
        const auto begin = log_.begin() + static_cast<std::ptrdiff_t>(next - 1);
        std::size_t batch_size = 0;
        for (auto iterator = begin; iterator != log_.end() &&
             request.entries.size() < max_entries_per_batch; ++iterator) {
            const std::vector<LogEntry> candidate{*iterator};
            const auto candidate_size = append_entries_payload_size(candidate);
            const auto next_size = candidate_size.has_value() ?
                batch_size + candidate_size.value() -
                    (sizeof(std::uint8_t) + sizeof(Term) + sizeof(NodeId) +
                     sizeof(LogIndex) + sizeof(Term) + sizeof(std::uint32_t) + sizeof(LogIndex)) :
                kMaxAppendEntriesPayload + 1;
            if (!candidate_size.has_value() || next_size > kMaxAppendEntriesPayload) break;
            request.entries.push_back(*iterator);
            batch_size = next_size;
        }
    }
    return request;
}

void RaftNode::handle_replication_response(NodeId peer, const AppendEntriesRequest& request,
                                           const AppendEntriesResponse& response) {
    if (role_ != NodeRole::Leader || current_term_ != request.term) return;
    if (response.term > current_term_) {
        observe_higher_term(response.term);
        return;
    }
    if (response.success) {
        match_index_[peer] = request.entries.empty() ? request.prev_log_index : request.entries.back().index;
        next_index_[peer] = match_index_[peer] + 1;
        advance_commit_index();
    } else if (next_index_[peer] > 1) {
        --next_index_[peer];
    }
}

std::chrono::milliseconds RaftNode::election_timeout() const noexcept {
    return election_timeout_;
}

std::chrono::milliseconds RaftNode::election_elapsed() const noexcept {
    return election_elapsed_;
}

std::uint64_t RaftNode::election_timer_generation() const noexcept {
    return election_timer_generation_;
}

std::chrono::milliseconds RaftNode::heartbeat_elapsed() const noexcept {
    return heartbeat_elapsed_;
}

void RaftNode::reset_election_timer() {
    ++election_timer_generation_;
    std::uniform_int_distribution<std::int64_t> distribution(
        election_timeout_min_.count(), election_timeout_max_.count());
    election_timeout_ = std::chrono::milliseconds{distribution(random_engine_)};
    election_elapsed_ = std::chrono::milliseconds::zero();
}

void RaftNode::reset_heartbeat_timer() {
    heartbeat_elapsed_ = std::chrono::milliseconds::zero();
}

void RaftNode::persist_state() {
    if (persistence_ == nullptr) return;
    if (failed_) throw PersistenceError("RaftNode is stopped after persistence failure");
    try {
        persistence_->save(PersistentState{
            .current_term = current_term_,
            .voted_for = voted_for_,
            .commit_index = commit_index_,
            .log = log_});
    } catch (...) {
        failed_ = true;
        role_ = NodeRole::Follower;
        leader_id_.reset();
        throw;
    }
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

    if (applied_entries_.size() > kMaxAppliedHistoryEntries) {
        const auto excess = applied_entries_.size() - kMaxAppliedHistoryEntries;
        applied_entries_.erase(applied_entries_.begin(), applied_entries_.begin() +
                               static_cast<std::ptrdiff_t>(excess));
    }
}

std::string RaftNode::request_key(const RequestIdentity& identity) {
    if (!identity.valid()) return {};
    return std::to_string(identity.client_id.size()) + ":" + identity.client_id + identity.request_id;
}

} // namespace raftkv
