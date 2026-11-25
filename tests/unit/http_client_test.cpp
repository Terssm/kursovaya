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

TEST(HttpClient, LearnsLeaderFromUnavailableResponseHeader) {
    HttpServer server("127.0.0.1", 0, [](const HttpRequest&) {
        return HttpResponse{.status = 503, .body = "{\"error\":\"not_leader\"}",
                            .headers = {{"X-Raft-Leader", "2"}}};
    });
    server.start();

    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}},
                      {.max_attempts = 1, .timeout = std::chrono::milliseconds{100}});
    const auto result = client.put("key", "value");

    EXPECT_EQ(result.error, ServiceError::Timeout);
    EXPECT_EQ(client.leader_hint(), std::optional<NodeId>{2});
    server.stop();
}

TEST(HttpClient, ReusesSameRequestIdentityAcrossRetries) {
    std::atomic<int> requests{0};
    std::string first_client;
    std::string first_request;
    std::string second_client;
    std::string second_request;
    HttpServer server("127.0.0.1", 0, [&](const HttpRequest& request) {
        const auto client = request.headers.find("x-client-id");
        const auto request_id = request.headers.find("x-request-id");
        if (client == request.headers.end() || request_id == request.headers.end()) {
            return HttpResponse{.status = 400, .body = "{\"error\":\"headers_required\"}"};
        }
        if (requests.fetch_add(1) == 0) {
            first_client = client->second;
            first_request = request_id->second;
            return HttpResponse{.status = 503, .body = "{\"error\":\"temporary\"}"};
        }
        second_client = client->second;
        second_request = request_id->second;
        return HttpResponse{.status = 200, .body = "{\"index\":1}"};
    });
    server.start();

    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}},
                      {.max_attempts = 2, .timeout = std::chrono::milliseconds{500}});
    const auto result = client.put("key", "value");

    EXPECT_TRUE(result.ok());
    EXPECT_EQ(requests.load(), 2);
    EXPECT_FALSE(first_client.empty());
    EXPECT_FALSE(first_request.empty());
    EXPECT_EQ(first_client, second_client);
    EXPECT_EQ(first_request, second_request);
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
