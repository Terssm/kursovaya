#include "raft/raft_node.hpp"
#include "cluster/raft_cluster.hpp"
#include "network/transport.hpp"

#include <array>
#include <chrono>
#include <map>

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

TEST(NetworkCluster, ThreeNodesElectLeaderAndReplicateHeartbeat) {
    using namespace std::chrono_literals;

    RaftNode node1(1, {2, 3}, 100ms, 100ms, 50ms);
    RaftNode node2(2, {1, 3}, 100ms, 100ms, 50ms);
    RaftNode node3(3, {1, 2}, 100ms, 100ms, 50ms);

    TcpTransport transport1(1, {"127.0.0.1", 0}, {});
    TcpTransport transport2(2, {"127.0.0.1", 0}, {});
    TcpTransport transport3(3, {"127.0.0.1", 0}, {});

    transport1.set_request_vote_handler([&node1](const RequestVoteRequest& request) {
        return node1.handle_request_vote(request);
    });
    transport1.set_append_entries_handler([&node1](const AppendEntriesRequest& request) {
        return node1.handle_append_entries(request);
    });
    transport2.set_request_vote_handler([&node2](const RequestVoteRequest& request) {
        return node2.handle_request_vote(request);
    });
    transport2.set_append_entries_handler([&node2](const AppendEntriesRequest& request) {
        return node2.handle_append_entries(request);
    });
    transport3.set_request_vote_handler([&node3](const RequestVoteRequest& request) {
        return node3.handle_request_vote(request);
    });
    transport3.set_append_entries_handler([&node3](const AppendEntriesRequest& request) {
        return node3.handle_append_entries(request);
    });

    transport1.start();
    transport2.start();
    transport3.start();

    const auto endpoint1 = TcpEndpoint{"127.0.0.1", transport1.port()};
    const auto endpoint2 = TcpEndpoint{"127.0.0.1", transport2.port()};
    const auto endpoint3 = TcpEndpoint{"127.0.0.1", transport3.port()};
    transport1.set_peer_endpoint(2, endpoint2);
    transport1.set_peer_endpoint(3, endpoint3);
    transport2.set_peer_endpoint(1, endpoint1);
    transport2.set_peer_endpoint(3, endpoint3);
    transport3.set_peer_endpoint(1, endpoint1);
    transport3.set_peer_endpoint(2, endpoint2);

    node1.run_election_round(transport1);
    ASSERT_EQ(node1.role(), NodeRole::Leader);
    EXPECT_EQ(node1.current_term(), 1U);
    EXPECT_EQ(node2.current_term(), 1U);
    EXPECT_EQ(node3.current_term(), 1U);

    const auto heartbeat = node1.tick_heartbeat(50ms);
    ASSERT_TRUE(heartbeat.has_value());
    node1.send_heartbeat(transport1, heartbeat.value());
    EXPECT_EQ(node2.leader_id(), std::optional<NodeId>{1});
    EXPECT_EQ(node3.leader_id(), std::optional<NodeId>{1});

    transport1.stop();
    node2.run_election_round(transport2);

    EXPECT_EQ(node2.role(), NodeRole::Leader);
    EXPECT_EQ(node2.current_term(), 2U);
    EXPECT_EQ(node3.current_term(), 2U);

    const auto new_heartbeat = node2.tick_heartbeat(50ms);
    ASSERT_TRUE(new_heartbeat.has_value());
    node2.send_heartbeat(transport2, new_heartbeat.value());
    EXPECT_EQ(node3.leader_id(), std::optional<NodeId>{2});

    // The stopped node cannot learn the new term until it reconnects.
    EXPECT_EQ(node1.role(), NodeRole::Leader);
    transport2.stop();
    transport3.stop();
}

TEST(NetworkCluster, AutomaticTickElectsLeaderAndFailsOver) {
    using namespace std::chrono_literals;
    RaftCluster cluster(3);

    cluster.tick(100ms);

    ASSERT_EQ(cluster.node(1).role(), NodeRole::Leader);
    EXPECT_EQ(cluster.node(1).current_term(), 1U);
    EXPECT_EQ(cluster.node(2).current_term(), 1U);
    EXPECT_EQ(cluster.node(3).current_term(), 1U);

    cluster.tick(50ms);
    EXPECT_EQ(cluster.node(2).leader_id(), std::optional<NodeId>{1});
    EXPECT_EQ(cluster.node(3).leader_id(), std::optional<NodeId>{1});

    cluster.stop_node(1);
    // Node 2 has the next timeout (150 ms); node 3 must not start a competing
    // round in the same scheduler step (its timeout is 200 ms).
    cluster.tick(150ms);

    ASSERT_EQ(cluster.node(2).role(), NodeRole::Leader);
    EXPECT_EQ(cluster.node(2).current_term(), 2U);
    EXPECT_EQ(cluster.node(3).current_term(), 2U);
    EXPECT_EQ(cluster.node(3).leader_id(), std::optional<NodeId>{2});
}
