#include "network/http_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <string>
#include <thread>
#include <future>
#include <vector>

#include <gtest/gtest.h>

using namespace raftkv;

namespace {

std::string request(std::uint16_t port, const std::string& value) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return {};
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    if (::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr) != 1 ||
        ::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        ::send(fd, value.data(), value.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(value.size())) {
        ::close(fd);
        return {};
    }

    std::string response;
    char buffer[1024];
    ssize_t count = 0;
    while ((count = ::recv(fd, buffer, sizeof(buffer), 0)) > 0) {
        response.append(buffer, static_cast<std::size_t>(count));
    }
    ::close(fd);
    return response;
}

} // namespace

TEST(HttpServer, ServesRequestAndHandlesCaseInsensitiveContentLength) {
    std::string received_body;
    HttpServer server("127.0.0.1", 0, [&received_body](const HttpRequest& request_value) {
        received_body = request_value.body;
        return HttpResponse{.status = 200, .content_type = "text/plain", .body = "ok"};
    });
    server.start();

    const std::string body = "hello";
    const auto response = request(server.port(),
        "POST /echo HTTP/1.1\r\nHost: localhost\r\ncontent-length: 5\r\n\r\nhello");

    EXPECT_NE(response.find("200 OK"), std::string::npos);
    EXPECT_NE(response.find("Content-Length: 2"), std::string::npos);
    EXPECT_EQ(received_body, body);
    server.stop();
}

TEST(HttpServer, CanBeStartedAndStoppedMoreThanOnce) {
    HttpServer server("127.0.0.1", 0, [](const HttpRequest&) {
        return HttpResponse{.status = 200, .body = "ok"};
    });
    server.start();
    server.stop();
    server.start();
    EXPECT_NE(server.port(), 0);
    server.stop();
}

TEST(HttpServer, ServesStreamingEventsWithoutBlockingOtherRequests) {
    HttpServer server("127.0.0.1", 0,
        [](const HttpRequest&) { return HttpResponse{.status = 200, .body = "ok"}; },
        [](int fd, const HttpRequest&, const std::atomic<bool>&) {
            const std::string response =
                "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                "Connection: keep-alive\r\n\r\nevent: snapshot\ndata: {}\n\n";
            ::send(fd, response.data(), response.size(), MSG_NOSIGNAL);
        });
    server.start();

    const auto stream_response = request(server.port(),
        "GET /api/events HTTP/1.1\r\nHost: localhost\r\n\r\n");
    EXPECT_NE(stream_response.find("Content-Type: text/event-stream"), std::string::npos);
    EXPECT_NE(stream_response.find("event: snapshot"), std::string::npos);

    const auto regular_response = request(server.port(),
        "GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n");
    EXPECT_NE(regular_response.find("200 OK"), std::string::npos);
    server.stop();
}

TEST(HttpServer, WritesCustomResponseHeaders) {
    HttpServer server("127.0.0.1", 0, [](const HttpRequest&) {
        return HttpResponse{.status = 503, .body = "{\"error\":\"not_leader\"}",
                            .headers = {{"X-Raft-Leader", "2"}}};
    });
    server.start();

    const auto response = request(server.port(),
        "GET /kv/key HTTP/1.1\r\nHost: localhost\r\n\r\n");

    EXPECT_NE(response.find("503 Service Unavailable"), std::string::npos);
    EXPECT_NE(response.find("X-Raft-Leader: 2"), std::string::npos);
    server.stop();
}

TEST(HttpServer, ConcurrentRequestsAndStopAreBounded) {
    HttpServer server("127.0.0.1", 0, [](const HttpRequest&) {
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
        return HttpResponse{.status = 200, .body = "ok"};
    });
    server.start();
    const auto port = server.port();
    std::vector<std::future<std::string>> requests;
    for (int index = 0; index < 16; ++index) {
        requests.emplace_back(std::async(std::launch::async, [port] {
            return request(port, "GET /status HTTP/1.1\r\nHost: localhost\r\n\r\n");
        }));
    }
    auto stop = std::async(std::launch::async, [&server] { server.stop(); });
    EXPECT_EQ(stop.wait_for(std::chrono::seconds{2}), std::future_status::ready);
    for (auto& future : requests) future.wait();
}

TEST(HttpServer, SilentClientsDoNotBlockShutdown) {
    HttpServer server("127.0.0.1", 0, [](const HttpRequest&) {
        return HttpResponse{.status = 200, .body = "ok"};
    });
    server.start();
    std::vector<int> clients;
    for (int index = 0; index < 16; ++index) {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        ASSERT_GE(fd, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(server.port());
        ASSERT_EQ(::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr), 1);
        ASSERT_EQ(::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
        clients.push_back(fd);
    }
    auto stop = std::async(std::launch::async, [&server] { server.stop(); });
    EXPECT_EQ(stop.wait_for(std::chrono::seconds{2}), std::future_status::ready);
    for (const auto fd : clients) ::close(fd);
}
