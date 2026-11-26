// Standalone audit regressions: intentionally fail until the reported bugs are fixed.
// Build/run instructions are in docs/RELEASE_AUDIT.md.
#include "raft/raft_node.hpp"
#include "server/kv_service.hpp"
#include "server/transaction.hpp"
#include "client/http_client.hpp"
#include <gtest/gtest.h>
#include <iostream>

using namespace raftkv;

class DirectTransport final : public Transport {
public:
    RaftNode* peer;
    explicit DirectTransport(RaftNode& node) : peer(&node) {}
    RequestVoteResponse send_request_vote(NodeId target, const RequestVoteRequest& request) override {
        if (target != peer->id()) throw TransportError("offline");
        return peer->handle_request_vote(request);
    }
    AppendEntriesResponse send_append_entries(NodeId target, const AppendEntriesRequest& request) override {
        if (target != peer->id()) throw TransportError("offline");
        return peer->handle_append_entries(request);
    }
};

class AckTransport final : public Transport {
public:
    RequestVoteResponse send_request_vote(NodeId, const RequestVoteRequest& r) override { return {r.term, true}; }
    AppendEntriesResponse send_append_entries(NodeId, const AppendEntriesRequest& r) override { return {r.term, true}; }
};

TEST(ReleaseAudit, HeartbeatMustNotApplyConflictingSuffix) {
    RaftNode follower(3, {1, 2});
    InMemoryStorage storage;
    KeyValueStateMachine machine(storage);
    follower.attach_state_machine(machine);
    ASSERT_TRUE(follower.handle_append_entries({1, 1, 0, 0,
        {{1, 1, {CommandType::Put, "key", "wrong"}}}, 0}).success);
    // A new leader has committed a different entry at index 1 in term 2.
    // Its regular heartbeat arrives before log reconciliation.
    ASSERT_TRUE(follower.handle_append_entries({2, 2, 0, 0, {}, 1}).success);
    EXPECT_EQ(follower.commit_index(), 0U);
    EXPECT_FALSE(storage.contains("key"));
    ASSERT_TRUE(follower.handle_append_entries({2, 2, 0, 0,
        {{2, 1, {CommandType::Put, "key", "correct"}}}, 1}).success);
    EXPECT_EQ(storage.get("key"), std::optional<std::string>{"correct"});
}

TEST(ReleaseAudit, NewlyElectedLeaderMustNotReturnStaleRead) {
    RaftNode old_leader(1, {2, 3}), successor(2, {1, 3});
    InMemoryStorage old_storage, storage;
    KeyValueStateMachine old_machine(old_storage), machine(storage);
    old_leader.attach_state_machine(old_machine);
    successor.attach_state_machine(machine);
    DirectTransport to_successor(successor);
    old_leader.run_election_round(to_successor);
    KvService old_service(old_leader, to_successor, old_storage);
    ASSERT_TRUE(old_service.put("key", "confirmed").ok());
    ASSERT_EQ(old_leader.commit_index(), 1U);
    ASSERT_EQ(successor.commit_index(), 0U);
    // Old leader disappears before broadcasting the new commit index.
    RaftNode third(3, {1, 2});
    DirectTransport to_third(third);
    successor.run_election_round(to_third);
    ASSERT_EQ(successor.role(), NodeRole::Leader);
    KvService service(successor, to_third, storage);
    const auto result = service.get("key");
    EXPECT_TRUE(!result.ok() || result.value == std::optional<std::string>{"confirmed"});
}

TEST(ReleaseAudit, PreviousTermPendingRetryMustEventuallyCommit) {
    RaftNode leader(2, {1, 3}), follower(3, {1, 2});
    InMemoryStorage storage;
    KeyValueStateMachine machine(storage);
    leader.attach_state_machine(machine);
    Command command{.type=CommandType::Put, .key="key", .value="value",
        .request_identity={"client", "pending"}};
    ASSERT_TRUE(leader.handle_append_entries({1, 1, 0, 0, {{1, 1, command}}, 0}).success);
    DirectTransport transport(follower);
    leader.run_election_round(transport);
    KvService service(leader, transport, storage);
    for (int i=0; i<5; ++i) service.put("key", "value", {"client", "pending"});
    EXPECT_GE(leader.commit_index(), 1U);
    EXPECT_EQ(storage.get("key"), std::optional<std::string>{"value"});
}

TEST(ReleaseAudit, TransactionMustValidateReadOnlyDependencies) {
    RaftNode leader(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine machine(storage);
    leader.attach_state_machine(machine);
    AckTransport transport;
    leader.run_election_round(transport);
    KvService service(leader, transport, storage);
    ASSERT_TRUE(service.put("guard", "enabled").ok());
    Transaction tx(service);
    ASSERT_EQ(tx.read("guard").value.value(), "enabled");
    tx.write("dependent", "allowed");
    ASSERT_TRUE(service.put("guard", "disabled").ok());
    EXPECT_EQ(tx.commit().error, ServiceError::Conflict);
    EXPECT_FALSE(storage.contains("dependent"));
}

TEST(ReleaseAudit, SameTermAppendMustStepDownEvenIfLogDoesNotMatch) {
    RaftNode candidate(2, {1, 3});
    candidate.start_election();
    ASSERT_FALSE(candidate.handle_append_entries({1, 1, 10, 1, {}, 0}).success);
    EXPECT_EQ(candidate.role(), NodeRole::Follower);
}

TEST(ReleaseAudit, EntireIncomingBatchMustBeValidated) {
    RaftNode follower(2, {1, 3});
    const auto result = follower.handle_append_entries({1, 1, 0, 0,
        {{1, 1, {CommandType::Put, "a", "a"}}, {1, 100, {CommandType::Put, "b", "b"}}}, 0});
    EXPECT_FALSE(result.success);
    EXPECT_TRUE(follower.log().empty());
}

TEST(ReleaseAudit, CatchupMustWorkBeyondTenThousandEntries) {
    RaftNode leader(1, {2}), follower(2, {1});
    TcpTransport server(2, {"127.0.0.1", 0}, {});
    server.set_append_entries_handler([&](const auto& r) { return follower.handle_append_entries(r); });
    server.start();
    TcpTransport transport(1, {"127.0.0.1", 0}, {{2, {"127.0.0.1", server.port()}}});
    leader.start_election();
    leader.handle_request_vote_response(2, {1, true});
    for (int i=0; i<10001; ++i) leader.append_entry({CommandType::Put, "k", "v"});
    for (int i=0; i<3; ++i) leader.replicate_log(transport);
    server.stop();
    EXPECT_EQ(follower.last_log_index(), 10001U);
}

int main(int argc, char** argv) {
    if (argc == 4 && std::string(argv[1]) == "--http-put") {
        HttpClient client({1}, {{1, {"127.0.0.1", static_cast<std::uint16_t>(std::stoi(argv[2]))}}});
        return client.put(argv[3], "value").ok() ? 0 : 1;
    }
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
