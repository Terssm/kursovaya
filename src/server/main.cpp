#include "network/transport.hpp"
#include "network/http_server.hpp"
#include "raft/persistence.hpp"
#include "raft/raft_node.hpp"
#include "server/kv_service.hpp"
#include "storage/state_machine.hpp"
#include "storage/storage.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <algorithm>
#include <unordered_set>
#include <vector>
#include <unordered_map>

namespace {

using namespace raftkv;

std::atomic<bool> stop_requested{false};

void request_stop(int) noexcept { stop_requested.store(true); }

struct Configuration {
    NodeId id{0};
    TcpEndpoint endpoint;
    std::map<NodeId, TcpEndpoint> peer_endpoints;
    std::filesystem::path persistence_path;
    std::vector<std::pair<std::string, std::string>> demo_puts;
    std::optional<TcpEndpoint> http_endpoint;
};

void print_usage(std::ostream& output) {
    output << "Usage: raft_node --id <node_id> --bind <host:port> "
              "--peer <node_id=host:port>... --data <path> "
              "[--demo-put <key=value>] [--http-bind <host:port>]\n";
}

const char* role_name(raftkv::NodeRole role) noexcept {
    switch (role) {
    case raftkv::NodeRole::Follower: return "Follower";
    case raftkv::NodeRole::Candidate: return "Candidate";
    case raftkv::NodeRole::Leader: return "Leader";
    }
    return "Unknown";
}

[[noreturn]] void usage_error(const std::string& message) {
    throw std::invalid_argument(message);
}

std::uint16_t parse_port(const std::string& value) {
    std::size_t position = 0;
    const auto port = std::stoul(value, &position);
    if (position != value.size() || port > 65535) usage_error("invalid port: " + value);
    return static_cast<std::uint16_t>(port);
}

TcpEndpoint parse_endpoint(const std::string& value) {
    const auto separator = value.rfind(':');
    if (separator == std::string::npos || separator == 0 || separator + 1 == value.size()) {
        usage_error("invalid endpoint: " + value);
    }
    return TcpEndpoint{
        .host = value.substr(0, separator),
        .port = parse_port(value.substr(separator + 1))};
}

NodeId parse_node_id(const std::string& value) {
    std::size_t position = 0;
    const auto id = std::stoul(value, &position);
    if (position != value.size()) usage_error("invalid node id: " + value);
    return static_cast<NodeId>(id);
}

Configuration parse_arguments(int argc, char* argv[]) {
    Configuration configuration;
    bool has_id = false;
    bool has_bind = false;
    bool has_data = false;
    std::unordered_set<NodeId> peer_ids;

    for (int index = 1; index < argc; ++index) {
        const std::string option = argv[index];
        if (option == "--help") {
            print_usage(std::cout);
            std::exit(0);
        }
        if (index + 1 >= argc) usage_error("missing value for " + option);
        const std::string value = argv[++index];

        if (option == "--id") {
            configuration.id = parse_node_id(value);
            has_id = true;
        } else if (option == "--bind") {
            configuration.endpoint = parse_endpoint(value);
            has_bind = true;
        } else if (option == "--peer") {
            const auto separator = value.find('=');
            if (separator == std::string::npos || separator == 0 || separator + 1 == value.size()) {
                usage_error("invalid peer: " + value);
            }
            const auto peer_id = parse_node_id(value.substr(0, separator));
            if (!peer_ids.insert(peer_id).second) usage_error("duplicate peer id");
            configuration.peer_endpoints.emplace(peer_id, parse_endpoint(value.substr(separator + 1)));
        } else if (option == "--data") {
            configuration.persistence_path = value;
            has_data = true;
        } else if (option == "--demo-put") {
            const auto separator = value.find('=');
            if (separator == std::string::npos || separator == 0) {
                usage_error("invalid demo put: " + value);
            }
            configuration.demo_puts.emplace_back(
                value.substr(0, separator), value.substr(separator + 1));
        } else if (option == "--http-bind") {
            configuration.http_endpoint = parse_endpoint(value);
        } else {
            usage_error("unknown option: " + option);
        }
    }

    if (!has_id || !has_bind || !has_data) usage_error("--id, --bind and --data are required");
    if (configuration.peer_endpoints.contains(configuration.id)) usage_error("node cannot be its own peer");
    return configuration;
}

std::string json_escape(const std::string& value) {
    std::string escaped;
    for (const char character : value) {
        if (character == '"' || character == '\\') escaped.push_back('\\');
        if (character == '\n') escaped += "\\n";
        else escaped.push_back(character);
    }
    return escaped;
}

std::optional<std::string> json_string_field(const std::string& body, const std::string& field) {
    const auto marker = "\"" + field + "\"";
    const auto marker_position = body.find(marker);
    if (marker_position == std::string::npos) return std::nullopt;
    const auto colon = body.find(':', marker_position + marker.size());
    const auto opening_quote = body.find('"', colon == std::string::npos ? body.size() : colon + 1);
    if (opening_quote == std::string::npos) return std::nullopt;
    const auto closing_quote = body.find('"', opening_quote + 1);
    if (closing_quote == std::string::npos) return std::nullopt;
    return body.substr(opening_quote + 1, closing_quote - opening_quote - 1);
}

std::optional<std::vector<raftkv::TransactionOperation>> transaction_operations_field(const std::string& body) {
    const auto begin = body.find("\"operations\":[");
    if (begin == std::string::npos) return std::nullopt;
    const auto end = body.find(']', begin);
    if (end == std::string::npos) return std::nullopt;
    std::vector<raftkv::TransactionOperation> operations;
    std::size_t position = begin;
    while ((position = body.find('{', position + 1)) != std::string::npos && position < end) {
        const auto object_end = body.find('}', position);
        if (object_end == std::string::npos || object_end > end) return std::nullopt;
        const auto object = body.substr(position, object_end - position + 1);
        const auto type = json_string_field(object, "type");
        const auto key = json_string_field(object, "key");
        const auto expected = json_string_field(object, "expected");
        if (!type.has_value() || !key.has_value() || !expected.has_value()) return std::nullopt;
        const auto value = json_string_field(object, "value").value_or("");
        operations.push_back({
            .type = type.value() == "delete" ? raftkv::CommandType::Delete : raftkv::CommandType::Put,
            .key = key.value(), .value = value, .expected_value = expected.value()});
        position = object_end;
    }
    return operations;
}

raftkv::HttpResponse json_response(int status, const std::string& body) {
    return {.status = status, .content_type = "application/json", .body = body};
}

int service_status(raftkv::ServiceError error) {
    switch (error) {
    case raftkv::ServiceError::None: return 200;
    case raftkv::ServiceError::Conflict: return 409;
    case raftkv::ServiceError::NotLeader:
    case raftkv::ServiceError::NoQuorum:
    case raftkv::ServiceError::NotCommitted:
    case raftkv::ServiceError::Timeout: return 503;
    }
    return 500;
}

raftkv::RequestIdentity request_identity(const raftkv::HttpRequest& request) {
    const auto client = request.headers.find("x-client-id");
    const auto request_id = request.headers.find("x-request-id");
    if (client == request.headers.end() || request_id == request.headers.end()) return {};
    return {.client_id = client->second, .request_id = request_id->second};
}

raftkv::HttpResponse service_response(const raftkv::RaftNode& node, raftkv::ServiceError error,
                                      const std::string& body) {
    auto response = json_response(service_status(error), body);
    if (response.status == 503 && node.leader_id().has_value()) {
        response.headers["X-Raft-Leader"] = std::to_string(node.leader_id().value());
    }
    return response;
}


} // namespace

int main(int argc, char* argv[]) {
    try {
        const auto configuration = parse_arguments(argc, argv);
        std::signal(SIGINT, request_stop);
        std::signal(SIGTERM, request_stop);

        raftkv::RaftPersistence persistence(configuration.persistence_path);
        if (!std::filesystem::exists(configuration.persistence_path)) {
            persistence.save(raftkv::PersistentState{});
        }

        std::vector<raftkv::NodeId> peer_ids;
        peer_ids.reserve(configuration.peer_endpoints.size());
        for (const auto& [peer_id, endpoint] : configuration.peer_endpoints) {
            static_cast<void>(endpoint);
            peer_ids.push_back(peer_id);
        }

        raftkv::RaftNode node(configuration.id, peer_ids, std::chrono::milliseconds{150},
                              std::chrono::milliseconds{300}, std::chrono::milliseconds{50}, &persistence);
        raftkv::InMemoryStorage storage;
        raftkv::KeyValueStateMachine state_machine(storage);
        node.attach_state_machine(state_machine);

        raftkv::TcpTransport transport(configuration.id, configuration.endpoint,
                                       configuration.peer_endpoints);
        if (const char* delay_value = std::getenv("RAFTKV_PEER_DELAY_MS"); delay_value != nullptr) {
            std::size_t parsed = 0;
            const auto delay = std::stoll(delay_value, &parsed);
            if (parsed != std::string(delay_value).size() || delay < 0) {
                throw std::invalid_argument("RAFTKV_PEER_DELAY_MS must be a non-negative integer");
            }
            for (const auto& [peer_id, endpoint] : configuration.peer_endpoints) {
                static_cast<void>(endpoint);
                transport.set_link_delay(peer_id, std::chrono::milliseconds{delay});
            }
        }
        std::timed_mutex node_mutex;
        transport.set_request_vote_handler([&](const auto& request) {
            std::unique_lock lock(node_mutex, std::defer_lock);
            if (!lock.try_lock_for(std::chrono::milliseconds{10})) {
                return raftkv::RequestVoteResponse{.term = 0, .vote_granted = false};
            }
            return node.handle_request_vote(request);
        });
        transport.set_append_entries_handler([&](const auto& request) {
            std::unique_lock lock(node_mutex, std::defer_lock);
            if (!lock.try_lock_for(std::chrono::milliseconds{10})) {
                return raftkv::AppendEntriesResponse{.term = 0, .success = false};
            }
            return node.handle_append_entries(request);
        });
        transport.start();

        raftkv::KvService service(node, transport, storage);
        std::unique_ptr<raftkv::HttpServer> http_server;
        if (configuration.http_endpoint.has_value()) {
            http_server = std::make_unique<raftkv::HttpServer>(
                configuration.http_endpoint->host, configuration.http_endpoint->port,
                [&](const raftkv::HttpRequest& request) {
                    std::unique_lock lock(node_mutex, std::defer_lock);
                    if (!lock.try_lock_for(std::chrono::milliseconds{1000})) {
                        return json_response(503, "{\"error\":\"node_busy\"}");
                    }
                    if (request.target == "/health" && request.method == "GET") {
                        return json_response(200, "{\"status\":\"ok\"}");
                    }
                    if (request.target == "/status" && request.method == "GET") {
                        std::ostringstream body;
                        body << "{\"node_id\":" << node.id()
                             << ",\"term\":" << node.current_term()
                             << ",\"role\":\"" << role_name(node.role()) << "\""
                             << ",\"leader_id\":";
                        if (node.leader_id().has_value()) body << node.leader_id().value();
                        else body << "null";
                        body
                             << ",\"commit_index\":" << node.commit_index()
                             << ",\"last_applied\":" << node.last_applied()
                             << ",\"last_log_index\":" << node.last_log_index() << '}';
                        return json_response(200, body.str());
                    }
                    if (request.target == "/transactions/commit" && request.method == "POST") {
                        const auto operations = transaction_operations_field(request.body);
                        if (!operations.has_value()) return json_response(400, "{\"error\":\"operations_required\"}");
                        const auto result = service.commit_transaction(operations.value(), request_identity(request));
                        if (result.error == raftkv::ServiceError::Conflict) return json_response(409, "{\"error\":\"conflict\"}");
                        return service_response(node, result.error,
                            result.ok() ? "{\"index\":" + std::to_string(result.index) + "}" :
                            "{\"error\":\"transaction_commit_failed\"}");
                    }
                    const std::string prefix = "/kv/";
                    if (request.target.rfind(prefix, 0) != 0 || request.target.size() == prefix.size()) {
                        return json_response(404, "{\"error\":\"not_found\"}");
                    }
                    const auto route_key = request.target.substr(prefix.size());
                    const std::string cas_suffix = "/cas";
                    const bool is_cas = route_key.size() > cas_suffix.size() &&
                        route_key.ends_with(cas_suffix);
                    const auto key = is_cas ? route_key.substr(0, route_key.size() - cas_suffix.size()) : route_key;
                    if (key.empty()) return json_response(404, "{\"error\":\"not_found\"}");
                    if (request.method == "GET") {
                        const auto result = service.get(key);
                        if (!result.ok()) {
                            return service_response(node, result.error, "{\"error\":\"service_unavailable\"}");
                        }
                        if (!result.value.has_value()) return json_response(404, "{\"error\":\"key_not_found\"}");
                        return json_response(200, "{\"key\":\"" + json_escape(key) +
                            "\",\"value\":\"" + json_escape(result.value.value()) + "\"}");
                    }
                    if (request.method == "PUT") {
                        const auto value = json_string_field(request.body, "value");
                        if (!value.has_value()) return json_response(400, "{\"error\":\"value_required\"}");
                        const auto result = service.put(key, value.value(), request_identity(request));
                        return service_response(node, result.error,
                            result.ok() ? "{\"index\":" + std::to_string(result.index) + "}" :
                            "{\"error\":\"write_failed\"}");
                    }
                    if (request.method == "DELETE") {
                        const auto result = service.erase(key, request_identity(request));
                        return service_response(node, result.error,
                            result.ok() ? "{\"index\":" + std::to_string(result.index) + "}" :
                            "{\"error\":\"delete_failed\"}");
                    }
                    if (request.method == "POST" && is_cas) {
                        const auto expected = json_string_field(request.body, "expected");
                        const auto value = json_string_field(request.body, "value");
                        if (!expected.has_value() || !value.has_value()) {
                            return json_response(400, "{\"error\":\"expected_and_value_required\"}");
                        }
                        const auto result = service.compare_and_set(key, expected.value(), value.value(), request_identity(request));
                        if (result.error == raftkv::ServiceError::Conflict) {
                            return json_response(409, "{\"error\":\"conflict\"}");
                        }
                        return service_response(node, result.error,
                            result.ok() ? "{\"index\":" + std::to_string(result.index) + "}" :
                            "{\"error\":\"cas_failed\"}");
                    }
                    return json_response(405, "{\"error\":\"method_not_allowed\"}");
                });
            http_server->start();
            std::cout << "http id=" << configuration.id << " listening on "
                      << configuration.http_endpoint->host << ':' << http_server->port() << std::endl;
        }

        std::cout << "raft_node id=" << configuration.id << " listening on "
                  << configuration.endpoint.host << ':' << transport.port() << std::endl;

        constexpr auto tick_interval = std::chrono::milliseconds{10};
        auto last_role = node.role();
        auto last_term = node.current_term();
        std::size_t demo_put_index = 0;
        auto demo_put_elapsed = std::chrono::milliseconds::zero();
        auto last_log_index = node.last_log_index();
        auto last_commit_index = node.commit_index();
        auto last_applied_index = node.last_applied();
        std::cout << "state id=" << configuration.id << " role=" << role_name(last_role)
                  << " term=" << last_term << " log=" << node.last_log_index()
                  << " commit=" << node.commit_index() << " applied=" << node.last_applied()
                  << std::endl;
        while (!stop_requested.load()) {
            std::this_thread::sleep_for(tick_interval);
            std::lock_guard lock(node_mutex);
            demo_put_elapsed += tick_interval;
            if (demo_put_index < configuration.demo_puts.size() &&
                demo_put_elapsed >= std::chrono::milliseconds{300} &&
                node.role() == raftkv::NodeRole::Leader) {
                node.append_entry(raftkv::Command{
                    .type = raftkv::CommandType::Put,
                    .key = configuration.demo_puts[demo_put_index].first,
                    .value = configuration.demo_puts[demo_put_index].second,
                    .expected_value = "",
                    .transaction_operations = {}});
                std::cout << "demo-put id=" << configuration.id << " key="
                          << configuration.demo_puts[demo_put_index].first << std::endl;
                ++demo_put_index;
                demo_put_elapsed = std::chrono::milliseconds::zero();
            }
            if (const auto election = node.tick(tick_interval); election.has_value()) {
                node.send_request_votes(transport, *election);
            }
            if (const auto heartbeat = node.tick_heartbeat(tick_interval); heartbeat.has_value()) {
                node.send_heartbeat(transport, *heartbeat);
            }
            node.replicate_log(transport);
            if (node.role() != last_role || node.current_term() != last_term ||
                node.last_log_index() != last_log_index || node.commit_index() != last_commit_index ||
                node.last_applied() != last_applied_index) {
                last_role = node.role();
                last_term = node.current_term();
                last_log_index = node.last_log_index();
                last_commit_index = node.commit_index();
                last_applied_index = node.last_applied();
                std::cout << "state id=" << configuration.id << " role=" << role_name(last_role)
                          << " term=" << last_term << " log=" << node.last_log_index()
                          << " commit=" << node.commit_index() << " applied=" << node.last_applied();
                if (const auto leader = node.leader_id(); leader.has_value()) {
                    std::cout << " leader=" << leader.value();
                }
                std::cout << std::endl;
            }
        }

        {
            std::lock_guard lock(node_mutex);
            node.save_state();
        }
        if (http_server) http_server->stop();
        transport.stop();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "raft_node: " << error.what() << '\n';
        print_usage(std::cerr);
        return 1;
    }
}
