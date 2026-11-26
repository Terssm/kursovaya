#include "network/transport.hpp"
#include "raft/raft_node.hpp"

#include <chrono>
#include <future>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <thread>

#include <gtest/gtest.h>

using namespace raftkv;

TEST(TcpTransport, DeliversRequestVoteOverLoopback) {
    TcpTransport server(2, {"127.0.0.1", 0}, {});
    std::atomic<bool> received{false};
    server.set_request_vote_handler([&received](const RequestVoteRequest& request) {
        received = request.candidate_id == 1 && request.term == 4;
        return RequestVoteResponse{.term = 4, .vote_granted = true};
    });
    server.start();

    TcpTransport client(1, {"127.0.0.1", 0}, {{2, {"127.0.0.1", server.port()}}});
    client.send_request_vote(2, {.term = 4, .candidate_id = 1, .last_log_index = 0, .last_log_term = 0});

    for (int i = 0; i < 50 && !received; ++i) std::this_thread::sleep_for(std::chrono::milliseconds{2});
    EXPECT_TRUE(received);
    server.stop();
}

TEST(TcpTransport, DeliversHeartbeatOverLoopback) {
    TcpTransport server(2, {"127.0.0.1", 0}, {});
    std::atomic<bool> received{false};
    server.set_append_entries_handler([&received](const AppendEntriesRequest& request) {
        received = request.leader_id == 1 && request.term == 3 && request.entries.empty();
        return AppendEntriesResponse{.term = 3, .success = true};
    });
    server.start();

    TcpTransport client(1, {"127.0.0.1", 0}, {{2, {"127.0.0.1", server.port()}}});
    client.send_append_entries(2, {.term = 3, .leader_id = 1, .prev_log_index = 0,
                                   .prev_log_term = 0, .entries = {}, .leader_commit = 0});

    for (int i = 0; i < 50 && !received; ++i) std::this_thread::sleep_for(std::chrono::milliseconds{2});
    EXPECT_TRUE(received);
    server.stop();
}

TEST(TcpTransport, ReportsConnectionFailure) {
    TcpTransport client(1, {"127.0.0.1", 0}, {{2, {"127.0.0.1", 1}}}, std::chrono::milliseconds{50});
    EXPECT_THROW(client.send_request_vote(2, {.term = 1, .candidate_id = 1}), TransportError);
}

TEST(TcpTransport, RaftNodeRunsElectionRoundThroughTcp) {
    using namespace std::chrono_literals;

    TcpTransport follower_transport(2, {"127.0.0.1", 0}, {});
    RaftNode follower(2, {1}, 100ms, 100ms);
    follower_transport.set_request_vote_handler(
        [&follower](const RequestVoteRequest& request) { return follower.handle_request_vote(request); });
    follower_transport.start();

    TcpTransport candidate_transport(
        1, {"127.0.0.1", 0}, {{2, {"127.0.0.1", follower_transport.port()}}});
    RaftNode candidate(1, {2}, 100ms, 100ms);

    candidate.run_election_round(candidate_transport);

    EXPECT_EQ(candidate.role(), NodeRole::Leader);
    EXPECT_EQ(candidate.current_term(), 1U);
    EXPECT_EQ(follower.current_term(), 1U);
    ASSERT_TRUE(follower.voted_for().has_value());
    EXPECT_EQ(follower.voted_for().value(), 1U);

    follower_transport.stop();
}

TEST(TcpTransport, RaftNodeSendsHeartbeatThroughTcp) {
    using namespace std::chrono_literals;

    TcpTransport follower_transport(2, {"127.0.0.1", 0}, {});
    RaftNode follower(2, {1}, 100ms, 100ms);
    follower_transport.set_append_entries_handler(
        [&follower](const AppendEntriesRequest& request) { return follower.handle_append_entries(request); });
    follower_transport.start();

    TcpTransport leader_transport(
        1, {"127.0.0.1", 0}, {{2, {"127.0.0.1", follower_transport.port()}}});
    RaftNode leader(1, {2}, 100ms, 100ms, 50ms);
    leader.start_election();
    leader.handle_request_vote_response(2, {.term = 1, .vote_granted = true});
    ASSERT_EQ(leader.role(), NodeRole::Leader);

    const auto heartbeat = leader.tick_heartbeat(50ms);
    ASSERT_TRUE(heartbeat.has_value());
    leader.send_heartbeat(leader_transport, heartbeat.value());

    EXPECT_EQ(follower.current_term(), 1U);
    ASSERT_TRUE(follower.leader_id().has_value());
    EXPECT_EQ(follower.leader_id().value(), 1U);
    EXPECT_EQ(follower.election_elapsed(), 0ms);

    follower_transport.stop();
}

TEST(TcpTransport, ReplicatesLogEntryOverTcp) {
    TcpTransport server(2, {"127.0.0.1", 0}, {});
    RaftNode follower(2, {1});
    server.set_append_entries_handler(
        [&follower](const AppendEntriesRequest& request) { return follower.handle_append_entries(request); });
    server.start();

    TcpTransport client(1, {"127.0.0.1", 0}, {{2, {"127.0.0.1", server.port()}}});
    RaftNode leader(1, {2});
    leader.start_election();
    leader.handle_request_vote_response(2, {1, true});
    ASSERT_EQ(leader.role(), NodeRole::Leader);
    const auto entry = leader.append_entry({.type = CommandType::Put, .key = "key", .value = "value"});

    const auto response = client.send_append_entries(2, {
        .term = leader.current_term(), .leader_id = leader.id(), .prev_log_index = 0,
        .prev_log_term = 0, .entries = {entry}, .leader_commit = 0});

    EXPECT_TRUE(response.success);
    ASSERT_EQ(follower.log().size(), 1U);
    EXPECT_EQ(follower.log()[0].command.value, "value");
    server.stop();
}

TEST(TcpTransport, StopsWhenPeerSendsOnlyPartialFrame) {
    TcpTransport server(2, {"127.0.0.1", 0}, {}, std::chrono::milliseconds{100});
    server.start();
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_GE(fd, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(server.port());
    ASSERT_EQ(::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr), 1);
    ASSERT_EQ(::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
    const std::uint8_t partial_header = 0;
    ASSERT_EQ(::send(fd, &partial_header, sizeof(partial_header), MSG_NOSIGNAL), 1);

    auto stop = std::async(std::launch::async, [&server] { server.stop(); });
    EXPECT_EQ(stop.wait_for(std::chrono::seconds{1}), std::future_status::ready);
    ::close(fd);
}

TEST(TcpTransport, ReplicatesLargeLogInBoundedBatches) {
    TcpTransport server(2, {"127.0.0.1", 0}, {});
    RaftNode follower(2, {1});
    server.set_append_entries_handler(
        [&follower](const AppendEntriesRequest& request) { return follower.handle_append_entries(request); });
    server.start();

    TcpTransport client(1, {"127.0.0.1", 0}, {{2, {"127.0.0.1", server.port()}}});
    RaftNode leader(1, {2});
    leader.start_election();
    leader.handle_request_vote_response(2, {1, true});
    ASSERT_EQ(leader.role(), NodeRole::Leader);
    for (int index = 0; index < 10001; ++index) {
        leader.append_entry({CommandType::Put, "key-" + std::to_string(index), "value"});
    }

    leader.replicate_log(client);

    EXPECT_EQ(follower.last_log_index(), 10001U);
    server.stop();
}
