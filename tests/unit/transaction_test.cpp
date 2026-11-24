#include "server/transaction.hpp"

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

void make_leader(RaftNode& node) {
    node.start_election();
    node.handle_request_vote_response(2, {.term = 1, .vote_granted = true});
    ASSERT_EQ(node.role(), NodeRole::Leader);
}

} // namespace

TEST(Transaction, CommitsMultipleKeysAtomically) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    storage.put("a", "old-a");
    storage.put("b", "old-b");
    KvService service(raft, transport, storage);
    Transaction transaction(service);

    ASSERT_TRUE(transaction.read("a").ok());
    transaction.write("a", "new-a");
    transaction.write("b", "new-b");
    const auto result = transaction.commit();

    ASSERT_TRUE(result.ok());
    EXPECT_EQ(storage.get("a").value(), "new-a");
    EXPECT_EQ(storage.get("b").value(), "new-b");
    EXPECT_FALSE(transaction.active());
}

TEST(Transaction, ConflictLeavesAllKeysUnchanged) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    storage.put("a", "old-a");
    storage.put("b", "old-b");
    KvService service(raft, transport, storage);
    Transaction transaction(service);

    transaction.write("a", "new-a");
    transaction.write("b", "new-b");
    storage.put("b", "changed-before-commit");
    const auto result = transaction.commit();

    EXPECT_EQ(result.error, ServiceError::Conflict);
    EXPECT_EQ(storage.get("a").value(), "old-a");
    EXPECT_EQ(storage.get("b").value(), "changed-before-commit");
}

TEST(Transaction, AbortDoesNotCreateRaftEntry) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    SuccessfulTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);
    Transaction transaction(service);

    transaction.write("key", "value");
    transaction.abort();

    EXPECT_FALSE(transaction.active());
    EXPECT_TRUE(raft.log().empty());
    EXPECT_FALSE(storage.contains("key"));
}

TEST(Transaction, DoesNotCommitWithoutQuorum) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    FailedTransport transport;
    make_leader(raft);
    storage.put("key", "old");
    KvService service(raft, transport, storage);
    Transaction transaction(service);
    transaction.write("key", "new");

    const auto result = transaction.commit();

    EXPECT_EQ(result.error, ServiceError::NoQuorum);
    EXPECT_EQ(storage.get("key").value(), "old");
}

TEST(Transaction, ConcurrentTransactionsUseOptimisticConflictDetection) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    storage.put("key", "old");
    KvService service(raft, transport, storage);
    Transaction first(service);
    Transaction second(service);

    first.write("key", "first");
    second.write("key", "second");
    ASSERT_TRUE(first.commit().ok());
    const auto second_result = second.commit();

    EXPECT_EQ(second_result.error, ServiceError::Conflict);
    EXPECT_EQ(storage.get("key").value(), "first");
}

TEST(Transaction, LeaderFailurePreventsCommitWithoutApplyingChanges) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    FailedTransport transport;
    make_leader(raft);
    storage.put("key", "old");
    KvService service(raft, transport, storage);
    Transaction transaction(service);
    transaction.write("key", "new");

    const auto result = transaction.commit();

    EXPECT_EQ(result.error, ServiceError::NoQuorum);
    EXPECT_EQ(storage.get("key").value(), "old");
    EXPECT_EQ(raft.commit_index(), 0U);
}

TEST(Transaction, RepeatedWritesKeepOriginalExpectedValue) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    storage.put("key", "old");
    KvService service(raft, transport, storage);
    Transaction transaction(service);

    transaction.write("key", "middle");
    transaction.write("key", "new");
    const auto result = transaction.commit();

    ASSERT_TRUE(result.ok());
    EXPECT_EQ(storage.get("key").value(), "new");
}

TEST(Transaction, ReadKeepsOriginalValueForLaterWriteConflictCheck) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    storage.put("key", "old");
    KvService service(raft, transport, storage);
    Transaction transaction(service);

    ASSERT_TRUE(transaction.read("key").ok());
    storage.put("key", "changed");
    transaction.write("key", "new");

    EXPECT_EQ(transaction.commit().error, ServiceError::Conflict);
    EXPECT_EQ(storage.get("key").value(), "changed");
}
