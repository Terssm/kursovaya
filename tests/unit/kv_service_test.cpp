#include "server/kv_service.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <unistd.h>

using namespace raftkv;

namespace {

class DirectTransport final : public Transport {
public:
    explicit DirectTransport(RaftNode& peer) : peer_(&peer) {}

    RequestVoteResponse send_request_vote(NodeId target, const RequestVoteRequest& request) override {
        if (target != peer_->id()) throw TransportError("offline");
        return peer_->handle_request_vote(request);
    }

    AppendEntriesResponse send_append_entries(NodeId target, const AppendEntriesRequest& request) override {
        if (target != peer_->id()) throw TransportError("offline");
        return peer_->handle_append_entries(request);
    }

private:
    RaftNode* peer_;
};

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

class ReplacingTransport final : public Transport {
public:
    explicit ReplacingTransport(RaftNode& node) : node_(&node) {}

    RequestVoteResponse send_request_vote(NodeId, const RequestVoteRequest& request) override {
        return {.term = request.term, .vote_granted = true};
    }

    AppendEntriesResponse send_append_entries(NodeId, const AppendEntriesRequest&) override {
        node_->handle_append_entries({
            .term = 2,
            .leader_id = 2,
            .prev_log_index = 0,
            .prev_log_term = 0,
            .entries = {{2, 1, {CommandType::Put, "replacement", "value"}}},
            .leader_commit = 1});
        return {.term = 2, .success = false};
    }

private:
    RaftNode* node_;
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

class HigherTermOnReadTransport final : public Transport {
public:
    RequestVoteResponse send_request_vote(NodeId, const RequestVoteRequest& request) override {
        return {.term = request.term, .vote_granted = true};
    }

    AppendEntriesResponse send_append_entries(NodeId, const AppendEntriesRequest& request) override {
        return {.term = request.term + 1, .success = false};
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

TEST(KvService, DoesNotReportSuccessForReplacedCommittedEntry) {
    RaftNode raft(1, {2, 3});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    make_leader(raft);
    ReplacingTransport transport(raft);
    KvService service(raft, transport, storage);

    const auto result = service.put("original", "value", {"client", "request"});

    EXPECT_EQ(result.error, ServiceError::NotCommitted);
    EXPECT_FALSE(storage.contains("original"));
    EXPECT_TRUE(storage.contains("replacement"));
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

TEST(KvService, NewLeaderReadBarrierAppliesPreviousTermCommit) {
    RaftNode old_leader(1, {2, 3});
    RaftNode successor(2, {1, 3});
    InMemoryStorage old_storage;
    InMemoryStorage successor_storage;
    KeyValueStateMachine old_machine(old_storage);
    KeyValueStateMachine successor_machine(successor_storage);
    old_leader.attach_state_machine(old_machine);
    successor.attach_state_machine(successor_machine);

    DirectTransport to_successor(successor);
    old_leader.run_election_round(to_successor);
    KvService old_service(old_leader, to_successor, old_storage);
    ASSERT_TRUE(old_service.put("key", "confirmed").ok());
    ASSERT_EQ(old_leader.commit_index(), 1U);
    ASSERT_EQ(successor.commit_index(), 0U);

    RaftNode third(3, {1, 2});
    DirectTransport to_third(third);
    successor.run_election_round(to_third);
    ASSERT_EQ(successor.role(), NodeRole::Leader);

    KvService service(successor, to_third, successor_storage);
    const auto result = service.get("key");
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(result.value, std::optional<std::string>{"confirmed"});
    EXPECT_EQ(successor.commit_index(), 2U);
    EXPECT_EQ(successor.last_applied(), 2U);
}

TEST(KvService, ReadBarrierRejectsHigherTermBeforeReturningValue) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    make_leader(raft);
    storage.put("key", "value");
    HigherTermOnReadTransport transport;
    KvService service(raft, transport, storage);

    const auto result = service.get("key");

    EXPECT_EQ(result.error, ServiceError::NoQuorum);
    EXPECT_FALSE(result.value.has_value());
    EXPECT_EQ(raft.role(), NodeRole::Follower);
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

TEST(KvService, RepeatedPutWithSameRequestIdentityReturnsOriginalResult) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);
    const RequestIdentity identity{"client-a", "request-1"};

    const auto first = service.put("key", "value", identity);
    const auto second = service.put("key", "different", identity);

    ASSERT_TRUE(first.ok());
    EXPECT_EQ(second.error, ServiceError::InvalidRequest);
    EXPECT_EQ(second.index, 0U);
    EXPECT_EQ(raft.last_log_index(), 1U);
    EXPECT_EQ(storage.get("key").value(), "value");
}

TEST(KvService, RequestIdentityCollisionIncludesReadSetPresence) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);
    const RequestIdentity identity{"client-read-set", "request-1"};

    ASSERT_TRUE(service.commit_transaction({}, identity,
        {{CommandType::Put, "guard", {}, {}, false}}).ok());
    EXPECT_EQ(service.commit_transaction({}, identity,
        {{CommandType::Put, "guard", {}, {}, true}}).error,
        ServiceError::InvalidRequest);
}

TEST(KvService, FailedPersistenceRejectsReads) {
    const auto path = std::filesystem::temp_directory_path() /
        ("raftkv-kv-service-failstop-" + std::to_string(::getpid()) + ".snapshot");
    RaftPersistence persistence(path);
    persistence.save({});
    RaftNode raft(1, {2}, std::chrono::milliseconds{150}, std::chrono::milliseconds{300},
                  std::chrono::milliseconds{50}, &persistence);
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);
    ASSERT_TRUE(service.put("key", "value").ok());

    persistence.fail_next(PersistenceFailurePoint::FileSync);
    EXPECT_THROW(raft.save_state(), PersistenceError);
    EXPECT_TRUE(raft.failed());
    EXPECT_EQ(service.get("key").error, ServiceError::Timeout);

    std::filesystem::remove(path);
    std::filesystem::remove(path.string() + ".tmp");
    std::filesystem::remove(path.string() + ".lock");
}

TEST(KvService, RepeatedPutWithSamePayloadIsDeduplicated) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);
    const RequestIdentity identity{"client-a", "request-same-payload"};

    const auto first = service.put("key", "value", identity);
    const auto second = service.put("key", "value", identity);

    ASSERT_TRUE(first.ok());
    EXPECT_TRUE(second.ok());
    EXPECT_EQ(second.index, first.index);
    EXPECT_EQ(raft.last_log_index(), 1U);
}

TEST(KvService, RetryBeforeCommitReusesExistingLogEntry) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    FailedTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);
    const RequestIdentity identity{"client-a", "pending-1"};

    const auto first = service.put("key", "value", identity);
    const auto retry = service.put("key", "value", identity);

    EXPECT_EQ(first.error, ServiceError::NotCommitted);
    EXPECT_EQ(retry.error, ServiceError::NotCommitted);
    EXPECT_EQ(first.index, 1U);
    EXPECT_EQ(retry.index, first.index);
    EXPECT_EQ(raft.last_log_index(), 1U);
    EXPECT_FALSE(storage.contains("key"));
}

TEST(KvService, PreviousTermRetryCommitsAfterCurrentTermBarrier) {
    RaftNode leader(2, {3});
    RaftNode follower(3, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    leader.attach_state_machine(state_machine);
    DirectTransport transport(follower);
    const RequestIdentity identity{"client-a", "pending-previous-term"};

    ASSERT_TRUE(follower.handle_append_entries({1, 2, 0, 0,
        {{1, 1, {CommandType::Put, "key", "value", {}, {}, {}, identity}}}, 0}).success);
    ASSERT_TRUE(leader.handle_append_entries({1, 2, 0, 0,
        {{1, 1, {CommandType::Put, "key", "value", {}, {}, {}, identity}}}, 0}).success);
    leader.run_election_round(transport);
    ASSERT_EQ(leader.role(), NodeRole::Leader);

    KvService service(leader, transport, storage);
    const auto result = service.put("key", "value", identity);

    ASSERT_TRUE(result.ok());
    EXPECT_EQ(result.index, 1U);
    EXPECT_EQ(leader.commit_index(), 2U);
    EXPECT_EQ(storage.get("key"), std::optional<std::string>{"value"});
}

TEST(KvService, PreviousTermRetryWithNoQuorumDoesNotGrowLog) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    FailedTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);
    const RequestIdentity identity{"client-a", "pending-previous-term"};

    const auto first = service.put("key", "value", identity);
    const auto log_size = raft.log().size();
    const auto second = service.put("key", "value", identity);

    EXPECT_EQ(first.error, ServiceError::NotCommitted);
    EXPECT_EQ(second.error, ServiceError::NotCommitted);
    EXPECT_EQ(raft.log().size(), log_size);
    EXPECT_FALSE(storage.contains("key"));
}

TEST(KvService, RepeatedCasReturnsOriginalSuccessAfterValueChanges) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    storage.put("key", "old");
    KvService service(raft, transport, storage);
    const RequestIdentity identity{"client-a", "cas-1"};

    const auto first = service.compare_and_set("key", "old", "new", identity);
    const auto other = service.put("key", "after", {"client-a", "put-2"});
    const auto retry = service.compare_and_set("key", "old", "new-again", identity);

    ASSERT_TRUE(first.ok());
    ASSERT_TRUE(other.ok());
    EXPECT_EQ(retry.error, ServiceError::InvalidRequest);
    EXPECT_EQ(retry.index, 0U);
    EXPECT_EQ(storage.get("key").value(), "after");
}

TEST(KvService, RepeatedTransactionCommitDoesNotApplyTwice) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);
    const RequestIdentity identity{"client-a", "transaction-1"};
    const std::vector<TransactionOperation> operations{{CommandType::Put, "key", "value", ""}};

    const auto first = service.commit_transaction(operations, identity);
    const auto second = service.commit_transaction(operations, identity);

    ASSERT_TRUE(first.ok());
    EXPECT_TRUE(second.ok());
    EXPECT_EQ(second.index, first.index);
    EXPECT_EQ(raft.last_log_index(), 1U);
    EXPECT_EQ(storage.get("key").value(), "value");
}
