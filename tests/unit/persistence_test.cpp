#include "raft/persistence.hpp"
#include "raft/raft_node.hpp"

#include <filesystem>
#include <fstream>
#include <chrono>

#include <gtest/gtest.h>

using namespace raftkv;

namespace {

std::filesystem::path test_path(const char* name) {
    return std::filesystem::temp_directory_path() / name;
}

} // namespace

TEST(RaftPersistence, SavesAndLoadsTermVoteCommitAndLog) {
    const auto path = test_path("raftkv-persistence-roundtrip.bin");
    std::filesystem::remove(path);
    RaftPersistence persistence(path);
    PersistentState state{
        .current_term = 7,
        .voted_for = 3,
        .commit_index = 1,
        .log = {{4, 1, {CommandType::Put, "key", "value", {}, {}, {}, {"client", "request"}}}}};

    persistence.save(state);
    const auto loaded = persistence.load();

    EXPECT_EQ(loaded.current_term, 7U);
    EXPECT_EQ(loaded.voted_for, std::optional<NodeId>{3});
    EXPECT_EQ(loaded.commit_index, 1U);
    ASSERT_EQ(loaded.log.size(), 1U);
    EXPECT_EQ(loaded.log[0].command.value, "value");
    EXPECT_EQ(loaded.log[0].command.request_identity.client_id, "client");
    EXPECT_EQ(loaded.log[0].command.request_identity.request_id, "request");
    std::filesystem::remove(path);
}

TEST(RaftPersistence, RejectsCorruptedHeader) {
    const auto path = test_path("raftkv-persistence-corrupt.bin");
    {
        std::ofstream output(path, std::ios::binary);
        output << "bad";
    }

    EXPECT_THROW(RaftPersistence(path).load(), PersistenceError);
    std::filesystem::remove(path);
}

TEST(RaftPersistence, RejectsTrailingData) {
    const auto path = test_path("raftkv-persistence-trailing.bin");
    std::filesystem::remove(path);
    RaftPersistence persistence(path);
    persistence.save(PersistentState{});
    {
        std::ofstream output(path, std::ios::binary | std::ios::app);
        output << "trailing";
    }

    EXPECT_THROW(persistence.load(), PersistenceError);
    std::filesystem::remove(path);
}

TEST(RaftPersistence, RejectsPayloadCorruptionWithValidFileLength) {
    const auto path = test_path("raftkv-persistence-checksum.bin");
    std::filesystem::remove(path);
    RaftPersistence persistence(path);
    persistence.save(PersistentState{.current_term = 4});
    {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        ASSERT_TRUE(file.is_open());
        file.seekp(12);
        char value = 0;
        file.read(&value, 1);
        file.seekp(12);
        value ^= 0x01;
        file.write(&value, 1);
    }
    EXPECT_THROW(persistence.load(), PersistenceError);
    std::filesystem::remove(path);
    std::filesystem::remove(path.string() + ".lock");
}

TEST(RaftPersistence, AtomicReplaceKeepsPreviousSnapshotOnValidationFailure) {
    const auto path = test_path("raftkv-persistence-atomic-replace.bin");
    std::filesystem::remove(path);
    RaftPersistence persistence(path);
    persistence.save(PersistentState{.current_term = 3, .commit_index = 0, .log = {}});

    EXPECT_THROW(persistence.save(PersistentState{
        .current_term = 3,
        .commit_index = 1,
        .log = {}}), PersistenceError);
    const auto loaded = persistence.load();
    EXPECT_EQ(loaded.current_term, 3U);
    EXPECT_EQ(loaded.commit_index, 0U);
    std::filesystem::remove(path);
}

TEST(RaftPersistence, InjectedFailurePreservesPreviousSnapshot) {
    const auto path = test_path("raftkv-persistence-injected-failure.bin");
    std::filesystem::remove(path);
    RaftPersistence persistence(path);
    persistence.save(PersistentState{.current_term = 4});

    for (const auto failure : {PersistenceFailurePoint::FileSync,
                               PersistenceFailurePoint::Rename}) {
        persistence.fail_next(failure);
        EXPECT_THROW(persistence.save(PersistentState{.current_term = 5}), PersistenceError);
        EXPECT_EQ(persistence.load().current_term, 4U);
    }
    persistence.fail_next(PersistenceFailurePoint::DirectorySync);
    EXPECT_THROW(persistence.save(PersistentState{.current_term = 5}), PersistenceError);
    EXPECT_EQ(persistence.load().current_term, 5U);
    std::filesystem::remove(path);
}

TEST(RaftPersistence, RaftNodeStopsAfterPersistenceFailure) {
    const auto path = test_path("raftkv-persistence-node-failure.bin");
    std::filesystem::remove(path);
    RaftPersistence persistence(path);
    persistence.save(PersistentState{.current_term = 1});
    RaftNode node(1, {2}, std::chrono::milliseconds{100}, std::chrono::milliseconds{100},
                   std::chrono::milliseconds{50}, &persistence);
    node.start_election();
    node.handle_request_vote_response(2, {2, true});
    persistence.fail_next(PersistenceFailurePoint::FileSync);
    EXPECT_THROW(node.append_entry({CommandType::Put, "key", "value"}), PersistenceError);
    EXPECT_TRUE(node.failed());
    EXPECT_FALSE(node.tick(std::chrono::milliseconds{100}).has_value());
    EXPECT_FALSE(node.handle_request_vote({2, 2, 0, 0}).vote_granted);
    std::filesystem::remove(path);
}

TEST(RaftPersistence, RejectsNonContiguousLogIndexes) {
    const auto path = test_path("raftkv-persistence-invalid-index.bin");
    std::filesystem::remove(path);
    RaftPersistence persistence(path);
    EXPECT_THROW(persistence.save(PersistentState{
        .current_term = 2,
        .voted_for = std::nullopt,
        .commit_index = 0,
        .log = {{2, 2, {CommandType::Put, "key", "value", {}, {}}}}}), PersistenceError);
    std::filesystem::remove(path);
}

TEST(RaftPersistence, RejectsCommitIndexPastLog) {
    const auto path = test_path("raftkv-persistence-invalid-commit.bin");
    std::filesystem::remove(path);
    RaftPersistence persistence(path);
    EXPECT_THROW(persistence.save(PersistentState{
        .current_term = 2,
        .voted_for = std::nullopt,
        .commit_index = 1,
        .log = {}}), PersistenceError);
    std::filesystem::remove(path);
}

TEST(RaftPersistence, RestartReplaysOnlyCommittedEntries) {
    const auto path = test_path("raftkv-persistence-restart.bin");
    std::filesystem::remove(path);
    RaftPersistence persistence(path);
    persistence.save(PersistentState{
        .current_term = 2,
        .voted_for = 1,
        .commit_index = 1,
        .log = {{1, 1, {CommandType::Put, "committed", "yes", {}, {}}},
                {2, 2, {CommandType::Put, "uncommitted", "no", {}, {}}}}});

    RaftNode node(1, {2}, std::chrono::milliseconds{100}, std::chrono::milliseconds{100},
                  std::chrono::milliseconds{50}, &persistence);
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    node.attach_state_machine(state_machine);

    EXPECT_EQ(node.current_term(), 2U);
    EXPECT_EQ(node.commit_index(), 1U);
    EXPECT_EQ(node.last_applied(), 1U);
    EXPECT_EQ(storage.get("committed").value(), "yes");
    EXPECT_FALSE(storage.contains("uncommitted"));
    std::filesystem::remove(path);
}

TEST(RaftPersistence, RestartPreservesUncommittedLogForRecovery) {
    const auto path = test_path("raftkv-persistence-uncommitted.bin");
    std::filesystem::remove(path);
    RaftPersistence persistence(path);
    persistence.save(PersistentState{
        .current_term = 2,
        .voted_for = std::nullopt,
        .commit_index = 0,
        .log = {{2, 1, {CommandType::Put, "key", "value", {}, {}}}}});

    RaftNode node(1, {2}, std::chrono::milliseconds{100}, std::chrono::milliseconds{100},
                  std::chrono::milliseconds{50}, &persistence);
    EXPECT_EQ(node.last_log_index(), 1U);
    EXPECT_EQ(node.commit_index(), 0U);
    std::filesystem::remove(path);
}

TEST(RaftPersistence, RestartKeepsCommittedPrefixSafeDuringReconciliation) {
    const auto path = test_path("raftkv-persistence-reconcile.bin");
    std::filesystem::remove(path);
    RaftPersistence persistence(path);
    persistence.save(PersistentState{
        .current_term = 2,
        .voted_for = std::nullopt,
        .commit_index = 1,
        .log = {{1, 1, {CommandType::Put, "key", "correct", {}, {}}},
                {1, 2, {CommandType::Put, "key", "stale", {}, {}}}}});

    RaftNode node(2, {1}, std::chrono::milliseconds{100}, std::chrono::milliseconds{100},
                   std::chrono::milliseconds{50}, &persistence);
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    node.attach_state_machine(state_machine);
    ASSERT_EQ(storage.get("key"), std::optional<std::string>{"correct"});

    const auto response = node.handle_append_entries({
        .term = 2,
        .leader_id = 1,
        .prev_log_index = 1,
        .prev_log_term = 1,
        .entries = {{2, 2, {CommandType::Put, "key", "new", {}, {}}}},
        .leader_commit = 2});

    ASSERT_TRUE(response.success);
    EXPECT_EQ(node.commit_index(), 2U);
    EXPECT_EQ(node.last_applied(), 2U);
    EXPECT_EQ(storage.get("key"), std::optional<std::string>{"new"});
    std::filesystem::remove(path);
}

TEST(RaftPersistence, ShortHeartbeatPreservesCommitAndReplayAfterRestart) {
    const auto path = test_path("raftkv-persistence-short-heartbeat.bin");
    std::filesystem::remove(path);
    RaftPersistence persistence(path);
    persistence.save(PersistentState{});
    {
        InMemoryStorage storage;
        KeyValueStateMachine state_machine(storage);
        RaftNode follower(2, {1}, std::chrono::milliseconds{100},
                          std::chrono::milliseconds{100}, std::chrono::milliseconds{50}, &persistence);
        follower.attach_state_machine(state_machine);
        ASSERT_TRUE(follower.handle_append_entries({
            .term = 1, .leader_id = 1,
            .entries = {{1, 1, {CommandType::Put, "key", "committed"}}},
            .leader_commit = 1}).success);
        ASSERT_TRUE(follower.handle_append_entries({
            .term = 1, .leader_id = 1, .entries = {}, .leader_commit = 2}).success);
        EXPECT_EQ(follower.commit_index(), 1U);
        EXPECT_EQ(persistence.load().commit_index, 1U);
    }
    {
        InMemoryStorage storage;
        KeyValueStateMachine state_machine(storage);
        RaftNode restarted(2, {1}, std::chrono::milliseconds{100},
                           std::chrono::milliseconds{100}, std::chrono::milliseconds{50}, &persistence);
        restarted.attach_state_machine(state_machine);
        EXPECT_EQ(restarted.commit_index(), 1U);
        EXPECT_EQ(restarted.last_applied(), 1U);
        EXPECT_EQ(storage.get("key"), std::optional<std::string>{"committed"});
    }
    std::filesystem::remove(path);
}

TEST(RaftPersistence, RoundTripsNoopAndReplaysItWithoutChangingKv) {
    const auto path = test_path("raftkv-persistence-noop.bin");
    std::filesystem::remove(path);
    RaftPersistence persistence(path);
    persistence.save(PersistentState{
        .current_term = 3,
        .voted_for = 1,
        .commit_index = 1,
        .log = {{3, 1, {CommandType::Noop, {}, {}, {}, {}, {}}}}});

    const auto loaded = persistence.load();
    ASSERT_EQ(loaded.log.size(), 1U);
    EXPECT_EQ(loaded.log[0].command.type, CommandType::Noop);

    RaftNode node(1, {2}, std::chrono::milliseconds{100}, std::chrono::milliseconds{100},
                   std::chrono::milliseconds{50}, &persistence);
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    node.attach_state_machine(state_machine);

    EXPECT_EQ(node.last_applied(), 1U);
    EXPECT_EQ(storage.size(), 0U);
    std::filesystem::remove(path);
}
