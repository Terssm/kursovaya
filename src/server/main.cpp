#include "network/transport.hpp"
#include "network/http_server.hpp"
#include "raft/persistence.hpp"
#include "raft/raft_node.hpp"
#include "server/kv_service.hpp"
#include "storage/state_machine.hpp"
#include "storage/storage.hpp"
#include "serialization/json.hpp"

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
#include <future>
#include <tuple>
#include <algorithm>
#include <unordered_set>
#include <vector>
#include <cctype>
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
        switch (character) {
        case '"': escaped += "\\\""; break;
        case '\\': escaped += "\\\\"; break;
        case '\b': escaped += "\\b"; break;
        case '\f': escaped += "\\f"; break;
        case '\n': escaped += "\\n"; break;
        case '\r': escaped += "\\r"; break;
        case '\t': escaped += "\\t"; break;
        default:
            if (static_cast<unsigned char>(character) < 0x20) {
                constexpr char digits[] = "0123456789abcdef";
                const auto byte = static_cast<unsigned char>(character);
                escaped += "\\u00";
                escaped.push_back(digits[byte >> 4]);
                escaped.push_back(digits[byte & 0x0f]);
            } else {
                escaped.push_back(character);
            }
        }
    }
    return escaped;
}

std::optional<std::map<std::string, std::string>> json_string_object(const std::string& body) {
    const auto parsed = raftkv::json::parse(body);
    if (!parsed || !parsed->is_object()) return std::nullopt;
    std::map<std::string, std::string> fields;
    for (const auto& [key, value] : *parsed->object()) {
        if (!value.is_string()) return std::nullopt;
        fields.emplace(key, *value.string());
    }
    return fields;
}

struct CasJson {
    std::string expected;
    std::string value;
    std::optional<bool> present;
};

std::optional<CasJson> parse_cas_json(const std::string& body) {
    CasJson result;
    const auto parsed = raftkv::json::parse(body);
    if (!parsed || !parsed->is_object()) return std::nullopt;
    const auto& object = *parsed->object();
    const auto expected = object.find("expected");
    const auto value = object.find("value");
    if (expected == object.end() || value == object.end() || !expected->second.is_string() ||
        !value->second.is_string()) return std::nullopt;
    result.expected = *expected->second.string();
    result.value = *value->second.string();
    if (const auto present = object.find("present"); present != object.end()) {
        if (!present->second.is_bool()) return std::nullopt;
        result.present = *present->second.boolean();
    }
    if (object.size() != (result.present.has_value() ? 3U : 2U)) return std::nullopt;
    return result;
}

struct TransactionJson {
    std::vector<raftkv::TransactionOperation> operations;
    std::vector<raftkv::TransactionOperation> read_set;
};

class TransactionParser {
public:
    explicit TransactionParser(const std::string& input) : input_(input) {}

    std::optional<TransactionJson> parse() {
        const auto parsed = raftkv::json::parse(input_);
        if (!parsed || !parsed->is_object()) return std::nullopt;
        const auto& root = *parsed->object();
        const auto operations = root.find("operations");
        if (operations == root.end() || !operations->second.is_array() || root.size() > 2 ||
            (root.size() == 2 && root.find("read_set") == root.end())) return std::nullopt;
        const auto read_set = root.find("read_set");
        if (read_set != root.end() && !read_set->second.is_array()) return std::nullopt;

        const auto parse_operation = [](const raftkv::json::Value& value,
                                        bool read_only) -> std::optional<raftkv::TransactionOperation> {
            if (!value.is_object()) return std::nullopt;
            const auto& object = *value.object();
            const auto type = object.find("type");
            const auto key = object.find("key");
            const auto expected = object.find("expected");
            const auto present = object.find("present");
            if (key == object.end() || expected == object.end() || present == object.end() ||
                !key->second.is_string() || !expected->second.is_string() || !present->second.is_bool()) {
                return std::nullopt;
            }
            if (read_only) {
                if (type != object.end() || object.size() != 3) return std::nullopt;
                return raftkv::TransactionOperation{CommandType::Put, *key->second.string(), {},
                    *expected->second.string(), *present->second.boolean()};
            }
            if (type == object.end() || !type->second.is_string() ||
                (*type->second.string() != "put" && *type->second.string() != "delete")) return std::nullopt;
            const auto value_field = object.find("value");
            const bool is_put = *type->second.string() == "put";
            if ((is_put && (value_field == object.end() || !value_field->second.is_string())) ||
                (!is_put && value_field != object.end()) || object.size() != (is_put ? 5U : 4U)) return std::nullopt;
            return raftkv::TransactionOperation{is_put ? CommandType::Put : CommandType::Delete,
                *key->second.string(), is_put ? *value_field->second.string() : "",
                *expected->second.string(), *present->second.boolean()};
        };

        TransactionJson result;
        for (const auto& item : *operations->second.array()) {
            const auto parsed_operation = parse_operation(item, false);
            if (!parsed_operation) return std::nullopt;
            result.operations.push_back(*parsed_operation);
        }
        if (read_set != root.end()) {
            for (const auto& item : *read_set->second.array()) {
                const auto parsed_dependency = parse_operation(item, true);
                if (!parsed_dependency) return std::nullopt;
                result.read_set.push_back(*parsed_dependency);
            }
        }
        return result;
    }

private:
    const std::string& input_;
};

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
    case raftkv::ServiceError::InvalidRequest: return 400;
    }
    return 500;
}

raftkv::RequestIdentity request_identity(const raftkv::HttpRequest& request) {
    const auto client = request.headers.find("x-client-id");
    const auto request_id = request.headers.find("x-request-id");
    if (client == request.headers.end() || request_id == request.headers.end()) return {};
    return {.client_id = client->second, .request_id = request_id->second};
}

bool has_valid_request_identity(const raftkv::HttpRequest& request) {
    const auto identity = request_identity(request);
    return identity.valid();
}

std::optional<std::string> decode_path_segment(const std::string& value) {
    std::string decoded;
    for (std::size_t index = 0; index < value.size(); ++index) {
        if (value[index] != '%') {
            decoded.push_back(value[index]);
            continue;
        }
        if (index + 2 >= value.size()) return std::nullopt;
        const auto hex = [](char value) -> int {
            if (value >= '0' && value <= '9') return value - '0';
            if (value >= 'a' && value <= 'f') return value - 'a' + 10;
            if (value >= 'A' && value <= 'F') return value - 'A' + 10;
            return -1;
        };
        const int high = hex(value[index + 1]);
        const int low = hex(value[index + 2]);
        if (high < 0 || low < 0) return std::nullopt;
        decoded.push_back(static_cast<char>((high << 4) | low));
        index += 2;
    }
    return decoded;
}

raftkv::HttpResponse service_response(std::optional<raftkv::NodeId> leader_id,
                                      raftkv::ServiceError error, const std::string& body) {
    auto response = json_response(service_status(error), body);
    if (response.status == 503 && leader_id.has_value()) {
        response.headers["X-Raft-Leader"] = std::to_string(leader_id.value());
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

        std::mutex node_mutex;
        std::atomic<raftkv::Term> advertised_term{node.current_term()};
        // Keep a failed peer RPC shorter than the 150 ms election timeout.
        // The scheduler sends peers in parallel, so this bounds one Raft round
        // without allowing a dead node to starve the next heartbeat.
        raftkv::TcpTransport transport(configuration.id, configuration.endpoint,
                                       configuration.peer_endpoints,
                                       std::chrono::milliseconds{75});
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
        transport.set_request_vote_handler([&](const auto& request) {
            std::lock_guard lock(node_mutex);
            const auto response = node.handle_request_vote(request);
            advertised_term.store(node.current_term());
            return response;
        });
        transport.set_append_entries_handler([&](const auto& request) {
            std::lock_guard lock(node_mutex);
            const auto response = node.handle_append_entries(request);
            advertised_term.store(node.current_term());
            return response;
        });
        transport.start();

        raftkv::KvService service(node, transport, storage, &node_mutex);
        std::unique_ptr<raftkv::HttpServer> http_server;
        if (configuration.http_endpoint.has_value()) {
            http_server = std::make_unique<raftkv::HttpServer>(
                configuration.http_endpoint->host, configuration.http_endpoint->port,
                [&](const raftkv::HttpRequest& request) {
                    const auto leader_hint = [&]() {
                        std::lock_guard lock(node_mutex);
                        return node.leader_id();
                    };
                    if (request.target == "/health" && request.method == "GET") {
                        return json_response(200, "{\"status\":\"ok\"}");
                    }
                    if (request.target == "/ready" && request.method == "GET") {
                        return service.ready() ? json_response(200, "{\"ready\":true}")
                                                : json_response(503, "{\"ready\":false}");
                    }
                    if (request.target == "/status" && request.method == "GET") {
                        std::lock_guard lock(node_mutex);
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
                        if (!has_valid_request_identity(request)) {
                            return json_response(400, "{\"error\":\"identity_required\"}");
                        }
                        const auto transaction = TransactionParser(request.body).parse();
                        if (!transaction.has_value()) return json_response(400, "{\"error\":\"transaction_invalid\"}");
                        const auto result = service.commit_transaction(transaction->operations,
                            request_identity(request), transaction->read_set);
                        if (result.error == raftkv::ServiceError::Conflict) return json_response(409, "{\"error\":\"conflict\"}");
                         return service_response(leader_hint(), result.error,
                            result.ok() ? "{\"index\":" + std::to_string(result.index) + "}" :
                            "{\"error\":\"transaction_commit_failed\"}");
                    }
                    const std::string prefix = "/kv/";
                    if (request.target.rfind(prefix, 0) != 0 || request.target.size() == prefix.size()) {
                        return json_response(404, "{\"error\":\"not_found\"}");
                    }
                    const auto encoded_route_key = request.target.substr(prefix.size());
                    const std::string cas_suffix = "/cas";
                    const bool is_cas = request.method == "POST" &&
                        encoded_route_key.size() > cas_suffix.size() && encoded_route_key.ends_with(cas_suffix);
                    const auto encoded_key = is_cas ? encoded_route_key.substr(0, encoded_route_key.size() - cas_suffix.size()) : encoded_route_key;
                    const auto key_value = decode_path_segment(encoded_key);
                    if (!key_value.has_value() || key_value->empty()) return json_response(404, "{\"error\":\"not_found\"}");
                    const auto& key = key_value.value();
                    if (request.method == "GET") {
                        const auto result = service.get(key);
                        if (!result.ok()) {
                             return service_response(leader_hint(), result.error, "{\"error\":\"service_unavailable\"}");
                        }
                        if (!result.value.has_value()) return json_response(404, "{\"error\":\"key_not_found\"}");
                        return json_response(200, "{\"key\":\"" + json_escape(key) +
                            "\",\"value\":\"" + json_escape(result.value.value()) + "\"}");
                    }
                    if (request.method == "PUT") {
                        if (!has_valid_request_identity(request)) {
                            return json_response(400, "{\"error\":\"identity_required\"}");
                        }
                        const auto object = json_string_object(request.body);
                        if (!object.has_value() || object->size() != 1 || !object->contains("value"))
                            return json_response(400, "{\"error\":\"value_required\"}");
                        const auto& value = object->at("value");
                        const auto result = service.put(key, value, request_identity(request));
                         return service_response(leader_hint(), result.error,
                            result.ok() ? "{\"index\":" + std::to_string(result.index) + "}" :
                            "{\"error\":\"write_failed\"}");
                    }
                    if (request.method == "DELETE") {
                        if (!has_valid_request_identity(request)) {
                            return json_response(400, "{\"error\":\"identity_required\"}");
                        }
                        const auto result = service.erase(key, request_identity(request));
                         return service_response(leader_hint(), result.error,
                            result.ok() ? "{\"index\":" + std::to_string(result.index) + "}" :
                            "{\"error\":\"delete_failed\"}");
                    }
                    if (request.method == "POST" && is_cas) {
                        if (!has_valid_request_identity(request)) {
                            return json_response(400, "{\"error\":\"identity_required\"}");
                        }
                        const auto object = parse_cas_json(request.body);
                        if (!object.has_value()) {
                            return json_response(400, "{\"error\":\"expected_and_value_required\"}");
                        }
                        const auto result = service.compare_and_set(key, object->expected, object->value,
                            request_identity(request), object->present.value_or(true));
                        if (result.error == raftkv::ServiceError::Conflict) {
                            return json_response(409, "{\"error\":\"conflict\"}");
                        }
                         return service_response(leader_hint(), result.error,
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
        std::unique_lock initial_lock(node_mutex);
        auto last_role = node.role();
        auto last_term = node.current_term();
        std::size_t demo_put_index = 0;
        auto demo_put_elapsed = std::chrono::milliseconds::zero();
        auto last_log_index = node.last_log_index();
        auto last_commit_index = node.commit_index();
        auto last_applied_index = node.last_applied();
        auto last_tick = std::chrono::steady_clock::now();
        auto last_election_generation = node.election_timer_generation();
        std::cout << "state id=" << configuration.id << " role=" << role_name(last_role)
                  << " term=" << last_term << " log=" << node.last_log_index()
                  << " commit=" << node.commit_index() << " applied=" << node.last_applied()
                  << std::endl;
        initial_lock.unlock();
        while (!stop_requested.load()) {
            std::this_thread::sleep_for(tick_interval);
            const auto now = std::chrono::steady_clock::now();
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_tick);
            last_tick = now;
            std::optional<raftkv::RequestVoteRequest> election;
            std::optional<raftkv::AppendEntriesRequest> heartbeat;
            {
                std::lock_guard lock(node_mutex);
                demo_put_elapsed += elapsed;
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
                // Do not charge time before an incoming heartbeat or vote reset
                // the timer while this scheduler was waiting outside the mutex.
                const auto generation = node.election_timer_generation();
                election = node.tick(generation == last_election_generation ? elapsed : std::chrono::milliseconds::zero());
                last_election_generation = node.election_timer_generation();
                heartbeat = node.tick_heartbeat(elapsed);
            }

            if (election.has_value()) {
                std::vector<std::future<std::pair<raftkv::NodeId, raftkv::RequestVoteResponse>>> requests;
                requests.reserve(configuration.peer_endpoints.size());
                for (const auto peer : configuration.peer_endpoints) {
                    requests.push_back(std::async(std::launch::async, [&transport, peer, request = *election] {
                        return std::pair{peer.first, transport.send_request_vote(peer.first, request)};
                    }));
                }
                for (auto& request : requests) {
                    try {
                        const auto [peer, response] = request.get();
                        std::lock_guard lock(node_mutex);
                        node.handle_request_vote_response(peer, response);
                    } catch (const raftkv::TransportError&) {
                    }
                }
            }
            if (heartbeat.has_value()) {
                std::vector<std::future<std::pair<raftkv::NodeId, raftkv::AppendEntriesResponse>>> requests;
                requests.reserve(configuration.peer_endpoints.size());
                for (const auto peer : configuration.peer_endpoints) {
                    requests.push_back(std::async(std::launch::async, [&transport, peer, request = *heartbeat] {
                        return std::pair{peer.first, transport.send_append_entries(peer.first, request)};
                    }));
                }
                for (auto& request : requests) {
                    try {
                        const auto [peer, response] = request.get();
                        static_cast<void>(peer);
                        std::lock_guard lock(node_mutex);
                        if (response.term > node.current_term()) node.observe_higher_term(response.term);
                    } catch (const raftkv::TransportError&) {
                    }
                }
            }
            std::vector<std::pair<raftkv::NodeId, raftkv::AppendEntriesRequest>> replication;
            {
                std::lock_guard lock(node_mutex);
                for (const auto peer : node.peers()) {
                    if (const auto request = node.replication_request(peer); request.has_value()) {
                        replication.emplace_back(peer, *request);
                    }
                }
            }
            std::vector<std::future<std::tuple<raftkv::NodeId, raftkv::AppendEntriesRequest, raftkv::AppendEntriesResponse>>> replications;
            replications.reserve(replication.size());
            for (const auto& [peer, request] : replication) {
                replications.push_back(std::async(std::launch::async, [&transport, peer, request] {
                    return std::tuple{peer, request, transport.send_append_entries(peer, request)};
                }));
            }
            for (auto& replication_request : replications) {
                try {
                    auto [peer, request, response] = replication_request.get();
                    std::lock_guard lock(node_mutex);
                    node.handle_replication_response(peer, request, response);
                } catch (const raftkv::TransportError&) {
                }
            }
            std::lock_guard lock(node_mutex);
            advertised_term.store(node.current_term());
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
