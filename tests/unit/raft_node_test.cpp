#include "raft/raft_node.hpp"

#include <chrono>

#include <gtest/gtest.h>

using namespace raftkv;

namespace {

class ReplicationTransport final : public Transport {
public:
    explicit ReplicationTransport(bool success) : success_(success) {}

    RequestVoteResponse send_request_vote(NodeId, const RequestVoteRequest&) override {
        return {.term = 1, .vote_granted = true};
    }

    AppendEntriesResponse send_append_entries(NodeId, const AppendEntriesRequest& request) override {
        requests.push_back(request);
        return {.term = 1, .success = success_};
    }

    bool success_;
    std::vector<AppendEntriesRequest> requests;
};

class TermChangingTransport final : public Transport {
public:
    explicit TermChangingTransport(RaftNode& node) : node_(&node) {}

    RequestVoteResponse send_request_vote(NodeId, const RequestVoteRequest& request) override {
        return {.term = request.term, .vote_granted = true};
    }

    AppendEntriesResponse send_append_entries(NodeId, const AppendEntriesRequest& request) override {
        node_->observe_higher_term(request.term + 1);
        return {.term = request.term, .success = true};
    }

private:
    RaftNode* node_;
};

} // namespace

TEST(RaftNode, StartsWithInitialFollowerState) {
    const RaftNode node(1, {2, 3, 4, 5});

    EXPECT_EQ(node.id(), 1U);
    EXPECT_EQ(node.current_term(), 0U);
    EXPECT_EQ(node.role(), NodeRole::Follower);
    EXPECT_FALSE(node.voted_for().has_value());
    EXPECT_FALSE(node.leader_id().has_value());
    EXPECT_EQ(node.commit_index(), 0U);
}

TEST(RaftNode, StartingElectionIncrementsTermAndVotesForSelf) {
    RaftNode node(1, {2, 3});
    const auto request = node.start_election();

    EXPECT_EQ(node.current_term(), 1U);
    EXPECT_EQ(node.role(), NodeRole::Candidate);
    ASSERT_TRUE(node.voted_for().has_value());
    EXPECT_EQ(node.voted_for().value(), 1U);
    EXPECT_EQ(request.term, 1U);
    EXPECT_EQ(request.candidate_id, 1U);
    EXPECT_EQ(node.votes_received(), 1U);
}

TEST(RaftNode, GrantsOneVotePerTerm) {
    RaftNode node(2, {1, 3});

    const auto first = node.handle_request_vote({1, 1, 0, 0});
    const auto second = node.handle_request_vote({1, 3, 0, 0});
    const auto repeat = node.handle_request_vote({1, 1, 0, 0});

    EXPECT_TRUE(first.vote_granted);
    EXPECT_FALSE(second.vote_granted);
    EXPECT_TRUE(repeat.vote_granted);
    ASSERT_TRUE(node.voted_for().has_value());
    EXPECT_EQ(node.voted_for().value(), 1U);
}

TEST(RaftNode, RejectsCandidateWithOlderLog) {
    RaftNode follower(2, {1});
    ASSERT_TRUE(follower.handle_append_entries({
        .term = 1, .leader_id = 3, .prev_log_index = 0, .prev_log_term = 0,
        .entries = {{1, 1, {CommandType::Put, "key", "value"}}}, .leader_commit = 0}).success);

    const auto response = follower.handle_request_vote({.term = 2, .candidate_id = 1,
                                                        .last_log_index = 0, .last_log_term = 0});
    EXPECT_FALSE(response.vote_granted);
}

TEST(RaftNode, AppendsEntriesAndResolvesConflictingSuffix) {
    RaftNode follower(2, {1});
    const auto first = follower.handle_append_entries({
        .term = 1, .leader_id = 1, .prev_log_index = 0, .prev_log_term = 0,
        .entries = {{1, 1, {CommandType::Put, "a", "one"}}}, .leader_commit = 0});
    ASSERT_TRUE(first.success);
    ASSERT_EQ(follower.log().size(), 1U);

    const auto second = follower.handle_append_entries({
        .term = 2, .leader_id = 1, .prev_log_index = 0, .prev_log_term = 0,
        .entries = {{2, 1, {CommandType::Put, "a", "two"}},
                    {2, 2, {CommandType::Put, "b", "value"}}}, .leader_commit = 0});

    ASSERT_TRUE(second.success);
    ASSERT_EQ(follower.log().size(), 2U);
    EXPECT_EQ(follower.log()[0].term, 2U);
    EXPECT_EQ(follower.log()[0].command.value, "two");
    EXPECT_EQ(follower.log()[1].index, 2U);
}

TEST(RaftNode, RejectsAppendEntriesWithMismatchedPreviousLog) {
    RaftNode follower(2, {1});
    const auto response = follower.handle_append_entries({
        .term = 1, .leader_id = 1, .prev_log_index = 1, .prev_log_term = 1,
        .entries = {}, .leader_commit = 0});
    EXPECT_FALSE(response.success);
}

TEST(RaftNode, HeartbeatDoesNotApplyUnmatchedLocalSuffix) {
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    RaftNode follower(2, {1});
    follower.attach_state_machine(state_machine);

    ASSERT_TRUE(follower.handle_append_entries({
        .term = 1,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {{1, 1, {CommandType::Put, "key", "wrong"}}},
        .leader_commit = 0}).success);

    ASSERT_TRUE(follower.handle_append_entries({
        .term = 2,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {},
        .leader_commit = 1}).success);

    EXPECT_EQ(follower.commit_index(), 0U);
    EXPECT_FALSE(storage.contains("key"));
}

TEST(RaftNode, RejectsMalformedBatchWithoutPartialLogChange) {
    RaftNode follower(2, {1});

    const auto response = follower.handle_append_entries({
        .term = 1,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {{1, 1, {CommandType::Put, "a", "one"}},
                    {1, 100, {CommandType::Put, "b", "two"}}},
        .leader_commit = 0});

    EXPECT_FALSE(response.success);
    EXPECT_TRUE(follower.log().empty());
}

TEST(RaftNode, ValidatesEveryBatchBoundaryBeforeChangingLog) {
    const std::vector<LogEntry> invalid_batches[] = {
        {{1, 1, {CommandType::Put, "a", "one"}},
         {1, 1, {CommandType::Put, "b", "duplicate"}}},
        {{1, 1, {CommandType::Put, "a", "one"}},
         {1, 0, {CommandType::Put, "b", "zero-term"}}},
        {{1, 1, {CommandType::Put, "a", "one"}},
         {1, 2, {static_cast<CommandType>(99), "b", "invalid-type"}}},
    };

    for (const auto& entries : invalid_batches) {
        RaftNode follower(2, {1});
        const auto response = follower.handle_append_entries({
            .term = 1,
            .leader_id = 1,
            .prev_log_index = 0,
            .prev_log_term = 0,
            .entries = entries,
            .leader_commit = 0});

        EXPECT_FALSE(response.success);
        EXPECT_TRUE(follower.log().empty());
        EXPECT_EQ(follower.commit_index(), 0U);
        EXPECT_EQ(follower.last_applied(), 0U);
    }
}

TEST(RaftNode, FollowerCommitStopsAtMatchingRpcPrefix) {
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    RaftNode follower(2, {1});
    follower.attach_state_machine(state_machine);

    ASSERT_TRUE(follower.handle_append_entries({
        .term = 1,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {{1, 1, {CommandType::Put, "key", "correct"}},
                    {1, 2, {CommandType::Put, "key", "local-suffix"}}},
        .leader_commit = 0}).success);

    ASSERT_TRUE(follower.handle_append_entries({
        .term = 2,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {{2, 1, {CommandType::Put, "key", "correct"}}},
        .leader_commit = 2}).success);

    EXPECT_EQ(follower.commit_index(), 1U);
    EXPECT_EQ(follower.last_applied(), 1U);
    EXPECT_EQ(storage.get("key"), std::optional<std::string>{"correct"});
}

TEST(RaftNode, ShortAppendEntriesNeverRollBackCommittedPrefix) {
    for (const LogIndex matched_prefix : {0U, 1U}) {
        InMemoryStorage storage;
        KeyValueStateMachine state_machine(storage);
        RaftNode follower(2, {1});
        follower.attach_state_machine(state_machine);
        ASSERT_TRUE(follower.handle_append_entries({
            .term = 1, .leader_id = 1,
            .entries = {{1, 1, {CommandType::Put, "key", "first"}},
                        {1, 2, {CommandType::Put, "key", "committed"}}},
            .leader_commit = 2}).success);

        // A short, delayed RPC confirms less than the already committed prefix.
        ASSERT_TRUE(follower.handle_append_entries({
            .term = 1, .leader_id = 1,
            .prev_log_index = matched_prefix,
            .prev_log_term = matched_prefix == 0 ? 0U : 1U,
            .entries = {}, .leader_commit = 3}).success);
        EXPECT_EQ(follower.commit_index(), 2U);
        EXPECT_EQ(follower.last_applied(), 2U);
        EXPECT_LE(follower.last_applied(), follower.commit_index());
        EXPECT_EQ(storage.get("key"), std::optional<std::string>{"committed"});

        // The short RPC must not weaken the committed-prefix protection.
        EXPECT_FALSE(follower.handle_append_entries({
            .term = 2, .leader_id = 1,
            .entries = {{2, 1, {CommandType::Put, "key", "replacement"}}},
            .leader_commit = 1}).success);
        EXPECT_EQ(follower.log()[0].term, 1U);
        EXPECT_EQ(follower.commit_index(), 2U);
    }
}

TEST(RaftNode, RejectsCommandThatCannotFitInRaftFrame) {
    RaftNode leader(1, {2});
    leader.start_election();
    leader.handle_request_vote_response(2, {.term = 1, .vote_granted = true});
    ASSERT_EQ(leader.role(), NodeRole::Leader);

    std::string oversized(kMaxAppendEntriesPayload, 'x');
    EXPECT_THROW(leader.append_entry({.type = CommandType::Put, .key = "key", .value = oversized}),
                 std::invalid_argument);
    EXPECT_EQ(leader.last_log_index(), 0U);
}

TEST(RaftNode, RejectsTransactionWithTooManyItemsBeforeAppending) {
    RaftNode node(1, {2});
    node.start_election();
    node.handle_request_vote_response(2, {.term = 1, .vote_granted = true});
    ASSERT_EQ(node.role(), NodeRole::Leader);

    Command command{.type = CommandType::TransactionCommit};
    command.transaction_operations.resize(kMaxTransactionItems + 1);
    EXPECT_THROW(node.append_entry(std::move(command)), std::invalid_argument);
    EXPECT_EQ(node.last_log_index(), 0U);
}

TEST(RaftNode, RejectsDifferentCommandForCommittedEntry) {
    RaftNode follower(2, {1});
    ASSERT_TRUE(follower.handle_append_entries({
        .term = 1,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {{1, 1, {CommandType::Put, "key", "committed"}}},
        .leader_commit = 1}).success);

    const auto response = follower.handle_append_entries({
        .term = 2,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {{2, 1, {CommandType::Put, "key", "different"}}},
        .leader_commit = 1});

    EXPECT_FALSE(response.success);
    EXPECT_EQ(follower.log()[0].command.value, "committed");
}

TEST(RaftNode, SameTermAppendStepsDownCandidateBeforeLogCheck) {
    RaftNode candidate(2, {1});
    candidate.start_election();

    const auto response = candidate.handle_append_entries({
        .term = 1,
        .leader_id = 1,
        .prev_log_index = 10,
        .prev_log_term = 1,
        .entries = {},
        .leader_commit = 0});

    EXPECT_FALSE(response.success);
    EXPECT_EQ(candidate.role(), NodeRole::Follower);
    ASSERT_TRUE(candidate.leader_id().has_value());
    EXPECT_EQ(candidate.leader_id().value(), 1U);
}

TEST(RaftNode, CurrentTermBarrierCommitsPendingPreviousTermEntry) {
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    RaftNode leader(2, {1});
    leader.attach_state_machine(state_machine);

    ASSERT_TRUE(leader.handle_append_entries({
        .term = 1,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {{1, 1, {CommandType::Put, "key", "value"}}},
        .leader_commit = 0}).success);
    leader.start_election();
    leader.handle_request_vote_response(1, {.term = 2, .vote_granted = true});
    ASSERT_EQ(leader.role(), NodeRole::Leader);

    ReplicationTransport transport(true);
    ASSERT_TRUE(leader.establish_current_term_barrier(transport));
    EXPECT_EQ(leader.log().back().command.type, CommandType::Noop);
    EXPECT_EQ(leader.commit_index(), 2U);
    EXPECT_EQ(leader.last_applied(), 2U);
    EXPECT_EQ(storage.get("key"), std::optional<std::string>{"value"});
}

TEST(RaftNode, IgnoresSuccessfulAppendResponseAfterTermChange) {
    RaftNode leader(1, {2, 3});
    leader.start_election();
    leader.handle_request_vote_response(2, {1, true});
    ASSERT_EQ(leader.role(), NodeRole::Leader);
    leader.append_entry({CommandType::Put, "key", "value"});

    TermChangingTransport transport(leader);
    leader.replicate_log(transport);

    EXPECT_EQ(leader.current_term(), 2U);
    EXPECT_EQ(leader.role(), NodeRole::Follower);
    EXPECT_EQ(leader.commit_index(), 0U);
}

TEST(RaftNode, CommitsEntryAfterMajorityReplication) {
    RaftNode leader(1, {2, 3});
    leader.start_election();
    leader.handle_request_vote_response(2, {1, true});
    ASSERT_EQ(leader.role(), NodeRole::Leader);
    leader.append_entry({.type = CommandType::Put, .key = "key", .value = "value"});

    ReplicationTransport transport(true);
    leader.replicate_log(transport);

    EXPECT_EQ(transport.requests.size(), 2U);
    EXPECT_EQ(leader.commit_index(), 1U);
    EXPECT_EQ(leader.last_applied(), 1U);
    ASSERT_EQ(leader.applied_entries().size(), 1U);
    EXPECT_EQ(leader.applied_entries()[0].command.key, "key");
}

TEST(RaftNode, DoesNotCommitEntryWithoutQuorum) {
    RaftNode leader(1, {2, 3});
    leader.start_election();
    leader.handle_request_vote_response(2, {1, true});
    ASSERT_EQ(leader.role(), NodeRole::Leader);
    leader.append_entry({.type = CommandType::Put, .key = "key", .value = "value"});

    ReplicationTransport transport(false);
    leader.replicate_log(transport);

    EXPECT_EQ(leader.commit_index(), 0U);
    EXPECT_EQ(leader.last_applied(), 0U);
    EXPECT_TRUE(leader.applied_entries().empty());
}

TEST(RaftNode, FollowerAppliesLeaderCommitIndex) {
    RaftNode follower(2, {1});
    const auto response = follower.handle_append_entries({
        .term = 1,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {{1, 1, {CommandType::Put, "key", "value"}}},
        .leader_commit = 1});

    ASSERT_TRUE(response.success);
    EXPECT_EQ(follower.commit_index(), 1U);
    EXPECT_EQ(follower.last_applied(), 1U);
    ASSERT_EQ(follower.applied_entries().size(), 1U);
    EXPECT_EQ(follower.applied_entries()[0].command.value, "value");
}

TEST(RaftNode, BoundsDiagnosticAppliedHistoryWithoutDroppingRaftLog) {
    RaftNode follower(2, {1});
    std::vector<LogEntry> entries;
    entries.reserve(kMaxAppliedHistoryEntries + 1);
    for (LogIndex index = 1; index <= kMaxAppliedHistoryEntries + 1; ++index) {
        entries.push_back({.term = 1, .index = index,
                           .command = {.type = CommandType::Noop}});
    }

    const auto response = follower.handle_append_entries({
        .term = 1,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = std::move(entries),
        .leader_commit = kMaxAppliedHistoryEntries + 1});

    ASSERT_TRUE(response.success);
    EXPECT_EQ(follower.last_log_index(), kMaxAppliedHistoryEntries + 1);
    EXPECT_EQ(follower.last_applied(), kMaxAppliedHistoryEntries + 1);
    EXPECT_EQ(follower.applied_entries().size(), kMaxAppliedHistoryEntries);
}

TEST(RaftNode, AppliesCommittedEntryToAttachedStateMachine) {
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    RaftNode follower(2, {1});
    follower.attach_state_machine(state_machine);

    const auto response = follower.handle_append_entries({
        .term = 1,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {{1, 1, {CommandType::Put, "key", "value"}}},
        .leader_commit = 1});

    ASSERT_TRUE(response.success);
    ASSERT_TRUE(storage.get("key").has_value());
    EXPECT_EQ(storage.get("key").value(), "value");
}

TEST(RaftNode, DoesNotApplyUncommittedEntryToStateMachine) {
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    RaftNode leader(1, {2});
    leader.attach_state_machine(state_machine);
    leader.start_election();
    leader.handle_request_vote_response(2, {1, true});
    ASSERT_EQ(leader.role(), NodeRole::Leader);

    leader.append_entry({CommandType::Put, "key", "value"});

    EXPECT_FALSE(storage.contains("key"));
    EXPECT_EQ(leader.commit_index(), 0U);
}

TEST(RaftNode, ReconcilesConflictingPersistedSuffixFromLeader) {
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    RaftNode follower(2, {1});
    follower.attach_state_machine(state_machine);

    ASSERT_TRUE(follower.handle_append_entries({
        .term = 1,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {
            {1, 1, {CommandType::Put, "key", "old"}},
            {1, 2, {CommandType::Put, "key", "stale"}},
        },
        .leader_commit = 1}).success);
    EXPECT_EQ(follower.last_log_index(), 2U);
    EXPECT_EQ(follower.commit_index(), 1U);
    EXPECT_EQ(storage.get("key").value(), "old");

    const auto response = follower.handle_append_entries({
        .term = 2,
        .leader_id = 1,
        .prev_log_index = 1,
        .prev_log_term = 1,
        .entries = {{2, 2, {CommandType::Put, "key", "new"}}},
        .leader_commit = 2});

    ASSERT_TRUE(response.success);
    EXPECT_EQ(follower.last_log_index(), 2U);
    EXPECT_EQ(follower.log()[1].term, 2U);
    EXPECT_EQ(follower.log()[1].command.value, "new");
    EXPECT_EQ(follower.commit_index(), 2U);
    EXPECT_EQ(storage.get("key").value(), "new");
}

TEST(RaftNode, CandidateBecomesLeaderAfterMajorityVotes) {
    RaftNode candidate(1, {2, 3, 4, 5});
    candidate.start_election();

    candidate.handle_request_vote_response(2, {1, true});
    EXPECT_EQ(candidate.role(), NodeRole::Candidate);
    candidate.handle_request_vote_response(3, {1, true});

    EXPECT_EQ(candidate.role(), NodeRole::Leader);
    EXPECT_EQ(candidate.votes_received(), 3U);
    EXPECT_EQ(candidate.majority(), 3U);
    ASSERT_TRUE(candidate.leader_id().has_value());
    EXPECT_EQ(candidate.leader_id().value(), 1U);
}

TEST(RaftNode, IgnoresVoteResponseFromAnotherTerm) {
    RaftNode candidate(1, {2, 3});
    candidate.start_election();

    candidate.handle_request_vote_response(2, {2, true});

    EXPECT_EQ(candidate.current_term(), 2U);
    EXPECT_EQ(candidate.role(), NodeRole::Follower);
    EXPECT_EQ(candidate.votes_received(), 0U);
}

TEST(RaftNode, HigherTermForcesFollower) {
    RaftNode node(1, {2, 3});
    node.start_election();
    node.become_leader();
    node.observe_higher_term(5);

    EXPECT_EQ(node.current_term(), 5U);
    EXPECT_EQ(node.role(), NodeRole::Follower);
    EXPECT_FALSE(node.voted_for().has_value());
}

TEST(RaftNode, LeaderAnnouncementMakesNodeFollower) {
    using namespace std::chrono_literals;
    RaftNode node(2, {1, 3}, 100ms, 100ms);
    node.start_election();

    node.observe_leader(2, 1);

    EXPECT_EQ(node.current_term(), 2U);
    EXPECT_EQ(node.role(), NodeRole::Follower);
    ASSERT_TRUE(node.leader_id().has_value());
    EXPECT_EQ(node.leader_id().value(), 1U);
    EXPECT_EQ(node.election_elapsed(), 0ms);
}

TEST(RaftNode, StaleLeaderAnnouncementIsIgnored) {
    RaftNode node(2, {1, 3});
    node.observe_leader(3, 1);

    node.observe_leader(2, 3);

    ASSERT_TRUE(node.leader_id().has_value());
    EXPECT_EQ(node.leader_id().value(), 1U);
    EXPECT_EQ(node.current_term(), 3U);
}

TEST(RaftNode, ElectionTimerStartsNewElectionAfterTimeout) {
    using namespace std::chrono_literals;
    RaftNode node(1, {2, 3}, 100ms, 100ms);

    EXPECT_FALSE(node.tick(99ms).has_value());
    const auto request = node.tick(1ms);

    ASSERT_TRUE(request.has_value());
    EXPECT_EQ(request->term, 1U);
    EXPECT_EQ(node.role(), NodeRole::Candidate);
    EXPECT_EQ(node.election_elapsed(), 0ms);
}

TEST(RaftNode, ElectionTimeoutIsRandomizedWithinConfiguredRange) {
    using namespace std::chrono_literals;
    RaftNode node(1, {2, 3}, 100ms, 200ms);

    EXPECT_GE(node.election_timeout(), 100ms);
    EXPECT_LE(node.election_timeout(), 200ms);
}

TEST(RaftNode, LeaderDoesNotStartElectionWhenTimerExpires) {
    using namespace std::chrono_literals;
    RaftNode node(1, {2, 3}, 100ms, 100ms);
    node.start_election();
    node.handle_request_vote_response(2, {1, true});

    EXPECT_EQ(node.role(), NodeRole::Leader);
    EXPECT_FALSE(node.tick(1s).has_value());
    EXPECT_EQ(node.current_term(), 1U);
}

TEST(RaftNode, GrantedVoteResetsElectionTimer) {
    using namespace std::chrono_literals;
    RaftNode node(2, {1, 3}, 100ms, 100ms);

    EXPECT_FALSE(node.tick(60ms).has_value());
    const auto response = node.handle_request_vote({1, 1, 0, 0});

    EXPECT_TRUE(response.vote_granted);
    EXPECT_EQ(node.election_elapsed(), 0ms);
}

TEST(RaftNode, ElectionTimerGenerationTracksValidResets) {
    RaftNode follower(2, {1, 3});
    const auto before = follower.election_timer_generation();
    const auto response = follower.handle_append_entries({
        .term = 1, .leader_id = 1, .prev_log_index = 0,
        .prev_log_term = 0, .entries = {}, .leader_commit = 0});
    EXPECT_TRUE(response.success);
    EXPECT_GT(follower.election_timer_generation(), before);
    const auto after = follower.election_timer_generation();
    follower.handle_append_entries({
        .term = 0, .leader_id = 1, .prev_log_index = 0,
        .prev_log_term = 0, .entries = {}, .leader_commit = 0});
    EXPECT_EQ(follower.election_timer_generation(), after);
}

TEST(RaftNode, LeaderSendsHeartbeatAfterHeartbeatInterval) {
    using namespace std::chrono_literals;
    RaftNode node(1, {2, 3}, 100ms, 100ms, 50ms);
    node.start_election();
    node.handle_request_vote_response(2, {1, true});

    EXPECT_FALSE(node.tick_heartbeat(49ms).has_value());
    const auto heartbeat = node.tick_heartbeat(1ms);

    ASSERT_TRUE(heartbeat.has_value());
    EXPECT_EQ(heartbeat->term, 1U);
    EXPECT_EQ(heartbeat->leader_id, 1U);
    EXPECT_TRUE(heartbeat->entries.empty());
    EXPECT_EQ(node.heartbeat_elapsed(), 0ms);
}

TEST(RaftNode, FollowerAcceptsCurrentHeartbeatAndResetsElectionTimer) {
    using namespace std::chrono_literals;
    RaftNode follower(2, {1, 3}, 100ms, 100ms);
    follower.tick(60ms);

    const auto response = follower.handle_append_entries({
        .term = 1,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {},
        .leader_commit = 0,
    });

    EXPECT_TRUE(response.success);
    EXPECT_EQ(response.term, 1U);
    EXPECT_EQ(follower.role(), NodeRole::Follower);
    ASSERT_TRUE(follower.leader_id().has_value());
    EXPECT_EQ(follower.leader_id().value(), 1U);
    EXPECT_EQ(follower.election_elapsed(), 0ms);
}

TEST(RaftNode, StaleHeartbeatIsRejected) {
    RaftNode follower(2, {1, 3});
    follower.observe_higher_term(3);

    const auto response = follower.handle_append_entries({
        .term = 2,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {},
        .leader_commit = 0,
    });

    EXPECT_FALSE(response.success);
    EXPECT_EQ(response.term, 3U);
}

TEST(RaftNode, HeartbeatWithHigherTermMakesCandidateFollower) {
    RaftNode node(2, {1, 3});
    node.start_election();

    const auto response = node.handle_append_entries({
        .term = 2,
        .leader_id = 1,
        .prev_log_index = 0,
        .prev_log_term = 0,
        .entries = {},
        .leader_commit = 0,
    });

    EXPECT_TRUE(response.success);
    EXPECT_EQ(node.current_term(), 2U);
    EXPECT_EQ(node.role(), NodeRole::Follower);
    ASSERT_TRUE(node.leader_id().has_value());
    EXPECT_EQ(node.leader_id().value(), 1U);
}
