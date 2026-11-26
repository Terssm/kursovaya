#include "client/http_client.hpp"
#include "network/http_server.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <mutex>
#include <string>
#include <set>
#include <thread>
#include <vector>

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

TEST(HttpClient, RejectsSuccessfulWriteWithoutIndex) {
    HttpServer server("127.0.0.1", 0, [](const HttpRequest&) {
        return HttpResponse{.status = 200, .body = "{\"ok\":true}"};
    });
    server.start();

    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}},
                      {.max_attempts = 1, .timeout = std::chrono::milliseconds{100}});
    const auto result = client.put("key", "value");

    EXPECT_EQ(result.error, ServiceError::InvalidRequest);
    server.stop();
}

TEST(HttpClient, RejectsTrailingGarbageAfterSuccessJson) {
    HttpServer server("127.0.0.1", 0, [](const HttpRequest&) {
        return HttpResponse{.status = 200, .body = "{\"index\":1}garbage"};
    });
    server.start();

    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}},
                      {.max_attempts = 1, .timeout = std::chrono::milliseconds{100}});
    EXPECT_EQ(client.put("key", "value").error, ServiceError::InvalidRequest);
    server.stop();
}

TEST(HttpClient, IndependentClientsUseDifferentIdentities) {
    std::vector<std::pair<std::string, std::string>> identities;
    HttpServer server("127.0.0.1", 0, [&identities](const HttpRequest& request) {
        identities.emplace_back(request.headers.at("x-client-id"), request.headers.at("x-request-id"));
        return HttpResponse{.status = 200, .body = "{\"index\":1}"};
    });
    server.start();

    HttpClient first({1}, {{1, {"127.0.0.1", server.port()}}});
    HttpClient second({1}, {{1, {"127.0.0.1", server.port()}}});
    ASSERT_TRUE(first.put("a", "one").ok());
    ASSERT_TRUE(second.put("b", "two").ok());

    ASSERT_EQ(identities.size(), 2U);
    EXPECT_NE(identities[0].first, identities[1].first);
    EXPECT_FALSE(identities[0].second.empty());
    EXPECT_FALSE(identities[1].second.empty());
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

TEST(HttpClient, DecodesEscapedGetValue) {
    HttpServer server("127.0.0.1", 0, [](const HttpRequest& request) {
        if (request.method == "GET" && request.target == "/kv/key") {
            return HttpResponse{.status = 200,
                .body = "{\"key\":\"key\",\"value\":\"quote=\\\" slash=\\\\ newline=\\n\"}"};
        }
        return HttpResponse{.status = 404, .body = "{\"error\":\"not_found\"}"};
    });
    server.start();

    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}});
    const auto result = client.get("key");

    EXPECT_TRUE(result.ok());
    ASSERT_TRUE(result.value.has_value());
    EXPECT_EQ(result.value.value(), "quote=\" slash=\\ newline=\n");
    server.stop();
}

TEST(HttpClient, DecodesSupplementaryUnicodeEscapePair) {
    HttpServer server("127.0.0.1", 0, [](const HttpRequest& request) {
        if (request.method == "GET" && request.target == "/kv/key") {
            return HttpResponse{.status = 200,
                .body = "{\"value\":\"\\uD83D\\uDE00\"}"};
        }
        return HttpResponse{.status = 404, .body = "{}"};
    });
    server.start();
    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}});
    const auto result = client.get("key");
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(result.value, std::optional<std::string>{"\xF0\x9F\x98\x80"});
    server.stop();
}

TEST(HttpClient, TransactionCommitPreservesReadFailure) {
    HttpServer server("127.0.0.1", 0, [](const HttpRequest& request) {
        if (request.method == "GET") {
            return HttpResponse{.status = 503, .body = "{\"error\":\"unavailable\"}"};
        }
        if (request.method == "POST" && request.target == "/transactions/commit") {
            return HttpResponse{.status = 200, .body = "{\"index\":1}"};
        }
        return HttpResponse{.status = 404, .body = "{\"error\":\"not_found\"}"};
    });
    server.start();

    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}},
                      {.max_attempts = 1, .timeout = std::chrono::milliseconds{100}});
    HttpTransaction transaction(client);
    transaction.write("key", "value");
    const auto result = transaction.commit();

    EXPECT_EQ(result.error, ServiceError::Timeout);
    server.stop();
}

TEST(HttpClient, TransactionEncodesPresenceAsJsonBoolean) {
    std::string received_body;
    HttpServer server("127.0.0.1", 0, [&received_body](const HttpRequest& request) {
        if (request.method == "GET") {
            return HttpResponse{.status = 404, .body = "{\"error\":\"missing\"}"};
        }
        received_body = request.body;
        return HttpResponse{.status = 200, .body = "{\"index\":1}"};
    });
    server.start();

    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}});
    HttpTransaction transaction(client);
    transaction.write("key", "value");
    ASSERT_TRUE(transaction.commit().ok());
    EXPECT_NE(received_body.find("\"present\":"), std::string::npos);
    EXPECT_EQ(received_body.find("\"present\":\"false\""), std::string::npos);
    server.stop();
}

TEST(HttpClient, EncodesSlashInKeyBeforeAddingCasRoute) {
    std::string target;
    HttpServer server("127.0.0.1", 0, [&target](const HttpRequest& request) {
        target = request.target;
        return HttpResponse{.status = 409, .body = "{\"error\":\"conflict\"}"};
    });
    server.start();
    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}});
    EXPECT_EQ(client.compare_and_set("x/cas", "old", "new").error, ServiceError::Conflict);
    EXPECT_EQ(target, "/kv/x%2Fcas/cas");
    server.stop();
}

TEST(HttpClient, RejectsNegativeWriteIndex) {
    HttpServer server("127.0.0.1", 0, [](const HttpRequest&) {
        return HttpResponse{.status = 200, .body = "{\"index\":-1}"};
    });
    server.start();
    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}});
    EXPECT_EQ(client.put("key", "value").error, ServiceError::InvalidRequest);
}

TEST(HttpClient, CasEncodesPresenceAsBoolean) {
    std::string body;
    HttpServer server("127.0.0.1", 0, [&](const HttpRequest& request) {
        body = request.body;
        return HttpResponse{.status = 200, .body = "{\"index\":1}"};
    });
    server.start();
    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}});
    ASSERT_TRUE(client.compare_and_set_with_presence("key", "", "value", false).ok());
    EXPECT_NE(body.find("\"present\":false"), std::string::npos);
}

TEST(HttpClient, OneClientIsSafeForConcurrentWrites) {
    std::mutex identities_mutex;
    std::vector<std::pair<std::string, std::string>> identities;
    HttpServer server("127.0.0.1", 0, [&](const HttpRequest& request) {
        std::lock_guard lock(identities_mutex);
        identities.emplace_back(request.headers.at("x-client-id"), request.headers.at("x-request-id"));
        return HttpResponse{.status = 200, .body = "{\"index\":1}"};
    });
    server.start();

    HttpClient client({1}, {{1, {"127.0.0.1", server.port()}}},
                      {.max_attempts = 1, .timeout = std::chrono::milliseconds{500}});
    constexpr int thread_count = 12;
    std::vector<std::thread> workers;
    std::atomic<int> successes{0};
    for (int index = 0; index < thread_count; ++index) {
        workers.emplace_back([&client, &successes, index] {
            if (client.put("key-" + std::to_string(index), "value").ok()) ++successes;
        });
    }
    for (auto& worker : workers) worker.join();

    EXPECT_EQ(successes.load(), thread_count);
    ASSERT_EQ(identities.size(), static_cast<std::size_t>(thread_count));
    std::set<std::pair<std::string, std::string>> unique_identities(
        identities.begin(), identities.end());
    EXPECT_EQ(unique_identities.size(), identities.size());
    server.stop();
}
