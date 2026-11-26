#include "client/client.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <thread>
#include <vector>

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

void make_leader(RaftNode& node) {
    node.start_election();
    node.handle_request_vote_response(2, {.term = 1, .vote_granted = true});
    ASSERT_EQ(node.role(), NodeRole::Leader);
}

} // namespace

TEST(Client, DiscoversLeaderAfterFollowerReturnsNotLeader) {
    RaftNode follower_raft(2, {1});
    RaftNode leader_raft(1, {2});
    InMemoryStorage follower_storage;
    InMemoryStorage leader_storage;
    KeyValueStateMachine follower_state(follower_storage);
    KeyValueStateMachine leader_state(leader_storage);
    follower_raft.attach_state_machine(follower_state);
    leader_raft.attach_state_machine(leader_state);
    SuccessfulTransport follower_transport;
    SuccessfulTransport leader_transport;
    make_leader(leader_raft);

    KvService follower(follower_raft, follower_transport, follower_storage);
    KvService leader(leader_raft, leader_transport, leader_storage);
    Client client({2, 1}, {{2, &follower}, {1, &leader}});

    const auto result = client.put("key", "value");

    ASSERT_TRUE(result.ok());
    ASSERT_TRUE(client.leader_hint().has_value());
    EXPECT_EQ(client.leader_hint().value(), 1U);
    EXPECT_EQ(leader_storage.get("key").value(), "value");
}

TEST(Client, ReadsThroughKnownLeader) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    storage.put("key", "value");
    KvService service(raft, transport, storage);
    Client client({1}, {{1, &service}});

    const auto result = client.get("key");

    ASSERT_TRUE(result.ok());
    ASSERT_TRUE(result.value.has_value());
    EXPECT_EQ(result.value.value(), "value");
}

TEST(Client, StopsAfterMaxAttempts) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    SuccessfulTransport transport;
    KvService service(raft, transport, storage);
    Client client({1}, {{1, &service}}, {.max_attempts = 2, .timeout = std::chrono::seconds{1}});

    const auto result = client.put("key", "value");

    EXPECT_EQ(result.error, ServiceError::NotLeader);
    EXPECT_FALSE(storage.contains("key"));
}

TEST(Client, RetriesCompareAndSetOnlyForRetryableErrors) {
    RaftNode follower(2, {1});
    RaftNode leader(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    leader.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(leader);
    storage.put("key", "old");
    KvService follower_service(follower, transport, storage);
    KvService leader_service(leader, transport, storage);
    Client client({2, 1}, {{2, &follower_service}, {1, &leader_service}});

    const auto result = client.compare_and_set("key", "old", "new");

    ASSERT_TRUE(result.ok());
    EXPECT_EQ(storage.get("key").value(), "new");
    EXPECT_EQ(client.leader_hint().value(), 1U);
}

TEST(Client, ConcurrentCompareAndSetHasExactlyOneWinner) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    storage.put("counter", "initial");
    KvService service(raft, transport, storage);

    constexpr int client_count = 8;
    std::atomic<int> successes{0};
    std::vector<std::thread> workers;
    workers.reserve(client_count);
    for (int index = 0; index < client_count; ++index) {
        workers.emplace_back([&service, &successes, index] {
            Client client({1}, {{1, &service}});
            const auto result = client.compare_and_set("counter", "initial", "winner-" + std::to_string(index));
            if (result.ok()) ++successes;
            else EXPECT_EQ(result.error, ServiceError::Conflict);
        });
    }
    for (auto& worker : workers) worker.join();

    EXPECT_EQ(successes.load(), 1);
    const auto value = storage.get("counter");
    ASSERT_TRUE(value.has_value());
    EXPECT_TRUE(value->rfind("winner-", 0) == 0);
}

TEST(Client, ConcurrentWritesAreSerializedByService) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);

    constexpr int client_count = 12;
    std::atomic<int> successes{0};
    std::vector<std::thread> workers;
    workers.reserve(client_count);
    for (int index = 0; index < client_count; ++index) {
        workers.emplace_back([&service, &successes, index] {
            Client client({1}, {{1, &service}});
            if (client.put("key-" + std::to_string(index), "value").ok()) ++successes;
        });
    }
    for (auto& worker : workers) worker.join();

    EXPECT_EQ(successes.load(), client_count);
    EXPECT_EQ(storage.size(), static_cast<std::size_t>(client_count));
}

TEST(Client, IndependentClientsDoNotCollideIdentities) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);
    Client first({1}, {{1, &service}});
    Client second({1}, {{1, &service}});

    const auto first_result = first.put("first", "one");
    const auto second_result = second.put("second", "two");

    ASSERT_TRUE(first_result.ok());
    ASSERT_TRUE(second_result.ok());
    EXPECT_EQ(storage.get("first"), std::optional<std::string>{"one"});
    EXPECT_EQ(storage.get("second"), std::optional<std::string>{"two"});
}
