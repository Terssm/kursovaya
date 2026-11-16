#include "common/types.hpp"

#include <gtest/gtest.h>

using namespace raftkv;

TEST(Types, LogEntryKeepsCommandData) {
    const LogEntry entry{3, 7, {CommandType::Put, "name", "raft"}};

    EXPECT_EQ(entry.term, 3);
    EXPECT_EQ(entry.index, 7);
    EXPECT_EQ(entry.command.key, "name");
    EXPECT_EQ(entry.command.value, "raft");
}

TEST(Types, RpcStructuresHaveSafeDefaults) {
    EXPECT_EQ(RequestVoteRequest{}.term, 0U);
    EXPECT_FALSE(RequestVoteResponse{}.vote_granted);
    EXPECT_FALSE(AppendEntriesResponse{}.success);
}
