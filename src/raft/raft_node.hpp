#pragma once

#include "common/types.hpp"
#include "network/transport.hpp"
#include "raft/persistence.hpp"
#include "storage/state_machine.hpp"

#include <chrono>
#include <cstdint>
#include <random>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <unordered_map>
#include <vector>

namespace raftkv {

class RaftNode {
public:
    RaftNode(
        NodeId id,
        std::vector<NodeId> peers,
        std::chrono::milliseconds election_timeout_min = std::chrono::milliseconds{150},
        std::chrono::milliseconds election_timeout_max = std::chrono::milliseconds{300},
        std::chrono::milliseconds heartbeat_interval = std::chrono::milliseconds{50},
        RaftPersistence* persistence = nullptr);

    NodeId id() const noexcept;
    Term current_term() const noexcept;
    NodeRole role() const noexcept;
    std::optional<NodeId> voted_for() const noexcept;
    std::optional<NodeId> leader_id() const noexcept;
    LogIndex commit_index() const noexcept;
    LogIndex last_applied() const noexcept;
    LogIndex last_log_index() const noexcept;
    Term last_log_term() const noexcept;
    const std::vector<LogEntry>& log() const noexcept;
    const std::vector<LogEntry>& applied_entries() const noexcept;
    std::optional<bool> apply_result(LogIndex index) const;
    std::optional<std::pair<LogIndex, bool>> applied_request_result(const RequestIdentity& identity) const;
    std::optional<LogEntry> request_entry(const RequestIdentity& identity) const;
    bool request_matches(const RequestIdentity& identity, const Command& command) const;
    bool failed() const noexcept;
    void attach_state_machine(StateMachine& state_machine);
    void save_state();

    RequestVoteRequest start_election();
    LogEntry append_entry(Command command);
    void run_election_round(Transport& transport);
    void send_request_votes(Transport& transport, const RequestVoteRequest& request);
    std::optional<RequestVoteRequest> tick(std::chrono::milliseconds elapsed);
    std::optional<AppendEntriesRequest> tick_heartbeat(std::chrono::milliseconds elapsed);
    void send_heartbeat(Transport& transport, const AppendEntriesRequest& heartbeat);
    bool confirm_leadership(Transport& transport);
    bool establish_current_term_barrier(Transport& transport);
    bool establish_read_barrier(Transport& transport);
    void replicate_log(Transport& transport);
    RequestVoteResponse handle_request_vote(const RequestVoteRequest& request);
    AppendEntriesResponse handle_append_entries(const AppendEntriesRequest& request);
    void handle_request_vote_response(NodeId voter, const RequestVoteResponse& response);
    void become_leader();
    void observe_leader(Term term, NodeId leader_id);
    void observe_higher_term(Term term);

    std::size_t votes_received() const noexcept;
    std::size_t majority() const noexcept;
    const std::vector<NodeId>& peers() const noexcept;
    std::optional<AppendEntriesRequest> replication_request(NodeId peer) const;
    void handle_replication_response(NodeId peer, const AppendEntriesRequest& request,
                                     const AppendEntriesResponse& response);
    std::chrono::milliseconds election_timeout() const noexcept;
    std::chrono::milliseconds election_elapsed() const noexcept;
    std::uint64_t election_timer_generation() const noexcept;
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
    std::vector<LogEntry> log_;
    std::vector<LogEntry> applied_entries_;
    std::unordered_map<LogIndex, bool> apply_results_;
    std::unordered_map<std::string, std::pair<LogIndex, bool>> applied_request_results_;
    StateMachine* state_machine_{nullptr};
    LogIndex last_applied_{0};
    std::unordered_map<NodeId, LogIndex> next_index_;
    std::unordered_map<NodeId, LogIndex> match_index_;
    std::chrono::milliseconds election_timeout_min_;
    std::chrono::milliseconds election_timeout_max_;
    std::chrono::milliseconds election_timeout_{0};
    std::chrono::milliseconds election_elapsed_{0};
    std::uint64_t election_timer_generation_{0};
    std::chrono::milliseconds heartbeat_interval_;
    std::chrono::milliseconds heartbeat_elapsed_{0};
    RaftPersistence* persistence_{nullptr};
    std::mt19937 random_engine_;
    mutable bool failed_{false};

    void reset_election_timer();
    void reset_heartbeat_timer();
    void advance_commit_index();
    void apply_committed_entries();
    void persist_state();
    static std::string request_key(const RequestIdentity& identity);
};

} // namespace raftkv
