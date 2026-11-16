#include "raft/raft_node.hpp"

#include <chrono>

#include <gtest/gtest.h>

using namespace raftkv;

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
