#include "raft/raft_node.hpp"

#include <array>
#include <chrono>

#include <gtest/gtest.h>

using namespace raftkv;

TEST(LeaderElectionCluster, FiveNodeClusterElectsCandidateWithThreeVotes) {
    std::array<RaftNode, 5> nodes{
        RaftNode{1, {2, 3, 4, 5}},
        RaftNode{2, {1, 3, 4, 5}},
        RaftNode{3, {1, 2, 4, 5}},
        RaftNode{4, {1, 2, 3, 5}},
        RaftNode{5, {1, 2, 3, 4}},
    };

    const auto request = nodes[0].start_election();
    for (std::size_t index = 1; index < nodes.size(); ++index) {
        const auto response = nodes[index].handle_request_vote(request);
        nodes[0].handle_request_vote_response(nodes[index].id(), response);
    }

    EXPECT_EQ(nodes[0].role(), NodeRole::Leader);
    EXPECT_EQ(nodes[0].current_term(), 1U);
    EXPECT_EQ(nodes[0].votes_received(), 3U);
    EXPECT_EQ(nodes[0].majority(), 3U);
}

TEST(LeaderElectionCluster, CandidateCannotBecomeLeaderWithoutMajority) {
    RaftNode candidate(1, {2, 3, 4, 5});
    candidate.start_election();

    candidate.handle_request_vote_response(2, {1, true});

    EXPECT_EQ(candidate.role(), NodeRole::Candidate);
    EXPECT_EQ(candidate.votes_received(), 2U);
}

TEST(LeaderElectionCluster, TimedOutCandidateStartsAnotherElectionRound) {
    using namespace std::chrono_literals;
    RaftNode candidate(1, {2, 3, 4, 5}, 100ms, 100ms);

    const auto first_request = candidate.tick(100ms);
    ASSERT_TRUE(first_request.has_value());
    EXPECT_EQ(first_request->term, 1U);

    const auto second_request = candidate.tick(100ms);
    ASSERT_TRUE(second_request.has_value());
    EXPECT_EQ(second_request->term, 2U);
    EXPECT_EQ(candidate.role(), NodeRole::Candidate);
    EXPECT_EQ(candidate.votes_received(), 1U);
}

TEST(LeaderElectionCluster, OnlyOneCandidateCanWinTheSameTerm) {
    std::array<RaftNode, 5> nodes{
        RaftNode{1, {2, 3, 4, 5}, std::chrono::milliseconds{100}, std::chrono::milliseconds{100}},
        RaftNode{2, {1, 3, 4, 5}, std::chrono::milliseconds{100}, std::chrono::milliseconds{100}},
        RaftNode{3, {1, 2, 4, 5}, std::chrono::milliseconds{100}, std::chrono::milliseconds{100}},
        RaftNode{4, {1, 2, 3, 5}, std::chrono::milliseconds{100}, std::chrono::milliseconds{100}},
        RaftNode{5, {1, 2, 3, 4}, std::chrono::milliseconds{100}, std::chrono::milliseconds{100}},
    };

    const auto request = nodes[0].start_election();
    for (std::size_t index = 1; index < nodes.size(); ++index) {
        const auto response = nodes[index].handle_request_vote(request);
        nodes[0].handle_request_vote_response(nodes[index].id(), response);
    }

    EXPECT_EQ(nodes[0].role(), NodeRole::Leader);
    EXPECT_EQ(nodes[0].current_term(), 1U);

    const RequestVoteRequest competing_request{
        .term = 1,
        .candidate_id = 2,
        .last_log_index = 0,
        .last_log_term = 0,
    };
    EXPECT_FALSE(nodes[2].handle_request_vote(competing_request).vote_granted);
    EXPECT_FALSE(nodes[3].handle_request_vote(competing_request).vote_granted);
    EXPECT_FALSE(nodes[4].handle_request_vote(competing_request).vote_granted);
    EXPECT_EQ(nodes[1].role(), NodeRole::Follower);
}

TEST(LeaderElectionCluster, NewLeaderCanBeElectedAfterOldLeaderFails) {
    std::array<RaftNode, 5> nodes{
        RaftNode{1, {2, 3, 4, 5}},
        RaftNode{2, {1, 3, 4, 5}},
        RaftNode{3, {1, 2, 4, 5}},
        RaftNode{4, {1, 2, 3, 5}},
        RaftNode{5, {1, 2, 3, 4}},
    };

    const auto first_request = nodes[0].start_election();
    for (std::size_t index = 1; index < nodes.size(); ++index) {
        const auto response = nodes[index].handle_request_vote(first_request);
        nodes[0].handle_request_vote_response(nodes[index].id(), response);
    }
    ASSERT_EQ(nodes[0].role(), NodeRole::Leader);

    nodes[1].observe_higher_term(1);
    const auto second_request = nodes[1].start_election();
    ASSERT_EQ(second_request.term, 2U);

    for (std::size_t index : {2U, 3U}) {
        const auto response = nodes[index].handle_request_vote(second_request);
        nodes[1].handle_request_vote_response(nodes[index].id(), response);
    }

    EXPECT_EQ(nodes[1].role(), NodeRole::Leader);
    EXPECT_EQ(nodes[1].current_term(), 2U);
    EXPECT_EQ(nodes[0].role(), NodeRole::Leader);

    nodes[0].observe_higher_term(2);
    EXPECT_EQ(nodes[0].role(), NodeRole::Follower);
}

TEST(HeartbeatCluster, LeaderMaintainsLeadershipWithHeartbeats) {
    using namespace std::chrono_literals;
    RaftNode leader(1, {2, 3, 4, 5}, 100ms, 100ms, 50ms);
    leader.start_election();
    leader.handle_request_vote_response(2, {1, true});
    leader.handle_request_vote_response(3, {1, true});
    ASSERT_EQ(leader.role(), NodeRole::Leader);

    for (int heartbeat_number = 0; heartbeat_number < 3; ++heartbeat_number) {
        const auto heartbeat = leader.tick_heartbeat(50ms);
        ASSERT_TRUE(heartbeat.has_value());
        EXPECT_EQ(heartbeat->term, 1U);
        EXPECT_TRUE(heartbeat->entries.empty());
        EXPECT_EQ(leader.role(), NodeRole::Leader);
    }
}
