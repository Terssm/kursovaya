// Standalone negative regressions. Failures identify unresolved audit findings.
#include "client/http_client.hpp"
#include "network/http_server.hpp"
#include "raft/raft_node.hpp"
#include "server/kv_service.hpp"
#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <unistd.h>

using namespace raftkv;

namespace {
class Ack final : public Transport {
public:
    RequestVoteResponse send_request_vote(NodeId, const RequestVoteRequest& r) override { return {r.term, true}; }
    AppendEntriesResponse send_append_entries(NodeId, const AppendEntriesRequest& r) override { return {r.term, true}; }
};
ClientOptions once() { return {.max_attempts = 1, .timeout = std::chrono::milliseconds{100}}; }
}

TEST(RepeatSecurityAudit, HttpClientMustDecodeEscapedJson) {
    HttpServer server("127.0.0.1", 0, [](const auto&) {
        return HttpResponse{.body = R"({"key":"k","value":"a\"b\\c\n"})"};
    });
    server.start();
    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}}, once());
    EXPECT_EQ(client.get("k").value, std::optional<std::string>{"a\"b\\c\n"});
}

TEST(RepeatSecurityAudit, HttpClientMustRejectMalformedSuccessJson) {
    HttpServer server("127.0.0.1", 0, [](const auto&) {
        return HttpResponse{.body = R"(BROKEN "index":7garbage)"};
    });
    server.start();
    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}}, once());
    EXPECT_FALSE(client.put("k", "v").ok());
}

TEST(RepeatSecurityAudit, HttpClientCopyMustNotReuseIdentity) {
    std::vector<std::string> identities;
    HttpServer server("127.0.0.1", 0, [&](const HttpRequest& r) {
        identities.push_back(r.headers.at("x-client-id") + ":" + r.headers.at("x-request-id"));
        return HttpResponse{.body = R"({"index":1})"};
    });
    server.start();
    HttpClient first({1}, {{1, {"127.0.0.1", server.port()}}}, once());
    HttpClient second = first;
    ASSERT_TRUE(first.put("a", "a").ok());
    ASSERT_TRUE(second.put("b", "b").ok());
    ASSERT_EQ(identities.size(), 2U);
    EXPECT_NE(identities[0], identities[1]);
}

TEST(RepeatSecurityAudit, HttpTransactionMustPreserveExplicitReadError) {
    int commits = 0;
    HttpServer server("127.0.0.1", 0, [&](const HttpRequest& r) {
        if (r.method == "GET") return HttpResponse{.status = 503, .body = "{}"};
        ++commits;
        return HttpResponse{.body = R"({"index":1})"};
    });
    server.start();
    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}}, once());
    HttpTransaction tx(client);
    ASSERT_FALSE(tx.read("guard").ok());
    EXPECT_FALSE(tx.commit().ok());
    EXPECT_EQ(commits, 0);
}

TEST(RepeatSecurityAudit, DedupIdentityEncodingMustBeInjective) {
    RaftNode node(1, {2}); Ack ack;
    InMemoryStorage storage; KeyValueStateMachine machine(storage);
    node.attach_state_machine(machine); node.run_election_round(ack);
    KvService service(node, ack, storage);
    ASSERT_TRUE(service.put("a", "one", {"client\npart", "request"}).ok());
    ASSERT_TRUE(service.put("b", "two", {"client", "part\nrequest"}).ok());
    EXPECT_EQ(storage.get("b"), std::optional<std::string>{"two"});
}

TEST(RepeatSecurityAudit, OversizedBatchMustNotBlockValidIndividualEntries) {
    RaftNode leader(1, {2}), follower(2, {1});
    TcpTransport receiver(2, {"127.0.0.1", 0}, {});
    receiver.set_append_entries_handler([&](const auto& r) { return follower.handle_append_entries(r); });
    receiver.start();
    TcpTransport sender(1, {"127.0.0.1", 0}, {{2, {"127.0.0.1", receiver.port()}}});
    leader.start_election(); leader.handle_request_vote_response(2, {1, true});
    for (int i = 0; i < 12; ++i) leader.append_entry({CommandType::Put, std::to_string(i), std::string(100000, 'x')});
    // Rewind nextIndex, then retry the batch. Every individual entry fits 1 MiB.
    for (int i = 0; i < 3; ++i) leader.replicate_log(sender);
    receiver.stop();
    EXPECT_EQ(follower.last_log_index(), 12U);
}

TEST(RepeatSecurityAudit, PersistenceFailureMustRejectReads) {
    const auto path = std::filesystem::temp_directory_path() /
        ("repeat-audit-failstop-" + std::to_string(::getpid()));
    RaftPersistence persistence(path); persistence.save({});
    RaftNode node(1, {2}, std::chrono::milliseconds{150}, std::chrono::milliseconds{300},
                  std::chrono::milliseconds{50}, &persistence);
    Ack ack; InMemoryStorage storage; KeyValueStateMachine machine(storage);
    node.attach_state_machine(machine); node.run_election_round(ack);
    KvService service(node, ack, storage);
    ASSERT_TRUE(service.put("k", "v").ok());
    persistence.fail_next(PersistenceFailurePoint::FileSync);
    EXPECT_THROW(node.save_state(), PersistenceError);
    ASSERT_TRUE(node.failed());
    EXPECT_FALSE(service.get("k").ok());
    std::filesystem::remove(path); std::filesystem::remove(path.string() + ".tmp");
}

TEST(RepeatSecurityAudit, SnapshotMustDetectPayloadCorruption) {
    const auto path = std::filesystem::temp_directory_path() /
        ("repeat-audit-corrupt-" + std::to_string(::getpid()));
    RaftPersistence persistence(path);
    persistence.save({.current_term = 1, .commit_index = 1,
                      .log = {{1, 1, {CommandType::Put, "key", "unique-payload"}}}});
    std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
    const std::string bytes((std::istreambuf_iterator<char>(file)), {});
    const auto offset = bytes.find("unique-payload"); ASSERT_NE(offset, std::string::npos);
    file.seekp(static_cast<std::streamoff>(offset)); file.put('X'); file.close();
    EXPECT_THROW(persistence.load(), PersistenceError);
    std::filesystem::remove(path);
}
