#include "network/http_server.hpp"
#include "network/transport.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <map>
#include <algorithm>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace raftkv;

std::atomic<bool> stop_requested{false};
void request_stop(int) noexcept { stop_requested.store(true); }

struct NodeEndpoint { NodeId id{0}; TcpEndpoint endpoint; };

[[noreturn]] void usage_error(const std::string& message) {
    throw std::invalid_argument(message +
        "\nUsage: dashboard_backend --bind <host:port> --node <id=host:port>...");
}

std::uint16_t parse_port(const std::string& value) {
    std::size_t position = 0;
    const auto port = std::stoul(value, &position);
    if (position != value.size() || port > 65535) usage_error("invalid port");
    return static_cast<std::uint16_t>(port);
}

NodeId parse_id(const std::string& value) {
    std::size_t position = 0;
    const auto id = std::stoul(value, &position);
    if (position != value.size()) usage_error("invalid node id");
    return static_cast<NodeId>(id);
}

TcpEndpoint parse_endpoint(const std::string& value) {
    const auto separator = value.rfind(':');
    if (separator == std::string::npos || separator == 0 || separator + 1 == value.size()) {
        usage_error("invalid endpoint: " + value);
    }
    return {.host = value.substr(0, separator), .port = parse_port(value.substr(separator + 1))};
}

std::vector<NodeEndpoint> parse_arguments(int argc, char* argv[], TcpEndpoint& bind) {
    std::vector<NodeEndpoint> nodes;
    bool has_bind = false;
    for (int index = 1; index < argc; ++index) {
        const std::string option = argv[index];
        if (option == "--help") {
            std::cout << "Usage: dashboard_backend --bind <host:port> --node <id=host:port>...\n";
            std::exit(0);
        }
        if (index + 1 >= argc) usage_error("missing value for " + option);
        const std::string value = argv[++index];
        if (option == "--bind") {
            bind = parse_endpoint(value);
            has_bind = true;
        } else if (option == "--node") {
            const auto separator = value.find('=');
            if (separator == std::string::npos || separator == 0) usage_error("invalid node");
            nodes.push_back({parse_id(value.substr(0, separator)), parse_endpoint(value.substr(separator + 1))});
        } else {
            usage_error("unknown option: " + option);
        }
    }
    if (!has_bind || nodes.empty()) usage_error("--bind and at least one --node are required");
    return nodes;
}

class SocketGuard {
public:
    explicit SocketGuard(int fd) noexcept : fd_(fd) {}
    ~SocketGuard() { if (fd_ >= 0) ::close(fd_); }
    int get() const noexcept { return fd_; }
private:
    int fd_;
};

class DashboardMetrics final {
public:
    void record_request(int status, std::chrono::microseconds duration) noexcept {
        request_count_.fetch_add(1, std::memory_order_relaxed);
        if (status >= 400) error_count_.fetch_add(1, std::memory_order_relaxed);
        total_request_us_.fetch_add(duration.count(), std::memory_order_relaxed);
        update_max(max_request_us_, duration.count());
    }

    void record_node_poll(bool success, std::chrono::microseconds duration) noexcept {
        node_poll_count_.fetch_add(1, std::memory_order_relaxed);
        if (!success) node_poll_failures_.fetch_add(1, std::memory_order_relaxed);
        total_poll_us_.fetch_add(duration.count(), std::memory_order_relaxed);
        update_max(max_poll_us_, duration.count());
    }

    std::string json() const {
        const auto requests = request_count_.load(std::memory_order_relaxed);
        const auto polls = node_poll_count_.load(std::memory_order_relaxed);
        std::ostringstream body;
        body << "{\"requests_total\":" << requests
             << ",\"errors_total\":" << error_count_.load(std::memory_order_relaxed)
             << ",\"request_latency_us_avg\":" << average(total_request_us_, requests)
             << ",\"request_latency_us_max\":" << max_request_us_.load(std::memory_order_relaxed)
             << ",\"node_polls_total\":" << polls
             << ",\"node_poll_failures\":" << node_poll_failures_.load(std::memory_order_relaxed)
             << ",\"node_poll_latency_us_avg\":" << average(total_poll_us_, polls)
             << ",\"node_poll_latency_us_max\":" << max_poll_us_.load(std::memory_order_relaxed)
             << '}';
        return body.str();
    }

private:
    static void update_max(std::atomic<std::int64_t>& target, std::int64_t value) noexcept {
        auto current = target.load(std::memory_order_relaxed);
        while (current < value && !target.compare_exchange_weak(
            current, value, std::memory_order_relaxed, std::memory_order_relaxed)) {
        }
    }

    static std::int64_t average(const std::atomic<std::int64_t>& total, std::int64_t count) noexcept {
        return count == 0 ? 0 : total.load(std::memory_order_relaxed) / count;
    }

    std::atomic<std::int64_t> request_count_{0};
    std::atomic<std::int64_t> error_count_{0};
    std::atomic<std::int64_t> total_request_us_{0};
    std::atomic<std::int64_t> max_request_us_{0};
    std::atomic<std::int64_t> node_poll_count_{0};
    std::atomic<std::int64_t> node_poll_failures_{0};
    std::atomic<std::int64_t> total_poll_us_{0};
    std::atomic<std::int64_t> max_poll_us_{0};
};

std::optional<std::string> fetch_status(const NodeEndpoint& node, DashboardMetrics& metrics) {
    const auto started = std::chrono::steady_clock::now();
    const auto record_failure = [&metrics, started]() {
        metrics.record_node_poll(false,
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started));
    };
    SocketGuard socket(::socket(AF_INET, SOCK_STREAM, 0));
    if (socket.get() < 0) { record_failure(); return std::nullopt; }
    timeval timeout{0, 200000};
    ::setsockopt(socket.get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    ::setsockopt(socket.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(node.endpoint.port);
    if (::inet_pton(AF_INET, node.endpoint.host.c_str(), &address.sin_addr) != 1) {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* resolved = nullptr;
        const auto service = std::to_string(node.endpoint.port);
        const auto result = ::getaddrinfo(node.endpoint.host.c_str(), service.c_str(), &hints, &resolved);
        if (result != 0 || resolved == nullptr) {
            if (resolved != nullptr) ::freeaddrinfo(resolved);
            record_failure();
            return std::nullopt;
        }
        address = *reinterpret_cast<const sockaddr_in*>(resolved->ai_addr);
        ::freeaddrinfo(resolved);
    }
    if (::connect(socket.get(), reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
        record_failure();
        return std::nullopt;
    }
    const std::string request = "GET /status HTTP/1.1\r\nHost: dashboard\r\nConnection: close\r\n\r\n";
    if (::send(socket.get(), request.data(), request.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(request.size())) {
        record_failure();
        return std::nullopt;
    }
    std::string response;
    char buffer[2048];
    ssize_t received = 0;
    while ((received = ::recv(socket.get(), buffer, sizeof(buffer), 0)) > 0) response.append(buffer, received);
    const auto separator = response.find("\r\n\r\n");
    if (separator == std::string::npos) { record_failure(); return std::nullopt; }
    metrics.record_node_poll(true,
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started));
    return response.substr(separator + 4);
}

HttpResponse cluster_status(const std::vector<NodeEndpoint>& nodes, DashboardMetrics& metrics) {
    std::ostringstream body;
    body << "{\"leader_id\":";
    std::optional<NodeId> leader_id;
    std::vector<std::pair<NodeEndpoint, std::optional<std::string>>> statuses;
    for (const auto& node : nodes) {
        auto status = fetch_status(node, metrics);
        if (status.has_value() && status->find("\"role\":\"Leader\"") != std::string::npos) {
            if (!leader_id.has_value()) leader_id = node.id;
        }
        statuses.emplace_back(node, std::move(status));
    }
    if (leader_id.has_value()) body << leader_id.value();
    else body << "null";
    body << ",\"nodes\":[";
    for (std::size_t index = 0; index < statuses.size(); ++index) {
        if (index != 0) body << ',';
        const auto& [node, status] = statuses[index];
        body << "{\"node_id\":" << node.id << ",\"healthy\":"
             << (status.has_value() ? "true" : "false") << ",\"status\":"
             << (status.has_value() ? status.value() : "null") << '}';
    }
    body << "]}";
    return {.status = 200, .body = body.str()};
}

bool send_stream_data(int fd, const std::string& data) noexcept {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const auto count = ::send(fd, data.data() + offset, data.size() - offset, MSG_NOSIGNAL);
        if (count <= 0) return false;
        offset += static_cast<std::size_t>(count);
    }
    return true;
}

void stream_events(int fd, const HttpRequest&, const std::atomic<bool>& running,
                   const std::vector<NodeEndpoint>& nodes, DashboardMetrics& metrics) {
    const std::string headers =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/event-stream\r\n"
        "Cache-Control: no-cache\r\n"
        "Connection: keep-alive\r\n"
        "X-Accel-Buffering: no\r\n\r\n";
    if (!send_stream_data(fd, headers)) return;

    while (running.load()) {
        const auto cluster = cluster_status(nodes, metrics);
        const auto payload = "{\"cluster\":" + cluster.body +
            ",\"metrics\":" + metrics.json() + "}";
        if (!send_stream_data(fd, "event: snapshot\ndata: " + payload + "\n\n")) return;
        if (!send_stream_data(fd, ": heartbeat\n\n")) return;
        std::this_thread::sleep_for(std::chrono::seconds{2});
    }
}

} // namespace

int main(int argc, char* argv[]) {
    try {
        TcpEndpoint bind;
        const auto nodes = parse_arguments(argc, argv, bind);
        DashboardMetrics metrics;
        std::signal(SIGINT, request_stop);
        std::signal(SIGTERM, request_stop);
        HttpServer server(bind.host, bind.port, [&](const HttpRequest& request) {
            const auto started = std::chrono::steady_clock::now();
            HttpResponse response;
            if (request.method == "GET" && request.target == "/health") {
                response = {.status = 200, .body = "{\"status\":\"ok\"}"};
            } else if (request.method == "GET" && request.target == "/api/cluster") {
                response = cluster_status(nodes, metrics);
            } else if (request.method == "GET" && request.target == "/api/metrics") {
                response = {.status = 200, .body = metrics.json()};
            } else {
                response = {.status = 404, .body = "{\"error\":\"not_found\"}"};
            }
            metrics.record_request(response.status,
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started));
            return response;
        }, [&](int fd, const HttpRequest& request, const std::atomic<bool>& running) {
            const auto started = std::chrono::steady_clock::now();
            stream_events(fd, request, running, nodes, metrics);
            metrics.record_request(200,
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started));
        });
        server.start();
        std::cout << "dashboard_backend listening on " << bind.host << ':' << server.port() << std::endl;
        while (!stop_requested.load()) std::this_thread::sleep_for(std::chrono::milliseconds{50});
        server.stop();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "dashboard_backend: " << error.what() << std::endl;
        return 1;
    }
}
