#include "storage/storage.hpp"
#include "storage/state_machine.hpp"

#include <gtest/gtest.h>

using namespace raftkv;

TEST(InMemoryStorage, PutAndGetValue) {
    InMemoryStorage storage;
    storage.put("key", "value");

    ASSERT_TRUE(storage.contains("key"));
    ASSERT_TRUE(storage.get("key").has_value());
    EXPECT_EQ(storage.get("key").value(), "value");
    EXPECT_EQ(storage.size(), 1U);
}

TEST(InMemoryStorage, MissingAndEraseAreHandled) {
    InMemoryStorage storage;

    EXPECT_FALSE(storage.get("missing").has_value());
    EXPECT_FALSE(storage.erase("missing"));
    storage.put("key", "value");
    EXPECT_TRUE(storage.erase("key"));
    EXPECT_FALSE(storage.contains("key"));
}

TEST(InMemoryStorage, PutReplacesExistingValue) {
    InMemoryStorage storage;
    storage.put("key", "old");
    storage.put("key", "new");

    EXPECT_EQ(storage.get("key").value(), "new");
    EXPECT_EQ(storage.size(), 1U);
}

TEST(KeyValueStateMachine, AppliesPutAndDeleteCommands) {
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);

    state_machine.apply({.term = 1, .index = 1,
                         .command = {CommandType::Put, "key", "value"}});
    ASSERT_TRUE(storage.get("key").has_value());
    EXPECT_EQ(storage.get("key").value(), "value");

    state_machine.apply({.term = 1, .index = 2,
                         .command = {CommandType::Delete, "key", ""}});
    EXPECT_FALSE(storage.contains("key"));
}

TEST(KeyValueStateMachine, AppliesCompareAndSetAtomically) {
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    storage.put("key", "old");

    const auto failed = state_machine.apply({.term = 1, .index = 1,
        .command = {CommandType::CompareAndSet, "key", "new", "wrong"}});
    EXPECT_FALSE(failed.success);
    EXPECT_EQ(storage.get("key").value(), "old");

    const auto succeeded = state_machine.apply({.term = 1, .index = 2,
        .command = {CommandType::CompareAndSet, "key", "new", "old"}});
    EXPECT_TRUE(succeeded.success);
    EXPECT_EQ(storage.get("key").value(), "new");
}
