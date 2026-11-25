#include "raft/raft_node.hpp"
#include "cluster/raft_cluster.hpp"
#include "network/transport.hpp"

#include <array>
#include <algorithm>
#include <chrono>
#include <map>
#include <optional>
#include <vector>

#include <gtest/gtest.h>

using namespace raftkv;

namespace {

std::optional<NodeId> wait_for_leader(RaftCluster& cluster) {
    using namespace std::chrono_literals;
    for (int attempt = 0; attempt < 20; ++attempt) {
        cluster.tick(25ms);
        if (cluster.leader_id().has_value()) return cluster.leader_id();
    }
    return std::nullopt;
}

std::vector<NodeId> choose_minority(NodeId leader, std::size_t node_count) {
    std::vector<NodeId> minority;
    for (NodeId id = 1; id <= node_count && minority.size() < 2; ++id) {
        if (id != leader) minority.push_back(id);
    }
    return minority;
}

} // namespace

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

    const auto initial_leader = wait_for_leader(cluster);
    ASSERT_TRUE(initial_leader.has_value());
    const auto leader = initial_leader.value();
    EXPECT_EQ(cluster.node(leader).role(), NodeRole::Leader);

    cluster.tick(50ms);
    for (NodeId id = 1; id <= 3; ++id) {
        if (id != leader) EXPECT_EQ(cluster.node(id).leader_id(), initial_leader);
    }

    cluster.stop_node(leader);
    const auto replacement = wait_for_leader(cluster);

    ASSERT_TRUE(replacement.has_value());
    EXPECT_NE(replacement, initial_leader);
    EXPECT_EQ(cluster.node(replacement.value()).role(), NodeRole::Leader);
}

TEST(NetworkCluster, BlockedMinorityCannotReplaceLeaderWithMajority) {
    using namespace std::chrono_literals;
    RaftCluster cluster(5);

    const auto elected_leader = wait_for_leader(cluster);
    ASSERT_TRUE(elected_leader.has_value());
    const auto minority = choose_minority(elected_leader.value(), 5);

    for (const auto isolated : minority) {
        for (NodeId id = 1; id <= 5; ++id) {
            if (id != isolated && std::find(minority.begin(), minority.end(), id) == minority.end()) {
                cluster.set_link_blocked(isolated, id, true);
                cluster.set_link_blocked(id, isolated, true);
            }
        }
    }

    // One heartbeat interval is enough to prove that the majority keeps the
    // leader alive without allowing the isolated pair to start another round.
    cluster.tick(50ms);

    EXPECT_EQ(cluster.node(elected_leader.value()).role(), NodeRole::Leader);
}

TEST(NetworkCluster, IsolatedMinorityCannotCompleteElectionWithoutQuorum) {
    using namespace std::chrono_literals;
    RaftCluster cluster(5);

    const auto elected_leader = wait_for_leader(cluster);
    ASSERT_TRUE(elected_leader.has_value());
    const auto minority = choose_minority(elected_leader.value(), 5);

    for (const auto isolated : minority) {
        for (NodeId id = 1; id <= 5; ++id) {
            if (id != isolated && std::find(minority.begin(), minority.end(), id) == minority.end()) {
                cluster.set_link_blocked(isolated, id, true);
                cluster.set_link_blocked(id, isolated, true);
            }
        }
    }

    cluster.tick(500ms);

    EXPECT_NE(cluster.node(minority[0]).role(), NodeRole::Leader);
    EXPECT_NE(cluster.node(minority[1]).role(), NodeRole::Leader);
}

TEST(NetworkCluster, DelayedLinkStillAllowsHeartbeatWhenDelayFitsTimeout) {
    using namespace std::chrono_literals;
    RaftCluster cluster(3);

    const auto elected_leader = wait_for_leader(cluster);
    ASSERT_TRUE(elected_leader.has_value());
    const NodeId follower = elected_leader.value() == 1 ? 2 : 1;
    cluster.set_link_delay(elected_leader.value(), follower, 5ms);
    cluster.set_link_delay(follower, elected_leader.value(), 5ms);

    cluster.tick(50ms);

    EXPECT_EQ(cluster.node(follower).leader_id(), elected_leader);
    EXPECT_EQ(cluster.node(elected_leader.value()).role(), NodeRole::Leader);
}

TEST(NetworkCluster, RestoringPartitionLetsTheIsolatedNodeReceiveHeartbeats) {
    using namespace std::chrono_literals;
    RaftCluster cluster(5);

    const auto elected_leader = wait_for_leader(cluster);
    ASSERT_TRUE(elected_leader.has_value());
    const auto minority = choose_minority(elected_leader.value(), 5);
    for (const auto isolated : minority) {
        for (NodeId id = 1; id <= 5; ++id) {
            if (id != isolated && std::find(minority.begin(), minority.end(), id) == minority.end()) {
                cluster.set_link_blocked(isolated, id, true);
                cluster.set_link_blocked(id, isolated, true);
            }
        }
    }

    cluster.tick(500ms);
    for (const auto isolated : minority) {
        for (NodeId id = 1; id <= 5; ++id) {
            if (id != isolated && std::find(minority.begin(), minority.end(), id) == minority.end()) {
                cluster.set_link_blocked(isolated, id, false);
                cluster.set_link_blocked(id, isolated, false);
            }
        }
    }

    const auto recovered_leader = wait_for_leader(cluster);
    ASSERT_TRUE(recovered_leader.has_value());
    // Let the current leader send a heartbeat over the restored links.
    cluster.tick(50ms);

    EXPECT_EQ(cluster.node(recovered_leader.value()).role(), NodeRole::Leader);
    for (const auto isolated : minority) {
        EXPECT_EQ(cluster.node(isolated).leader_id(), recovered_leader);
        EXPECT_EQ(cluster.node(isolated).role(), NodeRole::Follower);
    }
}
