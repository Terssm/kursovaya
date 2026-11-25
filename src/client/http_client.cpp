#include "client/http_client.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <atomic>

namespace raftkv {
namespace {

class SocketGuard {
public:
    explicit SocketGuard(int fd) noexcept : fd_(fd) {}
    ~SocketGuard() { if (fd_ >= 0) ::close(fd_); }
    int get() const noexcept { return fd_; }
private:
    int fd_;
};

std::string escape_json(const std::string& value) {
    std::string result;
    for (const char character : value) {
        if (character == '"' || character == '\\') result.push_back('\\');
        if (character == '\n') result += "\\n";
        else result.push_back(character);
    }
    return result;
}

std::string transaction_json(const std::vector<TransactionOperation>& operations) {
    std::string body = "{\"operations\":[";
    for (std::size_t index = 0; index < operations.size(); ++index) {
        if (index != 0) body += ',';
        const auto& operation = operations[index];
        body += "{\"type\":\"";
        body += operation.type == CommandType::Delete ? "delete" : "put";
        body += "\",\"key\":\"" + escape_json(operation.key) +
            "\",\"expected\":\"" + escape_json(operation.expected_value) + "\"";
        if (operation.type != CommandType::Delete) {
            body += ",\"value\":\"" + escape_json(operation.value) + "\"";
        }
        body += '}';
    }
    return body + "]}";
}

void send_all(int fd, const std::string& value) {
    std::size_t offset = 0;
    while (offset < value.size()) {
        const auto sent = ::send(fd, value.data() + offset, value.size() - offset, MSG_NOSIGNAL);
        if (sent <= 0) throw TransportError(std::strerror(errno));
        offset += static_cast<std::size_t>(sent);
    }
}

std::optional<std::string> json_field(const std::string& body, const std::string& field) {
    const auto marker = "\"" + field + "\":\"";
    const auto begin = body.find(marker);
    if (begin == std::string::npos) return std::nullopt;
    const auto value_begin = begin + marker.size();
    const auto value_end = body.find('"', value_begin);
    if (value_end == std::string::npos) return std::nullopt;
    return body.substr(value_begin, value_end - value_begin);
}

std::optional<NodeId> header_node_id(const std::string& response, const std::string& name) {
    std::istringstream lines(response);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto separator = line.find(':');
        if (separator == std::string::npos) continue;
        auto header_name = line.substr(0, separator);
        std::transform(header_name.begin(), header_name.end(), header_name.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        auto expected_name = name;
        std::transform(expected_name.begin(), expected_name.end(), expected_name.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (header_name != expected_name) continue;
        try { return static_cast<NodeId>(std::stoul(line.substr(separator + 1))); }
        catch (const std::exception&) { return std::nullopt; }
    }
    return std::nullopt;
}

} // namespace

HttpClient::HttpClient(std::vector<NodeId> nodes, std::map<NodeId, TcpEndpoint> endpoints,
                       ClientOptions options)
    : nodes_(std::move(nodes)), endpoints_(std::move(endpoints)), options_(options) {
    static std::atomic<std::uint64_t> client_counter{1};
    client_id_ = "http-client-" + std::to_string(client_counter.fetch_add(1));
}

std::vector<NodeId> HttpClient::attempt_order() const {
    std::vector<NodeId> result;
    if (leader_hint_.has_value() && endpoints_.contains(*leader_hint_)) result.push_back(*leader_hint_);
    for (const auto node : nodes_) {
        if (std::find(result.begin(), result.end(), node) == result.end()) result.push_back(node);
    }
    return result;
}

HttpClient::Response HttpClient::request(NodeId node, const std::string& method,
                                          const std::string& target, const std::string& body,
                                          const RequestIdentity& identity) const {
    const auto endpoint = endpoints_.find(node);
    if (endpoint == endpoints_.end()) throw TransportError("unknown HTTP node");
    SocketGuard socket(::socket(AF_INET, SOCK_STREAM, 0));
    if (socket.get() < 0) throw TransportError(std::strerror(errno));
    timeval timeout{static_cast<long>(options_.timeout.count() / 1000),
                    static_cast<long>((options_.timeout.count() % 1000) * 1000)};
    ::setsockopt(socket.get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    ::setsockopt(socket.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(endpoint->second.port);
    if (::inet_pton(AF_INET, endpoint->second.host.c_str(), &address.sin_addr) != 1 ||
        ::connect(socket.get(), reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
        throw TransportError(std::strerror(errno));
    }
    std::ostringstream request_data;
    request_data << method << ' ' << target << " HTTP/1.1\r\nHost: raftkv\r\n"
                 << "X-Client-Id: " << identity.client_id << "\r\n"
                 << "X-Request-Id: " << identity.request_id << "\r\n"
                 << "Content-Type: application/json\r\nContent-Length: " << body.size()
                 << "\r\nConnection: close\r\n\r\n" << body;
    const auto wire = request_data.str();
    send_all(socket.get(), wire);
    std::string response;
    std::array<char, 4096> buffer{};
    ssize_t received = 0;
    while ((received = ::recv(socket.get(), buffer.data(), buffer.size(), 0)) > 0) {
        response.append(buffer.data(), static_cast<std::size_t>(received));
    }
    if (response.empty()) throw TransportError("empty HTTP response");
    std::istringstream headers(response);
    std::string version;
    int status = 0;
    if (!(headers >> version >> status)) throw TransportError("invalid HTTP response");
    const auto separator = response.find("\r\n\r\n");
    return {.status = status,
            .body = separator == std::string::npos ? "" : response.substr(separator + 4),
            .leader_id = header_node_id(response, "X-Raft-Leader")};
}

bool HttpClient::retryable(int status) const noexcept {
    return status == 503 || status == 502 || status == 504;
}

void HttpClient::remember_leader(NodeId node) { leader_hint_ = node; }

RequestIdentity HttpClient::next_identity() {
    return {.client_id = client_id_, .request_id = std::to_string(next_request_id_++)};
}

WriteResult HttpClient::put(std::string key, std::string value) {
    const auto identity = next_identity();
    WriteResult result{.error = ServiceError::Timeout};
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        for (const auto node : attempt_order()) {
            try {
                const auto response = request(node, "PUT", "/kv/" + key,
                    "{\"value\":\"" + escape_json(value) + "\"}", identity);
                if (response.leader_id.has_value()) remember_leader(response.leader_id.value());
                if (response.status == 200) { remember_leader(node); return {.error = ServiceError::None}; }
                if (!retryable(response.status)) return {.error = response.status == 409 ? ServiceError::Conflict : ServiceError::NotLeader};
            } catch (const TransportError&) { result.error = ServiceError::Timeout; }
        }
        if (options_.backoff > std::chrono::milliseconds::zero()) std::this_thread::sleep_for(options_.backoff);
    }
    return result;
}

WriteResult HttpClient::erase(std::string key) {
    const auto identity = next_identity();
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        for (const auto node : attempt_order()) {
            try {
                const auto response = request(node, "DELETE", "/kv/" + key, "", identity);
                if (response.leader_id.has_value()) remember_leader(response.leader_id.value());
                if (response.status == 200) { remember_leader(node); return {.error = ServiceError::None}; }
                if (!retryable(response.status)) return {.error = ServiceError::NotLeader};
            } catch (const TransportError&) {}
        }
    }
    return {.error = ServiceError::Timeout};
}

WriteResult HttpClient::compare_and_set(std::string key, std::string expected_value, std::string new_value) {
    const auto identity = next_identity();
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        for (const auto node : attempt_order()) {
            try {
                const auto response = request(node, "POST", "/kv/" + key + "/cas",
                    "{\"expected\":\"" + escape_json(expected_value) + "\",\"value\":\"" + escape_json(new_value) + "\"}", identity);
                if (response.leader_id.has_value()) remember_leader(response.leader_id.value());
                if (response.status == 200) { remember_leader(node); return {.error = ServiceError::None}; }
                if (response.status == 409) return {.error = ServiceError::Conflict};
                if (!retryable(response.status)) return {.error = ServiceError::NotLeader};
            } catch (const TransportError&) {}
        }
    }
    return {.error = ServiceError::Timeout};
}

WriteResult HttpClient::commit_transaction(const std::vector<TransactionOperation>& operations) {
    const auto identity = next_identity();
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        for (const auto node : attempt_order()) {
            try {
                const auto response = request(node, "POST", "/transactions/commit", transaction_json(operations), identity);
                if (response.leader_id.has_value()) remember_leader(response.leader_id.value());
                if (response.status == 200) { remember_leader(node); return {.error = ServiceError::None}; }
                if (response.status == 409) return {.error = ServiceError::Conflict};
                if (!retryable(response.status)) return {.error = ServiceError::NotLeader};
            } catch (const TransportError&) {}
        }
        if (options_.backoff > std::chrono::milliseconds::zero()) std::this_thread::sleep_for(options_.backoff);
    }
    return {.error = ServiceError::Timeout};
}

ReadResult HttpClient::get(const std::string& key) {
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        for (const auto node : attempt_order()) {
            try {
                const auto response = request(node, "GET", "/kv/" + key, "", {});
                if (response.leader_id.has_value()) remember_leader(response.leader_id.value());
                if (response.status == 200) {
                    remember_leader(node);
                    return {.error = ServiceError::None, .value = json_field(response.body, "value")};
                }
                if (response.status == 404) return {.error = ServiceError::None, .value = std::nullopt};
                if (!retryable(response.status)) return {.error = ServiceError::NotLeader, .value = std::nullopt};
            } catch (const TransportError&) {}
        }
    }
    return {.error = ServiceError::Timeout, .value = std::nullopt};
}

std::optional<NodeId> HttpClient::leader_hint() const noexcept { return leader_hint_; }

ReadResult HttpTransaction::read(const std::string& key) {
    if (!active_) return {.error = ServiceError::Conflict, .value = std::nullopt};
    const auto result = client_.get(key);
    if (!result.ok()) return result;
    expected_values_.try_emplace(key, result.value.value_or(""));
    return result;
}

void HttpTransaction::write(std::string key, std::string value) {
    if (!active_) return;
    if (!expected_values_.contains(key)) {
        const auto result = read(key);
        if (!result.ok()) {
            pending_error_ = result.error;
            return;
        }
    }
    const auto expected = expected_values_.at(key);
    operations_.push_back({CommandType::Put, std::move(key), std::move(value), expected});
}

void HttpTransaction::erase(std::string key) {
    if (!active_) return;
    if (!expected_values_.contains(key)) {
        const auto result = read(key);
        if (!result.ok()) {
            pending_error_ = result.error;
            return;
        }
    }
    const auto expected = expected_values_.at(key);
    operations_.push_back({CommandType::Delete, std::move(key), {}, expected});
}

WriteResult HttpTransaction::commit() {
    if (!active_) return {.error = ServiceError::Conflict};
    active_ = false;
    if (pending_error_.has_value()) return {.error = pending_error_.value()};
    return client_.commit_transaction(operations_);
}

void HttpTransaction::abort() noexcept {
    active_ = false;
    operations_.clear();
    expected_values_.clear();
    pending_error_.reset();
}

} // namespace raftkv
