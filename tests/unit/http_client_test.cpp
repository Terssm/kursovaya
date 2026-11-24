#include "client/http_client.hpp"
#include "network/http_server.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <string>

using namespace raftkv;

TEST(HttpClient, RetriesFromUnavailableNodeAndRemembersSuccessfulLeader) {
    HttpServer server("127.0.0.1", 0, [](const HttpRequest& request) {
        if (request.method == "PUT" && request.target == "/kv/key") {
            return HttpResponse{.status = 200, .body = "{\"index\":1}"};
        }
        return HttpResponse{.status = 404, .body = "{\"error\":\"not_found\"}"};
    });
    server.start();

    HttpClient client({1, 2}, {
        {1, {"127.0.0.1", 1}},
        {2, {"127.0.0.1", server.port()}}},
        {.max_attempts = 2, .timeout = std::chrono::milliseconds{100}, .backoff = {}});

    const auto result = client.put("key", "value");

    EXPECT_TRUE(result.ok());
    EXPECT_EQ(client.leader_hint(), std::optional<NodeId>{2});
    server.stop();
}

TEST(HttpClient, ReturnsCasConflictWithoutRetryingAsTransportFailure) {
    std::atomic<int> requests{0};
    HttpServer server("127.0.0.1", 0, [&requests](const HttpRequest& request) {
        ++requests;
        if (request.method == "POST" && request.target == "/kv/key/cas") {
            return HttpResponse{.status = 409, .body = "{\"error\":\"conflict\"}"};
        }
        return HttpResponse{.status = 404, .body = "{\"error\":\"not_found\"}"};
    });
    server.start();

    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}});
    const auto result = client.compare_and_set("key", "old", "new");

    EXPECT_EQ(result.error, ServiceError::Conflict);
    EXPECT_EQ(requests.load(), 1);
    server.stop();
}

TEST(HttpClient, ExecutesSuccessfulCasThroughHttp) {
    HttpServer server("127.0.0.1", 0, [](const HttpRequest& request) {
        if (request.method == "POST" && request.target == "/kv/key/cas") {
            return HttpResponse{.status = 200, .body = "{\"index\":2}"};
        }
        return HttpResponse{.status = 404, .body = "{\"error\":\"not_found\"}"};
    });
    server.start();

    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}});
    const auto result = client.compare_and_set("key", "", "new");

    EXPECT_TRUE(result.ok());
    EXPECT_EQ(client.leader_hint(), std::optional<NodeId>{1});
    server.stop();
}

TEST(HttpClient, HttpTransactionKeepsReadSetAndCommitsStatelessPayload) {
    std::string received_body;
    HttpServer server("127.0.0.1", 0, [&received_body](const HttpRequest& request) {
        if (request.method == "GET" && request.target == "/kv/key") {
            return HttpResponse{.status = 200, .body = "{\"key\":\"key\",\"value\":\"old\"}"};
        }
        if (request.method == "POST" && request.target == "/transactions/commit") {
            received_body = request.body;
            return HttpResponse{.status = 200, .body = "{\"index\":3}"};
        }
        return HttpResponse{.status = 404, .body = "{\"error\":\"not_found\"}"};
    });
    server.start();

    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}});
    HttpTransaction transaction(client);
    ASSERT_TRUE(transaction.read("key").ok());
    transaction.write("key", "new");
    ASSERT_TRUE(transaction.commit().ok());

    EXPECT_NE(received_body.find("\"expected\":\"old\""), std::string::npos);
    EXPECT_NE(received_body.find("\"value\":\"new\""), std::string::npos);
    EXPECT_FALSE(transaction.active());
    server.stop();
}
