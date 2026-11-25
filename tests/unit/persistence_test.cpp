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
        .log = {{4, 1, {CommandType::Put, "key", "value", {}, {}, {"client", "request"}}}}};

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
