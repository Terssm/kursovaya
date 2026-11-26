#include "client/http_client.hpp"
#include "serialization/json.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <atomic>
#include <random>
#include <limits>

namespace raftkv {
namespace {

constexpr std::size_t kMaxHttpResponseSize = 16U * 1024U * 1024U;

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
        switch (character) {
        case '"': result += "\\\""; break;
        case '\\': result += "\\\\"; break;
        case '\b': result += "\\b"; break;
        case '\f': result += "\\f"; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        case '\t': result += "\\t"; break;
        default:
            if (static_cast<unsigned char>(character) < 0x20) {
                constexpr char digits[] = "0123456789abcdef";
                const auto byte = static_cast<unsigned char>(character);
                result += "\\u00";
                result.push_back(digits[byte >> 4]);
                result.push_back(digits[byte & 0x0f]);
            } else {
                result.push_back(character);
            }
        }
    }
    return result;
}

std::string encode_path_segment(const std::string& value) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string result;
    for (const unsigned char character : value) {
        if ((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
            (character >= '0' && character <= '9') || character == '-' || character == '_' ||
            character == '.' || character == '~') {
            result.push_back(static_cast<char>(character));
        } else {
            result.push_back('%');
            result.push_back(hex[character >> 4]);
            result.push_back(hex[character & 0x0f]);
        }
    }
    return result;
}

std::string transaction_json(const std::vector<TransactionOperation>& operations,
                             const std::map<std::string, std::pair<bool, std::string>>& read_set = {}) {
    std::string body = "{\"operations\":[";
    for (std::size_t index = 0; index < operations.size(); ++index) {
        if (index != 0) body += ',';
        const auto& operation = operations[index];
        body += "{\"type\":\"";
        body += operation.type == CommandType::Delete ? "delete" : "put";
        body += "\",\"key\":\"" + escape_json(operation.key) +
            "\",\"expected\":\"" + escape_json(operation.expected_value) +
            "\",\"present\":" + std::string(operation.expected_present ? "true" : "false");
        if (operation.type != CommandType::Delete) {
            body += ",\"value\":\"" + escape_json(operation.value) + "\"";
        }
        body += '}';
    }
    body += "],\"read_set\":[";
    std::size_t index = 0;
    for (const auto& [key, expected] : read_set) {
        if (index++ != 0) body += ',';
        body += "{\"key\":\"" + escape_json(key) + "\",\"expected\":\"" +
            escape_json(expected.second) + "\",\"present\":" +
            std::string(expected.first ? "true" : "false") + "}";
    }
    return body + "]}";
}

using Deadline = std::chrono::steady_clock::time_point;

void wait_for_io(int fd, short events, Deadline deadline) {
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now()).count();
    if (remaining <= 0) throw TransportError("HTTP deadline expired");
    pollfd descriptor{fd, events, 0};
    const auto result = ::poll(&descriptor, 1, static_cast<int>(std::min<std::int64_t>(remaining, 60000)));
    if (result <= 0) throw TransportError(result == 0 ? "HTTP deadline expired" : std::strerror(errno));
    if ((descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) throw TransportError("HTTP socket closed");
}

void wait_for_read(int fd, Deadline deadline) {
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now()).count();
    if (remaining <= 0) throw TransportError("HTTP deadline expired");
    pollfd descriptor{fd, POLLIN, 0};
    const auto result = ::poll(&descriptor, 1, static_cast<int>(std::min<std::int64_t>(remaining, 60000)));
    if (result <= 0) throw TransportError(result == 0 ? "HTTP deadline expired" : std::strerror(errno));
    if ((descriptor.revents & (POLLERR | POLLNVAL)) != 0) throw TransportError("HTTP socket closed");
}

void send_all(int fd, const std::string& value, Deadline deadline) {
    std::size_t offset = 0;
    while (offset < value.size()) {
        wait_for_io(fd, POLLOUT, deadline);
        const auto sent = ::send(fd, value.data() + offset, value.size() - offset, MSG_NOSIGNAL);
        if (sent <= 0) throw TransportError(std::strerror(errno));
        offset += static_cast<std::size_t>(sent);
    }
}

std::optional<std::string> json_field(const std::string& body, const std::string& field) {
    const auto parsed = json::parse(body);
    if (!parsed || !parsed->is_object()) return std::nullopt;
    const auto field_value = parsed->object()->find(field);
    if (field_value == parsed->object()->end() || !field_value->second.is_string()) return std::nullopt;
    return *field_value->second.string();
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

std::optional<LogIndex> response_index(const std::string& body) {
    const auto parsed = json::parse(body);
    if (!parsed || !parsed->is_object() || parsed->object()->size() != 1) return std::nullopt;
    const auto field = parsed->object()->find("index");
    if (field == parsed->object()->end() || !field->second.is_number()) return std::nullopt;
    const auto value = *field->second.number();
    return value == 0 ? std::nullopt : std::optional<LogIndex>{value};
}

std::optional<std::size_t> response_content_length(const std::string& response) {
    const auto separator = response.find("\r\n\r\n");
    if (separator == std::string::npos) return std::nullopt;
    std::istringstream headers(response.substr(0, separator));
    std::string line;
    std::optional<std::size_t> result;
    while (std::getline(headers, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        auto name = line.substr(0, colon);
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char value) {
            return static_cast<char>(std::tolower(value));
        });
        if (name != "content-length") continue;
        try {
            std::size_t consumed = 0;
            const auto raw = line.substr(colon + 1);
            const auto first = raw.find_first_not_of(" \t");
            if (first == std::string::npos) return std::nullopt;
            const auto last = raw.find_last_not_of(" \t");
            const auto value_text = raw.substr(first, last - first + 1);
            if (value_text.empty() || value_text.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
            const auto value = std::stoull(value_text, &consumed);
            if (consumed != value_text.size()) return std::nullopt;
            if (value > std::numeric_limits<std::size_t>::max()) return std::nullopt;
            const auto parsed = static_cast<std::size_t>(value);
            if (result.has_value() && result.value() != parsed) return std::nullopt;
            result = parsed;
        } catch (const std::exception&) {
            return std::nullopt;
        }
    }
    return result;
}

} // namespace

HttpClient::HttpClient(std::vector<NodeId> nodes, std::map<NodeId, TcpEndpoint> endpoints,
                       ClientOptions options)
    : nodes_(std::move(nodes)), endpoints_(std::move(endpoints)), options_(options) {
    static std::atomic<std::uint64_t> client_counter{1};
    static const auto process_nonce = [] {
        std::random_device random;
        return (static_cast<std::uint64_t>(random()) << 32) ^ random();
    }();
    client_id_ = "http-client-" + std::to_string(process_nonce) +
        "-" + std::to_string(client_counter.fetch_add(1));
}

std::vector<NodeId> HttpClient::attempt_order() const {
    std::lock_guard lock(state_mutex_);
    std::vector<NodeId> result;
    if (leader_hint_.has_value() && endpoints_.contains(*leader_hint_)) result.push_back(*leader_hint_);
    for (const auto node : nodes_) {
        if (std::find(result.begin(), result.end(), node) == result.end()) result.push_back(node);
    }
    return result;
}

HttpClient::Response HttpClient::request(NodeId node, const std::string& method,
                                          const std::string& target, const std::string& body,
                                          const RequestIdentity& identity,
                                          std::chrono::steady_clock::time_point deadline) const {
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
    const auto flags = ::fcntl(socket.get(), F_GETFL, 0);
    if (flags < 0 || ::fcntl(socket.get(), F_SETFL, flags | O_NONBLOCK) < 0) {
        throw TransportError(std::strerror(errno));
    }
    if (::inet_pton(AF_INET, endpoint->second.host.c_str(), &address.sin_addr) != 1) {
        throw TransportError("invalid HTTP endpoint");
    }
    const auto connect_result = ::connect(socket.get(), reinterpret_cast<sockaddr*>(&address), sizeof(address));
    if (connect_result < 0 && errno != EINPROGRESS) {
        throw TransportError(std::strerror(errno));
    }
    if (connect_result < 0) wait_for_io(socket.get(), POLLOUT, deadline);
    int socket_error = 0;
    socklen_t socket_error_size = sizeof(socket_error);
    if (::getsockopt(socket.get(), SOL_SOCKET, SO_ERROR, &socket_error, &socket_error_size) != 0 || socket_error != 0) {
        throw TransportError(socket_error == 0 ? std::strerror(errno) : std::strerror(socket_error));
    }
    ::fcntl(socket.get(), F_SETFL, flags);
    std::ostringstream request_data;
    request_data << method << ' ' << target << " HTTP/1.1\r\nHost: raftkv\r\n"
                 << "X-Client-Id: " << identity.client_id << "\r\n"
                 << "X-Request-Id: " << identity.request_id << "\r\n"
                 << "Content-Type: application/json\r\nContent-Length: " << body.size()
                 << "\r\nConnection: close\r\n\r\n" << body;
    const auto wire = request_data.str();
    send_all(socket.get(), wire, deadline);
    std::string response;
    std::array<char, 4096> buffer{};
    ssize_t received = 0;
    while (true) {
        wait_for_read(socket.get(), deadline);
        received = ::recv(socket.get(), buffer.data(), buffer.size(), 0);
        if (received <= 0) break;
        response.append(buffer.data(), static_cast<std::size_t>(received));
        if (response.size() > kMaxHttpResponseSize) throw TransportError("HTTP response is too large");
    }
    if (response.empty()) throw TransportError("empty HTTP response");
    std::istringstream headers(response);
    std::string version;
    int status = 0;
    if (!(headers >> version >> status)) throw TransportError("invalid HTTP response");
    const auto separator = response.find("\r\n\r\n");
    if (separator == std::string::npos) throw TransportError("invalid HTTP framing");
    const auto response_body = response.substr(separator + 4);
    const auto content_length = response_content_length(response);
    if (!content_length.has_value() || content_length.value() != response_body.size()) {
        throw TransportError("invalid HTTP content length");
    }
    return {.status = status,
            .body = response_body,
            .leader_id = header_node_id(response, "X-Raft-Leader")};
}

bool HttpClient::retryable(int status) const noexcept {
    return status == 503 || status == 502 || status == 504;
}

ServiceError response_error(int status) {
    if (status == 400) return ServiceError::InvalidRequest;
    if (status == 409) return ServiceError::Conflict;
    return ServiceError::NotLeader;
}

void HttpClient::remember_leader(NodeId node) {
    std::lock_guard lock(state_mutex_);
    leader_hint_ = node;
}

RequestIdentity HttpClient::next_identity() {
    std::lock_guard lock(state_mutex_);
    return {.client_id = client_id_, .request_id = std::to_string(next_request_id_++)};
}

bool HttpClient::deadline_expired(std::chrono::steady_clock::time_point started) const noexcept {
    return std::chrono::steady_clock::now() - started >= options_.timeout;
}

void sleep_backoff(std::chrono::milliseconds backoff, std::chrono::steady_clock::time_point deadline) {
    if (backoff <= std::chrono::milliseconds::zero()) return;
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    if (remaining > std::chrono::milliseconds::zero()) std::this_thread::sleep_for(std::min(backoff, remaining));
}

WriteResult HttpClient::put(std::string key, std::string value) {
    return put_with_identity(std::move(key), std::move(value), next_identity());
}

WriteResult HttpClient::put_with_identity(std::string key, std::string value, RequestIdentity identity) {
    const auto started = std::chrono::steady_clock::now();
    WriteResult result{.error = ServiceError::Timeout};
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        if (deadline_expired(started)) return result;
        for (const auto node : attempt_order()) {
            if (deadline_expired(started)) return result;
            try {
                const auto response = request(node, "PUT", "/kv/" + encode_path_segment(key),
                    "{\"value\":\"" + escape_json(value) + "\"}", identity,
                    started + options_.timeout);
                if (response.leader_id.has_value()) remember_leader(response.leader_id.value());
                if (response.status == 200) {
                    const auto index = response_index(response.body);
                    if (!index.has_value()) return {.error = ServiceError::InvalidRequest};
                    remember_leader(node); return {.error = ServiceError::None, .index = index.value()};
                }
                if (!retryable(response.status)) return {.error = response_error(response.status)};
            } catch (const TransportError&) { result.error = ServiceError::Timeout; }
        }
        sleep_backoff(options_.backoff, started + options_.timeout);
    }
    return result;
}

WriteResult HttpClient::erase(std::string key) {
    const auto started = std::chrono::steady_clock::now();
    const auto identity = next_identity();
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        if (deadline_expired(started)) return {.error = ServiceError::Timeout};
        for (const auto node : attempt_order()) {
            if (deadline_expired(started)) return {.error = ServiceError::Timeout};
            try {
                const auto response = request(node, "DELETE", "/kv/" + encode_path_segment(key), "", identity,
                    started + options_.timeout);
                if (response.leader_id.has_value()) remember_leader(response.leader_id.value());
                if (response.status == 200) {
                    const auto index = response_index(response.body);
                    if (!index.has_value()) return {.error = ServiceError::InvalidRequest};
                    remember_leader(node); return {.error = ServiceError::None, .index = index.value()};
                }
                if (!retryable(response.status)) return {.error = response_error(response.status)};
            } catch (const TransportError&) {}
        }
        sleep_backoff(options_.backoff, started + options_.timeout);
    }
    return {.error = ServiceError::Timeout};
}

WriteResult HttpClient::compare_and_set(std::string key, std::string expected_value, std::string new_value) {
    return compare_and_set_with_presence(std::move(key), std::move(expected_value),
        std::move(new_value), true);
}

WriteResult HttpClient::compare_and_set_with_presence(std::string key, std::string expected_value,
                                                      std::string new_value, bool expected_present) {
    const auto identity = next_identity();
    const auto started = std::chrono::steady_clock::now();
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts && !deadline_expired(started); ++attempt) {
        for (const auto node : attempt_order()) {
            if (deadline_expired(started)) return {.error = ServiceError::Timeout};
            try {
                const auto body = "{\"expected\":\"" + escape_json(expected_value) +
                    "\",\"value\":\"" + escape_json(new_value) +
                    "\",\"present\":" + (expected_present ? "true" : "false") + "}";
                const auto response = request(node, "POST", "/kv/" + encode_path_segment(key) + "/cas", body, identity,
                    started + options_.timeout);
                if (response.leader_id.has_value()) remember_leader(response.leader_id.value());
                if (response.status == 200) {
                    const auto index = response_index(response.body);
                    if (index.has_value()) {
                        remember_leader(node);
                        return {.error = ServiceError::None, .index = index.value()};
                    }
                    return
                        WriteResult{.error = ServiceError::InvalidRequest};
                }
                if (response.status == 409) return {.error = ServiceError::Conflict};
                if (!retryable(response.status)) return {.error = response_error(response.status)};
            } catch (const TransportError&) {}
        }
        sleep_backoff(options_.backoff, started + options_.timeout);
    }
    return {.error = ServiceError::Timeout};
}

WriteResult HttpClient::compare_and_set_with_identity(std::string key, std::string expected_value,
                                                      std::string new_value, RequestIdentity identity) {
    const auto started = std::chrono::steady_clock::now();
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        if (deadline_expired(started)) return {.error = ServiceError::Timeout};
        for (const auto node : attempt_order()) {
            if (deadline_expired(started)) return {.error = ServiceError::Timeout};
            try {
                const auto response = request(node, "POST", "/kv/" + encode_path_segment(key) + "/cas",
                    "{\"expected\":\"" + escape_json(expected_value) + "\",\"value\":\"" + escape_json(new_value) + "\"}", identity,
                    started + options_.timeout);
                if (response.leader_id.has_value()) remember_leader(response.leader_id.value());
                if (response.status == 200) {
                    const auto index = response_index(response.body);
                    if (!index.has_value()) return {.error = ServiceError::InvalidRequest};
                    remember_leader(node); return {.error = ServiceError::None, .index = index.value()};
                }
                if (response.status == 409) return {.error = ServiceError::Conflict};
                if (!retryable(response.status)) return {.error = response_error(response.status)};
            } catch (const TransportError&) {}
        }
        sleep_backoff(options_.backoff, started + options_.timeout);
    }
    return {.error = ServiceError::Timeout};
}

WriteResult HttpClient::commit_transaction(const std::vector<TransactionOperation>& operations) {
    return commit_transaction_with_read_set(operations, {});
}

WriteResult HttpClient::commit_transaction_with_read_set(const std::vector<TransactionOperation>& operations,
                                                          const std::vector<TransactionOperation>& read_set) {
    const auto started = std::chrono::steady_clock::now();
    const auto identity = next_identity();
    std::map<std::string, std::pair<bool, std::string>> dependencies;
    for (const auto& dependency : read_set) {
        dependencies[dependency.key] = {dependency.expected_present, dependency.expected_value};
    }
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        if (deadline_expired(started)) return {.error = ServiceError::Timeout};
        for (const auto node : attempt_order()) {
            if (deadline_expired(started)) return {.error = ServiceError::Timeout};
            try {
                const auto response = request(node, "POST", "/transactions/commit",
                    transaction_json(operations, dependencies), identity, started + options_.timeout);
                if (response.status == 200) {
                    const auto index = response_index(response.body);
                    if (!index.has_value()) return {.error = ServiceError::InvalidRequest};
                    remember_leader(node);
                    return {.error = ServiceError::None, .index = index.value()};
                }
                if (response.status == 409) return {.error = ServiceError::Conflict};
                if (!retryable(response.status)) return {.error = ServiceError::NotLeader};
            } catch (const TransportError&) {}
            sleep_backoff(options_.backoff, started + options_.timeout);
        }
    }
    return {.error = ServiceError::Timeout};
}

WriteResult HttpClient::commit_transaction_with_identity(const std::vector<TransactionOperation>& operations,
                                                         RequestIdentity identity) {
    const auto started = std::chrono::steady_clock::now();
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        if (deadline_expired(started)) return {.error = ServiceError::Timeout};
        for (const auto node : attempt_order()) {
            if (deadline_expired(started)) return {.error = ServiceError::Timeout};
            try {
                const auto response = request(node, "POST", "/transactions/commit", transaction_json(operations), identity,
                    started + options_.timeout);
                if (response.leader_id.has_value()) remember_leader(response.leader_id.value());
                if (response.status == 200) {
                    const auto index = response_index(response.body);
                    if (!index.has_value()) return {.error = ServiceError::InvalidRequest};
                    remember_leader(node); return {.error = ServiceError::None, .index = index.value()};
                }
                if (response.status == 409) return {.error = ServiceError::Conflict};
                if (!retryable(response.status)) return {.error = response_error(response.status)};
            } catch (const TransportError&) {}
        }
        sleep_backoff(options_.backoff, started + options_.timeout);
    }
    return {.error = ServiceError::Timeout};
}

ReadResult HttpClient::get(const std::string& key) {
    const auto started = std::chrono::steady_clock::now();
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        if (deadline_expired(started)) return {.error = ServiceError::Timeout, .value = std::nullopt};
        for (const auto node : attempt_order()) {
            if (deadline_expired(started)) return {.error = ServiceError::Timeout, .value = std::nullopt};
            try {
                const auto response = request(node, "GET", "/kv/" + encode_path_segment(key), "", {},
                    started + options_.timeout);
                if (response.leader_id.has_value()) remember_leader(response.leader_id.value());
                if (response.status == 200) {
                    remember_leader(node);
                    const auto value = json_field(response.body, "value");
                    if (!value.has_value()) return {.error = ServiceError::InvalidRequest, .value = std::nullopt};
                    return {.error = ServiceError::None, .value = value};
                }
                if (response.status == 404) return {.error = ServiceError::None, .value = std::nullopt};
                if (!retryable(response.status)) return {.error = ServiceError::NotLeader, .value = std::nullopt};
            } catch (const TransportError&) {}
        }
    }
    return {.error = ServiceError::Timeout, .value = std::nullopt};
}

std::optional<NodeId> HttpClient::leader_hint() const noexcept {
    std::lock_guard lock(state_mutex_);
    return leader_hint_;
}

ReadResult HttpTransaction::read(const std::string& key) {
    if (!active_) return {.error = ServiceError::Conflict, .value = std::nullopt};
    const auto result = client_.get(key);
    if (!result.ok()) {
        pending_error_ = result.error;
        return result;
    }
    expected_values_.try_emplace(key,
        std::make_pair(result.value.has_value(), result.value.value_or("")));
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
        operations_.push_back({CommandType::Put, std::move(key), std::move(value),
                               expected.second, expected.first});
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
    operations_.push_back({CommandType::Delete, std::move(key), {}, expected.second, expected.first});
}

WriteResult HttpTransaction::commit() {
    if (!active_) return {.error = ServiceError::Conflict};
    active_ = false;
    if (pending_error_.has_value()) return {.error = pending_error_.value()};
    std::vector<TransactionOperation> read_set;
    for (const auto& [key, expected] : expected_values_) {
        read_set.push_back({CommandType::Put, key, {}, expected.second, expected.first});
    }
    return client_.commit_transaction_with_read_set(operations_, read_set);
}

void HttpTransaction::abort() noexcept {
    active_ = false;
    operations_.clear();
    expected_values_.clear();
    pending_error_.reset();
}

} // namespace raftkv
