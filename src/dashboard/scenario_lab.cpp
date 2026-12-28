#include "dashboard/scenario_lab.hpp"
#include "serialization/json.hpp"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <netdb.h>
#include <poll.h>

#include <fstream>
#include <algorithm>
#include <iomanip>
#include <sstream>
#include <thread>
#include <array>

namespace raftkv::dashboard {
namespace {
std::string quote(const std::string& value) {
    std::string out = "\"";
    for (char c : value) { if (c == '\\' || c == '"') out += '\\'; if (c == '\n') out += "\\n"; else out += c; }
    return out + '"';
}
std::string now() {
    const auto time = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::ostringstream out; out << std::put_time(std::gmtime(&time), "%Y-%m-%dT%H:%M:%SZ"); return out.str();
}
std::optional<std::uint64_t> number(const json::Value& value, const char* name) {
    if (!value.is_object()) return std::nullopt; const auto it = value.object()->find(name);
    if (it == value.object()->end() || !it->second.is_number()) return std::nullopt; return *it->second.number();
}
std::string json_string(const json::Value& value, const char* name) {
    if (!value.is_object()) return {};
    const auto it = value.object()->find(name);
    return it != value.object()->end() && it->second.is_string() ? *it->second.string() : std::string{};
}
std::string escape_json(const std::string& value) {
    std::string out;
    for (const char c : value) { if (c == '"' || c == '\\') out += '\\'; if (c == '\n') out += "\\n"; else out += c; }
    return out;
}
std::string encode_path(const std::string& value) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : value) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 0xf]; }
    }
    return out;
}
std::string decode_chunked(const std::string& body) {
    std::string result; std::size_t offset = 0;
    while (offset < body.size()) {
        const auto line_end = body.find("\r\n", offset); if (line_end == std::string::npos) return {};
        std::size_t size = 0; try { size = std::stoul(body.substr(offset, line_end - offset), nullptr, 16); } catch (...) { return {}; }
        offset = line_end + 2; if (size == 0) return result;
        if (offset + size + 2 > body.size()) return {};
        result.append(body, offset, size); offset += size;
        if (body.compare(offset, 2, "\r\n") != 0) return {}; offset += 2;
    }
    return result;
}
std::string response_body(const std::string& response) {
    const auto separator = response.find("\r\n\r\n");
    if (separator == std::string::npos) return {};
    const auto header_end = response.find("\r\n");
    const auto header_block = response.substr(header_end + 2, separator - header_end - 2);
    const auto body = response.substr(separator + 4);
    if (header_block.find("Transfer-Encoding: chunked") != std::string::npos || header_block.find("transfer-encoding: chunked") != std::string::npos) return decode_chunked(body);
    return body;
}
struct HttpResult { int status{0}; std::string body; std::uint64_t duration_ms{0}; std::string error; };
HttpResult http_request(const TcpEndpoint& endpoint, const std::string& method,
                        const std::string& path, const std::string& body,
                        const std::string& client_id, const std::string& request_id,
                        std::chrono::milliseconds timeout) {
    const auto started = std::chrono::steady_clock::now();
    HttpResult result;
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { result.error = "socket: " + std::string(std::strerror(errno)); return result; }
    timeval tv{static_cast<long>(timeout.count() / 1000), static_cast<long>((timeout.count() % 1000) * 1000)};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    sockaddr_in address{}; address.sin_family = AF_INET; address.sin_port = htons(endpoint.port);
    if (::inet_pton(AF_INET, endpoint.host.c_str(), &address.sin_addr) != 1) {
        addrinfo hints{}; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM; addrinfo* resolved = nullptr;
        const auto service = std::to_string(endpoint.port);
        if (::getaddrinfo(endpoint.host.c_str(), service.c_str(), &hints, &resolved) != 0 || resolved == nullptr) {
            if (resolved) ::freeaddrinfo(resolved); ::close(fd); result.error = "DNS resolution failed"; return result;
        }
        address = *reinterpret_cast<const sockaddr_in*>(resolved->ai_addr); ::freeaddrinfo(resolved);
    }
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
        result.error = std::strerror(errno); ::close(fd); return result;
    }
    const auto wire = method + " " + path + " HTTP/1.1\r\nHost: scenario-lab\r\nX-Client-Id: " + client_id +
        "\r\nX-Request-Id: " + request_id + "\r\nContent-Type: application/json\r\nContent-Length: " +
        std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    if (::send(fd, wire.data(), wire.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(wire.size())) {
        result.error = "HTTP request send failed"; ::close(fd); return result;
    }
    std::string response; std::array<char, 4096> buffer{}; ssize_t count = 0;
    while ((count = ::recv(fd, buffer.data(), buffer.size(), 0)) > 0) response.append(buffer.data(), static_cast<std::size_t>(count));
    ::close(fd);
    std::istringstream headers(response); std::string version; headers >> version >> result.status;
    const auto separator = response.find("\r\n\r\n");
    if (separator == std::string::npos) { result.status = 0; result.error = "invalid HTTP framing"; }
    else {
        const auto raw_body = response.substr(separator + 4);
        const auto header_end = response.find("\r\n");
        const auto header_block = response.substr(header_end + 2, separator - header_end - 2);
        if (header_block.find("Transfer-Encoding: chunked") != std::string::npos || header_block.find("transfer-encoding: chunked") != std::string::npos) result.body = decode_chunked(raw_body);
        else result.body = raw_body;
    }
    result.duration_ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count());
    return result;
}
bool has_known_node(const json::Value& cluster, NodeId id, const char* role = nullptr) {
    if (!cluster.is_object()) return false; const auto nodes = cluster.object()->find("nodes"); if (nodes == cluster.object()->end() || !nodes->second.is_array()) return false;
    for (const auto& item : *nodes->second.array()) { if (number(item, "node_id") != id) continue; if (!role) return true; const auto status = item.object()->find("status"); return status != item.object()->end() && status->second.is_object() && json_string(status->second, "role") == role; }
    return false;
}

std::vector<NodeId> ordered_nodes(const std::vector<NodeId>& preferred,
                                  const std::vector<NodeId>& all) {
    std::vector<NodeId> result;
    for (const auto id : preferred) if (std::find(result.begin(), result.end(), id) == result.end()) result.push_back(id);
    for (const auto id : all) if (std::find(result.begin(), result.end(), id) == result.end()) result.push_back(id);
    return result;
}
}

DockerControl::DockerControl(std::string socket_path, std::string raft_network,
                             std::map<NodeId, std::string> containers)
    : socket_path_(std::move(socket_path)), raft_network_(std::move(raft_network)), containers_(std::move(containers)) {}

std::string DockerControl::request(const std::string& method, const std::string& path,
                                   const std::string& body, int& status) const {
    status = 0; const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0); if (fd < 0) return {};
    sockaddr_un address{}; address.sun_family = AF_UNIX; if (socket_path_.size() >= sizeof(address.sun_path)) { ::close(fd); return {}; }
    std::copy(socket_path_.begin(), socket_path_.end(), address.sun_path);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) { ::close(fd); return {}; }
    timeval timeout{2, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    const auto request = method + " " + path + " HTTP/1.1\r\nHost: docker\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    if (::send(fd, request.data(), request.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(request.size())) { ::close(fd); return {}; }
    std::string response; char buffer[4096]; ssize_t received;
    while ((received = ::recv(fd, buffer, sizeof(buffer), 0)) > 0) response.append(buffer, received); ::close(fd);
    std::istringstream headers(response); std::string version; headers >> version >> status;
    return response_body(response);
}
bool DockerControl::container_action(NodeId node, const char* action, std::string& error) {
    const auto it = containers_.find(node); if (it == containers_.end()) { error = "unknown node"; return false; }
    int status = 0; request("POST", "/containers/" + it->second + "/" + action, "", status);
    if (status != 204 && status != 304) { error = "Docker returned HTTP " + std::to_string(status); return false; } return true;
}
bool DockerControl::network_action(NodeId node, const char* action, std::string& error) {
    const auto it = containers_.find(node); if (it == containers_.end()) { error = "unknown node"; return false; }
    const auto attached = on_raft_network(node);
    const bool connect = std::string(action) == "connect";
    if (attached.has_value() && *attached == connect) return true;
    const std::string body = "{\"Container\":" + quote(it->second) +
        (connect ? ",\"EndpointConfig\":{\"Aliases\":[" + quote("raft-node" + std::to_string(node)) + "]}" : "") + "}";
    int status = 0;
    const auto response = request("POST", "/networks/" + raft_network_ + "/" + action, body, status);
    if (status != 200 && status != 201 && status != 204 && status != 304) {
        const auto final_state = on_raft_network(node);
        if (final_state.has_value() && *final_state == connect) return true;
        error = "Docker network returned HTTP " + std::to_string(status) +
            (response.empty() ? std::string{} : ": " + response.substr(0, 160)); return false;
    }
    return true;
}
bool DockerControl::stop(NodeId node, std::string& error) { return container_action(node, "stop?t=2", error); }
bool DockerControl::start(NodeId node, std::string& error) { return container_action(node, "start", error); }
bool DockerControl::partition(NodeId node, std::string& error) { return network_action(node, "disconnect", error); }
bool DockerControl::heal(NodeId node, std::string& error) { return network_action(node, "connect", error); }
std::optional<bool> DockerControl::running(NodeId node) const { const auto it = containers_.find(node); if (it == containers_.end()) return std::nullopt; int status = 0; const auto body = request("GET", "/containers/" + it->second + "/json", "", status); if (status != 200) return std::nullopt; const auto parsed = json::parse(body); if (!parsed) return std::nullopt; const auto state = parsed->object()->find("State"); if (state == parsed->object()->end()) return std::nullopt; const auto running = state->second.object()->find("Running"); if (running == state->second.object()->end() || !running->second.is_bool()) return std::nullopt; return *running->second.boolean(); }
std::optional<bool> DockerControl::on_raft_network(NodeId node) const { const auto it = containers_.find(node); if (it == containers_.end()) return std::nullopt; int status = 0; const auto body = request("GET", "/containers/" + it->second + "/json", "", status); if (status != 200) return std::nullopt; const auto parsed = json::parse(body); if (!parsed) return std::nullopt; const auto networks = parsed->object()->find("NetworkSettings"); if (networks == parsed->object()->end()) return std::nullopt; const auto attached = networks->second.object()->find("Networks"); if (attached == networks->second.object()->end()) return std::nullopt; return attached->second.object()->contains(raft_network_); }

ScenarioLab::ScenarioLab(std::vector<NodeId> node_ids, std::map<NodeId, TcpEndpoint> endpoints,
                         ClusterSnapshot snapshot, DockerControl docker, std::string state_path,
                         std::chrono::milliseconds freshness)
    : node_ids_(std::move(node_ids)), endpoints_(std::move(endpoints)), snapshot_(std::move(snapshot)),
      docker_(std::move(docker)), state_path_(std::move(state_path)), freshness_(freshness) {
    request_prefix_ = "scenario-" + std::to_string(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count()) +
        "-" + std::to_string(static_cast<unsigned long long>(::getpid()));
    std::ifstream state(state_path_);
    if (state.good()) {
        std::string affected_line;
        std::lock_guard lock(mutex_);
        std::getline(state, scenario_);
        std::getline(state, phase_);
        state >> run_id_;
        std::getline(state, affected_line);
        std::getline(state, affected_line);
        std::istringstream ids(affected_line);
        NodeId id = 0;
        while (ids >> id) affected_.push_back(id);
        phase_ = "RecoveryRequired";
        error_ = "Dashboard restarted with an unfinished scenario";
    }
}
ScenarioLab::~ScenarioLab() { if (worker_.joinable()) worker_.join(); }
std::string ScenarioLab::catalog() const { return R"([{"id":"kill-leader","title":"Kill the Leader","description":"Stop the current leader and observe a real election."},{"id":"stop-follower","title":"Stop / Restart Follower","description":"Stop one follower while four nodes retain quorum."},{"id":"lose-quorum","title":"Lose Quorum","description":"Stop three nodes and demonstrate that writes cannot commit."},{"id":"network-partition","title":"Network Partition","description":"Disconnect a 3/2 split from the Raft transport network."}])"; }
std::string ScenarioLab::execute_operation(const std::string& body) {
    const auto parsed = json::parse(body);
    if (!parsed || !parsed->is_object()) return R"({"accepted":false,"error":"operation_invalid"})";
    const auto operation = json_string(*parsed, "operation");
    const auto key = json_string(*parsed, "key");
    if (operation.empty() ||
        (operation != "get" && operation != "transaction" && key.empty()) ||
        (operation == "transaction" &&
         (json_string(*parsed, "key_a").empty() || json_string(*parsed, "key_b").empty()))) {
        return R"({"accepted":false,"error":"operation_fields_required"})";
    }
    const auto before_body = snapshot_();
    const auto before = json::parse(before_body);
    if (!before || !number(*before, "leader_id")) return R"({"accepted":false,"error":"leader_unavailable"})";
    const auto endpoint = endpoints_.find(static_cast<NodeId>(*number(*before, "leader_id")));
    if (endpoint == endpoints_.end()) return R"({"accepted":false,"error":"leader_endpoint_unavailable"})";
    const auto request_id = request_prefix_ + "-op-" + std::to_string(next_request_id_++);
    std::string method = "GET";
    std::string path = "/kv/" + encode_path(key);
    std::string request_body;
    if (operation == "put") { method = "PUT"; request_body = "{\"value\":\"" + escape_json(json_string(*parsed, "value")) + "\"}"; }
    else if (operation == "delete") method = "DELETE";
    else if (operation == "cas") { method = "POST"; path += "/cas"; request_body = "{\"expected\":\"" + escape_json(json_string(*parsed, "expected")) + "\",\"value\":\"" + escape_json(json_string(*parsed, "value")) + "\",\"present\":true}"; }
    else if (operation == "transaction") {
        method = "POST";
        path = "/transactions/commit";
        const auto type_a = json_string(*parsed, "type_a");
        const auto type_b = json_string(*parsed, "type_b");
        if ((type_a != "put" && type_a != "delete") || (type_b != "put" && type_b != "delete")) {
            return R"({"accepted":false,"error":"transaction_types_required"})";
        }
        const auto bool_value = [&](const char* name) {
            const auto it = parsed->object()->find(name);
            return it != parsed->object()->end() && it->second.is_bool() && *it->second.boolean();
        };
        const auto operation_json = [&](const char* type, const char* key_name, const char* value_name,
                                        const char* expected_name, const char* present_name) {
            std::string result = "{\"type\":\"" + std::string(type) + "\",\"key\":\"" +
                escape_json(json_string(*parsed, key_name)) + "\"";
            if (std::string(type) == "put") {
                result += ",\"value\":\"" + escape_json(json_string(*parsed, value_name)) + "\"";
            }
            result += ",\"expected\":\"" + escape_json(json_string(*parsed, expected_name)) +
                "\",\"present\":" + (bool_value(present_name) ? "true" : "false") + "}";
            return result;
        };
        request_body = "{\"operations\":[" + operation_json(type_a.c_str(), "key_a", "value_a", "expected_a", "present_a") +
            "," + operation_json(type_b.c_str(), "key_b", "value_b", "expected_b", "present_b") + "]}";
    }
    else if (operation != "get") return R"({"accepted":false,"error":"operation_unknown"})";
    const auto response = http_request(endpoint->second, method, path, request_body, "scenario-lab", request_id, std::chrono::milliseconds{5000});
    std::this_thread::sleep_for(std::chrono::milliseconds{300});
    const auto after_body = snapshot_();
    const bool success = response.status >= 200 && response.status < 300;
    std::string read_value;
    if (operation == "get" && response.status == 200) {
        if (const auto response_json = json::parse(response.body); response_json.has_value()) {
            read_value = json_string(*response_json, "value");
        }
    }
    add_event("KVOperationCompleted", success ? "info" : "error",
              operation + (success ? " completed" : " failed") +
              " (HTTP " + std::to_string(response.status) + ")");
    std::ostringstream result;
    result << "{\"accepted\":true,\"operation\":" << quote(operation)
           << ",\"key\":" << quote(key) << ",\"http_status\":" << response.status
           << ",\"value\":" << quote(read_value)
           << ",\"result\":" << quote(success ? "Passed" : "Failed")
           << ",\"request_id\":" << quote(request_id)
           << ",\"before\":" << before_body
           << ",\"after\":" << after_body << '}';
    return result.str();
}
bool ScenarioLab::begin(const std::string& scenario, std::uint64_t& run_id) { std::lock_guard lock(mutex_); if (scenario != "kill-leader" && scenario != "stop-follower" && scenario != "lose-quorum" && scenario != "network-partition") return false; if (phase_ != "Idle" && phase_ != "Completed" && phase_ != "Restored" && phase_ != "Failed") return false; scenario_ = scenario; phase_ = "Validating"; error_.clear(); affected_.clear(); verification_.clear(); run_id = ++run_id_; return true; }
std::string ScenarioLab::start(const std::string& scenario, const std::string& body) { std::uint64_t id = 0; if (!begin(scenario, id)) return R"({"accepted":false,"error":"scenario_active"})"; if (worker_.joinable()) worker_.join(); { std::lock_guard lock(mutex_); worker_ = std::thread([this, scenario, body, id] { run(scenario, body, id); }); } return "{\"accepted\":true,\"run_id\":" + std::to_string(id) + "}"; }
void ScenarioLab::add_event(const std::string& type, const std::string& severity, const std::string& message, std::optional<NodeId> node, std::string data) { std::lock_guard lock(mutex_); events_.push_back({next_event_id_++, type, severity, message, node, std::move(data), now()}); if (events_.size() > 200) events_.erase(events_.begin()); persist(); }
bool ScenarioLab::parse_ids(const std::string& body, const std::string& field, std::vector<NodeId>& result, std::size_t expected) const { const auto parsed = json::parse(body); if (!parsed || !parsed->is_object()) return false; const auto it = parsed->object()->find(field); if (it == parsed->object()->end() || !it->second.is_array() || it->second.array()->size() != expected) return false; for (const auto& value : *it->second.array()) { if (!value.is_number() || std::find(node_ids_.begin(), node_ids_.end(), *value.number()) == node_ids_.end()) return false; result.push_back(*value.number()); } std::sort(result.begin(), result.end()); return std::adjacent_find(result.begin(), result.end()) == result.end(); }
bool ScenarioLab::fresh_snapshot(const std::string& body, std::string& error) const {
    const auto parsed = json::parse(body);
    if (!parsed || !parsed->is_object()) { error = "monitoring snapshot is invalid"; return false; }
    const auto observed = number(*parsed, "observed_at_ms");
    if (!observed) { error = "monitoring snapshot has no timestamp"; return false; }
    const auto now_ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    if (now_ms < *observed || now_ms - *observed > static_cast<std::uint64_t>(freshness_.count())) { error = "monitoring snapshot is stale"; return false; }
    const auto nodes = parsed->object()->find("nodes");
    if (nodes == parsed->object()->end() || !nodes->second.is_array() || nodes->second.array()->size() != node_ids_.size()) { error = "monitoring snapshot does not contain all nodes"; return false; }
    for (const auto& node : *nodes->second.array()) {
        const auto healthy = node.object()->find("healthy");
        if (healthy == node.object()->end() || !healthy->second.is_bool() || !*healthy->second.boolean()) {
            error = "monitoring snapshot contains an unavailable node"; return false;
        }
    }
    return true;
}
bool ScenarioLab::wait_for_cluster(std::function<bool(const std::string&)> predicate,
                                   std::chrono::milliseconds timeout, std::string& latest) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        latest = snapshot_();
        if (predicate(latest)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds{250});
    }
    latest = snapshot_();
    return predicate(latest);
}
void ScenarioLab::append_verification(VerificationResult result) {
    std::lock_guard lock(mutex_);
    verification_.push_back(std::move(result));
    if (verification_.size() > 40) verification_.erase(verification_.begin());
    persist();
}
VerificationResult ScenarioLab::verify_unavailable(const std::string& key, const std::string& value,
                                                   const std::vector<NodeId>& preferred) {
    VerificationResult result{.operation = "PUT", .key = key, .expected_value = value,
                               .request_id = request_prefix_ + "-" + std::to_string(next_request_id_++),
                              .expected_outcome = "no_committed_write", .result = "Failed"};
    bool observed_rejection = false;
    const auto candidates = preferred.empty() ? node_ids_ : preferred;
    for (const auto id : candidates) {
        const auto endpoint = endpoints_.find(id); if (endpoint == endpoints_.end()) continue;
        const auto response = http_request(endpoint->second, "PUT", "/kv/" + encode_path(key),
            "{\"value\":\"" + escape_json(value) + "\"}", "scenario-lab", result.request_id,
            std::chrono::milliseconds{800});
        result.http_status = response.status; result.duration_ms = response.duration_ms;
        if (response.status == 200) { result.actual_outcome = "committed"; result.error = "minority unexpectedly committed a write"; result.result = "Failed"; append_verification(result); return result; }
        if (response.status == 503 || response.status == 502 || response.status == 504 || response.status == 0) {
            result.actual_outcome = response.status == 0 ? "endpoint_unavailable" : "rejected_or_no_quorum";
            result.error = response.error;
            if (response.status != 0) observed_rejection = true;
            continue;
        }
        result.actual_outcome = "rejected"; result.result = "Passed"; append_verification(result); return result;
    }
    result.actual_outcome = observed_rejection ? "rejected_or_no_quorum" : "endpoint_unavailable";
    result.result = observed_rejection ? "Passed" : "Failed";
    if (!observed_rejection) result.error = "No HTTP rejection was observed; endpoint availability cannot prove quorum loss";
    append_verification(result); return result;
}
VerificationResult ScenarioLab::verify_put_get(const std::string& key, const std::string& value,
                                               const std::vector<NodeId>& preferred) {
    VerificationResult put{.operation = "PUT", .key = key, .expected_value = value,
                           .request_id = request_prefix_ + "-" + std::to_string(next_request_id_++),
                           .expected_outcome = "committed", .result = "Failed"};
    NodeId successful = 0;
    for (int attempt = 0; attempt < 12 && put.result != "Passed"; ++attempt) {
        for (const auto id : ordered_nodes(preferred, node_ids_)) {
            const auto endpoint = endpoints_.find(id); if (endpoint == endpoints_.end()) continue;
            const auto response = http_request(endpoint->second, "PUT", "/kv/" + encode_path(key),
                "{\"value\":\"" + escape_json(value) + "\"}", "scenario-lab", put.request_id,
                std::chrono::milliseconds{1500});
            put.http_status = response.status; put.duration_ms = response.duration_ms; put.error = response.error;
            if (response.status == 200) { put.actual_outcome = "committed"; put.result = "Passed"; successful = id; break; }
            put.actual_outcome = response.status == 503 ? "rejected_or_no_quorum" : "unavailable_or_not_leader";
        }
        if (put.result != "Passed") std::this_thread::sleep_for(std::chrono::milliseconds{500});
    }
    append_verification(put);
    if (put.result != "Passed") return put;
    VerificationResult get{.operation = "GET", .key = key, .expected_value = value,
                           .request_id = request_prefix_ + "-" + std::to_string(next_request_id_++),
                           .expected_outcome = "value_matches", .result = "Failed"};
    const auto endpoint = endpoints_.find(successful);
    if (endpoint != endpoints_.end()) {
        for (int attempt = 0; attempt < 15 && get.result != "Passed"; ++attempt) {
            for (const auto id : ordered_nodes({successful}, node_ids_)) {
                const auto candidate = endpoints_.find(id); if (candidate == endpoints_.end()) continue;
                const auto response = http_request(candidate->second, "GET", "/kv/" + encode_path(key), "", "scenario-lab", get.request_id, std::chrono::milliseconds{1500});
                get.http_status = response.status; get.duration_ms = response.duration_ms; get.error = response.error;
                const auto parsed = json::parse(response.body);
                if (response.status == 200 && parsed && parsed->is_object()) get.actual_value = json_string(*parsed, "value");
                if (get.actual_value == value) { get.actual_outcome = "value_matches"; get.result = "Passed"; break; }
                get.actual_outcome = response.status == 503 ? "not_ready_or_no_quorum" : "value_mismatch";
            }
            if (get.result != "Passed") std::this_thread::sleep_for(std::chrono::milliseconds{500});
        }
    } else get.error = "successful PUT endpoint not found";
    append_verification(get); return get;
}
void ScenarioLab::run(std::string scenario, std::string body, std::uint64_t run_id) {
    { std::lock_guard lock(mutex_); if (run_id != run_id_) return; phase_ = "Starting"; persist(); }
    add_event("ScenarioStarted", "info", "Scenario execution started");
    std::string leader_snapshot;
    if (!wait_for_cluster([](const std::string& body) {
        const auto parsed = json::parse(body);
        if (!parsed || !number(*parsed, "leader_id") || !number(*parsed, "healthy_count") || *number(*parsed, "healthy_count") != 5) return false;
        const auto quorum = parsed->object()->find("quorum");
        if (quorum == parsed->object()->end() || !quorum->second.is_bool() || !*quorum->second.boolean()) return false;
        const auto confirmed = parsed->object()->find("leader_confirmed");
        return confirmed != parsed->object()->end() && confirmed->second.is_bool() && *confirmed->second.boolean();
    }, std::chrono::milliseconds{30000}, leader_snapshot)) {
        { std::lock_guard lock(mutex_); phase_ = "Failed"; error_ = "No current leader observed before scenario"; persist(); }
        add_event("ScenarioFailed", "error", "No current leader observed before scenario"); return;
    }
    std::string initial = snapshot_();
    std::string validation_error;
    if (!fresh_snapshot(initial, validation_error)) {
        { std::lock_guard lock(mutex_); phase_ = "Failed"; error_ = validation_error; persist(); }
        add_event("ScenarioFailed", "error", validation_error); return;
    }
    const auto initial_key = "__scenario_lab/" + scenario + "/" + std::to_string(run_id) + "/initial_key";
    const auto initial_value = "initial-value-" + std::to_string(run_id);
    const auto initial_verification = verify_put_get(initial_key, initial_value);
    add_event(initial_verification.result == "Passed" ? "InitialKVVerificationPassed" : "InitialKVVerificationFailed",
              initial_verification.result == "Passed" ? "info" : "error",
              initial_verification.result == "Passed" ? "Initial PUT/GET passed" : "Initial PUT/GET failed");
    if (initial_verification.result != "Passed") {
        std::lock_guard lock(mutex_); phase_ = "Failed"; error_ = "Initial KV verification failed"; persist(); return;
    }
    if (!wait_for_cluster([](const std::string& body) {
        const auto parsed = json::parse(body);
        if (!parsed || !number(*parsed, "leader_id") || !number(*parsed, "healthy_count") || *number(*parsed, "healthy_count") != 5) return false;
        const auto ready = parsed->object()->find("ready");
        return ready != parsed->object()->end() && ready->second.is_bool() && *ready->second.boolean();
    }, std::chrono::milliseconds{15000}, initial)) {
        { std::lock_guard lock(mutex_); phase_ = "Failed"; error_ = "Leader was not stable after initial KV verification"; persist(); }
        add_event("ScenarioFailed", "error", "Leader was not stable after initial KV verification"); return;
    }
    std::vector<NodeId> targets;
    if (scenario == "kill-leader" || scenario == "stop-follower") {
        auto parsed = json::parse(initial); std::optional<NodeId> target;
        const bool requested_follower = scenario == "stop-follower";
        if (!requested_follower && parsed && parsed->is_object()) target = number(*parsed, "leader_id");
        if (requested_follower) {
            const auto requested = json::parse(body);
            if (requested && requested->is_object()) {
                const auto value = requested->object()->find("node");
                if (value != requested->object()->end() && value->second.is_number()) target = *value->second.number();
            }
        }
        if (parsed && parsed->is_object()) { const auto nodes = parsed->object()->find("nodes"); if (nodes != parsed->object()->end()) for (const auto& item : *nodes->second.array()) { const auto id = number(item, "node_id"); const auto status = item.object()->find("status"); if (!id || status == item.object()->end() || !status->second.is_object()) continue; const auto role = status->second.object()->find("role"); if (role != status->second.object()->end() && role->second.is_string() && ((scenario == "kill-leader" && !target && *role->second.string() == "Leader") || (requested_follower && target && *id == *target && *role->second.string() == "Follower"))) { target = *id; break; } } }
        if (!target) { { std::lock_guard lock(mutex_); phase_ = "Failed"; error_ = "No suitable fresh leader/follower observed"; persist(); } add_event("ScenarioFailed", "error", "No suitable fresh leader/follower observed"); return; }
        const auto latest = snapshot_();
        if (!fresh_snapshot(latest, validation_error) || !has_known_node(*json::parse(latest), *target, requested_follower ? "Follower" : "Leader")) {
            { std::lock_guard lock(mutex_); phase_ = "Failed"; error_ = "Leader/follower changed before Docker action"; persist(); }
            add_event("ScenarioFailed", "error", "Leader/follower changed before Docker action"); return;
        }
        targets.push_back(*target);
    } else if (scenario == "lose-quorum") { if (!parse_ids(body, "nodes", targets, 3)) { std::lock_guard lock(mutex_); phase_ = "Failed"; error_ = "Exactly three distinct nodes are required"; persist(); return; } }
    else if (scenario == "network-partition") { if (node_ids_.size() != 5 || !parse_ids(body, "majority", targets, 3)) { std::lock_guard lock(mutex_); phase_ = "Failed"; error_ = "A five-node cluster and a majority of exactly three known nodes are required"; persist(); return; } for (const auto id : node_ids_) if (std::find(targets.begin(), targets.end(), id) == targets.end()) affected_.push_back(id); }
    { std::lock_guard lock(mutex_); if (scenario != "network-partition") affected_ = targets; phase_ = "Running"; persist(); }
    add_event("InitialClusterStateCaptured", "info", "Initial monitoring snapshot captured");
    std::vector<NodeId> actions = scenario == "network-partition" ? affected_ : targets;
    for (const auto id : actions) {
        std::string error;
        const auto before = scenario == "network-partition" ? docker_.on_raft_network(id) : docker_.running(id);
        if (!before.has_value() || !*before) { error = "target Docker state could not be confirmed before action"; }
        const bool ok = error.empty() && (scenario == "network-partition" ? docker_.partition(id, error) : docker_.stop(id, error));
        const auto after = scenario == "network-partition" ? docker_.on_raft_network(id) : docker_.running(id);
        const bool confirmed = ok && after.has_value() && (scenario == "network-partition" ? !*after : !*after);
        add_event(confirmed ? (scenario == "network-partition" ? "NetworkPartitionApplied" : "ContainerStopped") : "ActionFailed", confirmed ? "info" : "error", confirmed ? "Docker action confirmed" : (error.empty() ? "Docker state did not change as expected" : error), id);
        if (!confirmed) { { std::lock_guard lock(mutex_); phase_ = "RecoveryRequired"; error_ = error.empty() ? "Docker action was not confirmed" : error; persist(); } return; }
    }
    { std::lock_guard lock(mutex_); phase_ = "Verifying"; persist(); }
    std::this_thread::sleep_for(std::chrono::milliseconds{1200});
    const auto key = "__scenario_lab/" + scenario + "/" + std::to_string(run_id) + "/verification_key";
    const auto value = "scenario-value-" + std::to_string(run_id);
    bool observation_ok = false;
    std::string observed;
    if (scenario == "kill-leader") {
        observation_ok = wait_for_cluster([&](const std::string& body) { const auto parsed = json::parse(body); if (!parsed) return false; const auto leader = number(*parsed, "leader_id"); const auto confirmed = parsed->object()->find("leader_confirmed"); return leader && *leader != targets.front() && confirmed != parsed->object()->end() && confirmed->second.is_bool() && *confirmed->second.boolean(); }, std::chrono::milliseconds{30000}, observed);
        add_event(observation_ok ? "NewLeaderObserved" : "ElectionTimeout", observation_ok ? "info" : "error", observation_ok ? "New leader confirmed by monitoring" : "No replacement leader observed", observation_ok ? std::optional<NodeId>{} : targets.front());
    } else if (scenario == "stop-follower") {
        observation_ok = wait_for_cluster([&](const std::string& body) { const auto parsed = json::parse(body); return parsed && number(*parsed, "healthy_count") && *number(*parsed, "healthy_count") >= 4 && parsed->object()->at("quorum").is_bool() && *parsed->object()->at("quorum").boolean(); }, std::chrono::milliseconds{8000}, observed);
        add_event(observation_ok ? "MajorityVerificationPassed" : "MajorityVerificationFailed", observation_ok ? "info" : "error", observation_ok ? "Four-node cluster retains quorum" : "Remaining cluster did not retain quorum");
    } else if (scenario == "lose-quorum") {
        observation_ok = wait_for_cluster([&](const std::string& body) { const auto parsed = json::parse(body); return parsed && number(*parsed, "healthy_count") && *number(*parsed, "healthy_count") == 2 && parsed->object()->at("quorum").is_bool() && !*parsed->object()->at("quorum").boolean(); }, std::chrono::milliseconds{8000}, observed);
        add_event(observation_ok ? "QuorumLost" : "QuorumLossNotConfirmed", observation_ok ? "info" : "error", observation_ok ? "Exactly two nodes remain and quorum is false" : "Expected two-node no-quorum state was not observed");
    } else {
        observation_ok = true;
        for (const auto id : affected_) {
            const auto attached = docker_.on_raft_network(id);
            if (!attached.has_value() || *attached) observation_ok = false;
        }
        add_event(observation_ok ? "NetworkConnectivityActionConfirmed" : "NetworkConnectivityVerificationFailed", observation_ok ? "info" : "error", observation_ok ? "Minority left Raft transport while management polling remained available" : "Minority network membership was not confirmed");
    }
    if (observation_ok) {
        if (scenario == "lose-quorum") {
            const auto verification = verify_unavailable(key, value, {});
            observation_ok = verification.result == "Passed";
            add_event(observation_ok ? "KVVerificationPassed" : "KVVerificationFailed", observation_ok ? "info" : "error", observation_ok ? "No-quorum write was rejected by HTTP API" : "No-quorum write was not conclusively rejected");
        } else if (scenario == "network-partition") {
            const auto majority_write = verify_put_get(key, value, targets);
            const auto minority_write = verify_unavailable(key, value + "-minority", affected_);
            observation_ok = majority_write.result == "Passed" && minority_write.result == "Passed";
            add_event(observation_ok ? "MajorityAndMinorityVerificationPassed" : "MajorityOrMinorityVerificationFailed", observation_ok ? "info" : "error", observation_ok ? "Majority PUT/GET passed and minority write was rejected" : "Partition groups did not show expected KV behavior");
        } else {
            const auto verification = verify_put_get(key, value);
            observation_ok = verification.result == "Passed";
            add_event(observation_ok ? "KVVerificationPassed" : "KVVerificationFailed", observation_ok ? "info" : "error", observation_ok ? "KV PUT/GET passed" : "KV PUT/GET failed");
        }
    }
    { std::lock_guard lock(mutex_); phase_ = observation_ok ? "Completed" : "RecoveryRequired"; error_ = observation_ok ? "" : "Scenario observation or KV verification failed"; persist(); }
    add_event(observation_ok ? "ScenarioCompleted" : "ScenarioVerificationFailed", observation_ok ? "info" : "error", observation_ok ? "Scenario completed with real monitoring and KV verification" : "Scenario requires recovery and review");
}
std::string ScenarioLab::restore() {
    std::uint64_t id = 0;
    { std::lock_guard lock(mutex_); if (scenario_.empty() || (phase_ != "Completed" && phase_ != "Failed" && phase_ != "RecoveryRequired")) return R"({"accepted":false,"error":"nothing_to_restore"})"; phase_ = "Restoring"; id = ++run_id_; persist(); }
    if (worker_.joinable()) worker_.join();
    worker_ = std::thread([this, id] { recover(id); });
    return R"({"accepted":true})";
}
void ScenarioLab::recover(std::uint64_t run_id) {
    std::string scenario; std::vector<NodeId> targets;
    { std::lock_guard lock(mutex_); if (run_id != run_id_) return; scenario = scenario_; targets = affected_; }
    add_event("RecoveryStarted", "info", "Recovery workflow started");
    bool actions_ok = true;
    const auto resources = scenario == "network-partition" ? node_ids_ : targets;
    for (const auto id : resources) {
        std::string error;
        const bool ok = scenario == "network-partition" ? docker_.heal(id, error) : docker_.start(id, error);
        actions_ok = actions_ok && ok;
        add_event(ok ? "RecoveryActionConfirmed" : "RecoveryActionFailed", ok ? "info" : "error", ok ? "Recovery Docker action confirmed" : error, id);
    }
    std::string latest;
    const bool cluster_ok = actions_ok && wait_for_cluster([&](const std::string& body) {
        const auto parsed = json::parse(body); if (!parsed || !number(*parsed, "healthy_count") || *number(*parsed, "healthy_count") != node_ids_.size() || !number(*parsed, "leader_id")) return false;
        const auto quorum = parsed->object()->find("quorum"); const auto ready = parsed->object()->find("ready");
        const auto nodes = parsed->object()->find("nodes"); if (nodes == parsed->object()->end() || !nodes->second.is_array()) return false;
        std::uint64_t leader_commit = 0; std::size_t leaders = 0;
        for (const auto& node : *nodes->second.array()) { const auto status = node.object()->find("status"); if (status == node.object()->end() || !status->second.is_object()) return false; if (json_string(status->second, "role") == "Leader") { ++leaders; leader_commit = number(status->second, "commit_index").value_or(0); } }
        if (leaders != 1) return false;
        // An uncommitted log suffix may be discarded during reconciliation.
        // Recovery only requires every node to contain the committed prefix.
        for (const auto& node : *nodes->second.array()) { const auto status = node.object()->at("status"); if (number(status, "commit_index").value_or(0) < leader_commit) return false; }
        return quorum != parsed->object()->end() && quorum->second.is_bool() && *quorum->second.boolean() && ready != parsed->object()->end() && ready->second.is_bool() && *ready->second.boolean();
    }, std::chrono::milliseconds{60000}, latest);
    add_event(cluster_ok ? "AllNodesReachable" : "RecoveryConvergenceFailed", cluster_ok ? "info" : "error", cluster_ok ? "All nodes and quorum confirmed" : "Cluster did not converge before deadline");
    bool verified = false;
    if (cluster_ok) { const auto result = verify_put_get("__scenario_lab/recovery/" + std::to_string(run_id) + "/verification_key", "recovery-value-" + std::to_string(run_id)); verified = result.result == "Passed"; add_event(verified ? "RecoveryKVVerificationPassed" : "RecoveryKVVerificationFailed", verified ? "info" : "error", verified ? "Recovery PUT/GET passed" : "Recovery PUT/GET failed"); }
    { std::lock_guard lock(mutex_); phase_ = cluster_ok && verified ? "Restored" : "RecoveryRequired"; error_ = phase_ == "Restored" ? "" : "Recovery still requires attention"; persist(); }
}
void ScenarioLab::persist() const {
    if (state_path_.empty()) return;
    if (phase_ == "Restored" || phase_ == "Idle") { std::remove(state_path_.c_str()); return; }
    std::ofstream state(state_path_, std::ios::trunc);
    state << scenario_ << '\n' << phase_ << '\n' << run_id_ << '\n';
    for (const auto id : affected_) state << id << ' ';
    state << '\n';
}
std::string ScenarioLab::status() const {
    std::lock_guard lock(mutex_); std::ostringstream out;
    out << "{\"scenario\":" << quote(scenario_) << ",\"phase\":" << quote(phase_)
        << ",\"error\":" << quote(error_) << ",\"affected\":[";
    for (std::size_t i=0;i<affected_.size();++i) { if (i) out << ','; out << affected_[i]; }
    out << "],\"verification\":[";
    for (std::size_t i=0;i<verification_.size();++i) {
        if (i) out << ',';
        const auto& v = verification_[i];
        out << "{\"operation\":" << quote(v.operation)
            << ",\"key\":" << quote(v.key)
            << ",\"expected_value\":" << quote(v.expected_value)
            << ",\"actual_value\":" << quote(v.actual_value)
            << ",\"http_status\":" << v.http_status
            << ",\"duration_ms\":" << v.duration_ms
            << ",\"request_id\":" << quote(v.request_id)
            << ",\"expected_outcome\":" << quote(v.expected_outcome)
            << ",\"actual_outcome\":" << quote(v.actual_outcome)
            << ",\"result\":" << quote(v.result)
            << ",\"error\":" << quote(v.error) << '}';
    }
    out << "],\"cluster\":" << snapshot_() << '}'; return out.str();
}
std::string ScenarioLab::events() const { std::lock_guard lock(mutex_); std::ostringstream out; out << '['; for (std::size_t i=0;i<events_.size();++i) { if(i) out<<','; const auto& e=events_[i]; out << "{\"id\":"<<e.id<<",\"type\":"<<quote(e.type)<<",\"severity\":"<<quote(e.severity)<<",\"message\":"<<quote(e.message)<<",\"timestamp\":"<<quote(e.timestamp)<<"}"; } return out << ']', out.str(); }
}
