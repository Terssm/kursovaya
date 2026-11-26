#include "server/kv_service.hpp"

#include <atomic>
#include <string>
#include <thread>
#include <future>
#include <mutex>
#include <vector>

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

class BlockingTransport final : public Transport {
private:
    std::promise<void> release_promise;

public:
    std::promise<void> entered;
    std::shared_future<void> release;

    BlockingTransport() : release(release_promise.get_future().share()) {}

    RequestVoteResponse send_request_vote(NodeId, const RequestVoteRequest&) override {
        return {.term = 1, .vote_granted = true};
    }

    AppendEntriesResponse send_append_entries(NodeId, const AppendEntriesRequest&) override {
        entered.set_value();
        release.wait();
        return {.term = 1, .success = true};
    }

    void unblock() { release_promise.set_value(); }
};

void make_leader(RaftNode& node) {
    node.start_election();
    node.handle_request_vote_response(2, {.term = 1, .vote_granted = true});
    ASSERT_EQ(node.role(), NodeRole::Leader);
}

} // namespace

TEST(ConcurrentStress, ParallelPutAndGetPreserveAllValues) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);

    constexpr int thread_count = 12;
    constexpr int operations_per_thread = 100;
    std::atomic<int> successful_puts{0};
    std::vector<std::thread> workers;
    workers.reserve(thread_count);
    for (int thread = 0; thread < thread_count; ++thread) {
        workers.emplace_back([&service, &successful_puts, thread] {
            for (int operation = 0; operation < operations_per_thread; ++operation) {
                const auto key = "stress-put-" + std::to_string(thread) + "-" + std::to_string(operation);
                const auto result = service.put(key, "value-" + std::to_string(operation),
                                                {"stress-client-" + std::to_string(thread),
                                                 "put-" + std::to_string(operation)});
                if (result.ok()) ++successful_puts;
            }
        });
    }
    for (auto& worker : workers) worker.join();

    EXPECT_EQ(successful_puts.load(), thread_count * operations_per_thread);
    EXPECT_EQ(storage.size(), static_cast<std::size_t>(thread_count * operations_per_thread));

    std::atomic<int> successful_reads{0};
    workers.clear();
    for (int thread = 0; thread < thread_count; ++thread) {
        workers.emplace_back([&service, &successful_reads, thread] {
            for (int operation = 0; operation < operations_per_thread; ++operation) {
                const auto key = "stress-put-" + std::to_string(thread) + "-" + std::to_string(operation);
                const auto result = service.get(key);
                if (result.ok() && result.value.has_value()) ++successful_reads;
            }
        });
    }
    for (auto& worker : workers) worker.join();

    EXPECT_EQ(successful_reads.load(), thread_count * operations_per_thread);
}

TEST(ConcurrentStress, ParallelCasOperationsRemainIdempotent) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);

    constexpr int thread_count = 8;
    constexpr int operations_per_thread = 50;
    std::atomic<int> successful_cas{0};
    std::vector<std::thread> workers;
    workers.reserve(thread_count);
    for (int thread = 0; thread < thread_count; ++thread) {
        workers.emplace_back([&service, &successful_cas, thread] {
            for (int operation = 0; operation < operations_per_thread; ++operation) {
                const auto key = "stress-cas-" + std::to_string(thread) + "-" + std::to_string(operation);
                const RequestIdentity identity{
                    "stress-cas-client-" + std::to_string(thread),
                    "cas-" + std::to_string(operation)};
                const auto first = service.compare_and_set(key, "", "value", identity);
                const auto retry = service.compare_and_set(key, "", "value", identity);
                if (first.ok() && retry.ok() && first.index == retry.index) ++successful_cas;
            }
        });
    }
    for (auto& worker : workers) worker.join();

    EXPECT_EQ(successful_cas.load(), thread_count * operations_per_thread);
    EXPECT_EQ(storage.size(), static_cast<std::size_t>(thread_count * operations_per_thread));
}

TEST(ConcurrentStress, ConcurrentReadWriteHistoryReturnsCommittedValues) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    SuccessfulTransport transport;
    make_leader(raft);
    KvService service(raft, transport, storage);

    std::atomic<bool> writer_done{false};
    std::atomic<int> invalid_reads{0};
    std::thread writer([&] {
        for (int index = 0; index < 100; ++index) {
            const auto result = service.put("history-key", std::to_string(index),
                                            {"history-writer", std::to_string(index)});
            if (!result.ok()) ++invalid_reads;
        }
        writer_done = true;
    });
    std::thread reader([&] {
        while (!writer_done.load() || !storage.contains("history-key")) {
            const auto result = service.get("history-key");
            if (!result.ok() || (result.value.has_value() && result.value.value() == "")) {
                ++invalid_reads;
            }
        }
    });

    writer.join();
    reader.join();
    EXPECT_EQ(invalid_reads.load(), 0);
    EXPECT_EQ(storage.get("history-key"), std::optional<std::string>{"99"});
}

TEST(ConcurrentStress, KvRpcDoesNotHoldRuntimeMutexWhileWaitingForPeer) {
    RaftNode raft(1, {2});
    InMemoryStorage storage;
    KeyValueStateMachine state_machine(storage);
    raft.attach_state_machine(state_machine);
    BlockingTransport transport;
    make_leader(raft);
    std::mutex node_mutex;
    KvService service(raft, transport, storage, &node_mutex);

    std::promise<WriteResult> result_promise;
    auto result_future = result_promise.get_future();
    std::thread writer([&] {
        result_promise.set_value(service.put("key", "value", {"client", "request"}));
    });

    transport.entered.get_future().wait();
    auto callback = std::async(std::launch::async, [&node_mutex] {
        std::lock_guard lock(node_mutex);
        return true;
    });
    EXPECT_EQ(callback.wait_for(std::chrono::milliseconds{200}), std::future_status::ready);

    transport.unblock();
    writer.join();
    EXPECT_TRUE(result_future.get().ok());
}
