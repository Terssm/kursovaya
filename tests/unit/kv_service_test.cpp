#include "server/kv_service.hpp"

#include <gtest/gtest.h>

using namespace raftkv;

namespace {

class SuccessfulTransport final : public Transport {
public:
    RequestVoteResponse send_request_vote(NodeId, const RequestVoteRequest&) override {
        return {.term = 1, .vote_granted = true};
    }

    AppendEntriesResponse send_append_entries(NodeId, const AppendEntriesRequest&) override {
        return {.term = 1, .success = true};
    }
};

class FailedTransport final : public Transport {
public:
    RequestVoteResponse send_request_vote(NodeId, const RequestVoteRequest&) override {
        return {.term = 1, .vote_granted = false};
    }

    AppendEntriesResponse send_append_entries(NodeId, const AppendEntriesRequest&) override {
        return {.term = 1, .success = false};
    }
};

class HigherTermTransport final : public Transport {
public:
    RequestVoteResponse send_request_vote(NodeId, const RequestVoteRequest&) override {
        return {.term = 2, .vote_granted = false};
    }

    AppendEntriesResponse send_append_entries(NodeId, const AppendEntriesRequest&) override {
        return {.term = 2, .success = false};
    }
};

void make_leader(RaftNode& node) {
    node.start_election();
    node.handle_request_vote_response(2, {.term = 1, .vote_granted = true});
    ASSERT_EQ(node.role(), NodeRole::Leader);
}

} // namespace

TEST(KvService, PutReplicatesCommitsAndAppliesToStorage) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);

    const auto result = service.put("key", "value");

    ASSERT_TRUE(result.ok());
    EXPECT_EQ(result.index, 1U);
    ASSERT_TRUE(storage.get("key").has_value());
    EXPECT_EQ(storage.get("key").value(), "value");
}

TEST(KvService, DeleteIsAppliedOnlyAfterCommit) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    storage.put("key", "value");
    KvService service(raft, transport, storage);

    const auto result = service.erase("key");

    ASSERT_TRUE(result.ok());
    EXPECT_FALSE(storage.contains("key"));
}

TEST(KvService, FollowerRejectsWritesAndReads) {
    RaftNode raft(2, {1});
    InMemoryStorage storage;
    SuccessfulTransport transport;
    KvService service(raft, transport, storage);

    EXPECT_EQ(service.put("key", "value").error, ServiceError::NotLeader);
    EXPECT_EQ(service.erase("key").error, ServiceError::NotLeader);
    EXPECT_EQ(service.get("key").error, ServiceError::NotLeader);
}

TEST(KvService, WriteReportsNotCommittedWithoutQuorum) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    FailedTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);

    const auto result = service.put("key", "value");

    EXPECT_EQ(result.error, ServiceError::NotCommitted);
    EXPECT_FALSE(storage.contains("key"));
    EXPECT_EQ(raft.commit_index(), 0U);
}

TEST(KvService, GetRequiresLeadershipQuorum) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    FailedTransport transport;
    make_leader(raft);
    storage.put("key", "value");
    KvService service(raft, transport, storage);

    const auto result = service.get("key");

    EXPECT_EQ(result.error, ServiceError::NoQuorum);
    EXPECT_FALSE(result.value.has_value());
}

TEST(KvService, GetRejectsLeaderAfterHigherTermProbe) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    HigherTermTransport transport;
    make_leader(raft);
    storage.put("key", "value");
    KvService service(raft, transport, storage);

    const auto result = service.get("key");

    EXPECT_EQ(result.error, ServiceError::NoQuorum);
    EXPECT_EQ(raft.role(), NodeRole::Follower);
    EXPECT_EQ(raft.current_term(), 2U);
}

TEST(KvService, CompareAndSetReturnsSuccessAndFailure) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    storage.put("key", "old");
    KvService service(raft, transport, storage);

    const auto failed = service.compare_and_set("key", "wrong", "new");
    EXPECT_EQ(failed.error, ServiceError::Conflict);
    EXPECT_EQ(storage.get("key").value(), "old");

    const auto succeeded = service.compare_and_set("key", "old", "new");
    EXPECT_TRUE(succeeded.ok());
    EXPECT_EQ(storage.get("key").value(), "new");
}

TEST(KvService, CompareAndSetIsRejectedByFollower) {
    RaftNode raft(2, {1});
    InMemoryStorage storage;
    SuccessfulTransport transport;
    KvService service(raft, transport, storage);

    EXPECT_EQ(service.compare_and_set("key", "old", "new").error, ServiceError::NotLeader);
}
