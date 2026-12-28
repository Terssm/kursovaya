#include "client/http_client.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace raftkv;

struct Configuration {
    std::vector<NodeId> nodes;
    std::map<NodeId, TcpEndpoint> endpoints;
    ClientOptions options;
};

[[noreturn]] void usage_error(const std::string& message) {
    throw std::invalid_argument(message);
}

void print_usage(std::ostream& output) {
    output << R"(Usage:
  raftkv_client --node <id=ipv4:port>... [options] <command> [arguments]

Options:
  --node <id=ipv4:port>  HTTP endpoint of a Raft node; repeat for all nodes
  --timeout-ms <number>  Total deadline for one logical operation (default: 5000)
  --attempts <number>    Maximum retry rounds (default: 5)
  --backoff-ms <number>  Delay between retry rounds (default: 50)

Commands:
  put <key> <value>
  get <key>
  delete <key>
  cas <key> <expected> <new-value>
  transaction <key> <value> [<key> <value> ...]

Examples:
  raftkv_client --node 1=192.168.1.101:6001 --node 2=192.168.1.102:6002 \
    --node 3=192.168.1.103:6003 --node 4=192.168.1.104:6004 \
    --node 5=192.168.1.105:6005 put example hello
  raftkv_client --node 1=192.168.1.101:6001 get example
)";
}

std::uint64_t parse_number(const std::string& value, const std::string& option) {
    std::size_t consumed = 0;
    try {
        const auto parsed = std::stoull(value, &consumed);
        if (consumed != value.size()) usage_error("invalid value for " + option);
        return parsed;
    } catch (const std::exception&) {
        usage_error("invalid value for " + option);
    }
}

TcpEndpoint parse_endpoint(const std::string& value) {
    const auto separator = value.rfind(':');
    if (separator == std::string::npos || separator == 0 || separator + 1 == value.size()) {
        usage_error("invalid endpoint: " + value);
    }
    const auto port = parse_number(value.substr(separator + 1), "endpoint port");
    if (port == 0 || port > 65535) usage_error("invalid endpoint port");
    return {.host = value.substr(0, separator), .port = static_cast<std::uint16_t>(port)};
}

Configuration parse_options(int& index, int argc, char* argv[]) {
    Configuration configuration;
    while (index < argc && std::string(argv[index]).rfind("--", 0) == 0) {
        const std::string option = argv[index++];
        if (option == "--help") {
            print_usage(std::cout);
            std::exit(0);
        }
        if (index >= argc) usage_error("missing value for " + option);
        const std::string value = argv[index++];
        if (option == "--node") {
            const auto separator = value.find('=');
            if (separator == std::string::npos || separator == 0 || separator + 1 == value.size()) {
                usage_error("invalid node: " + value);
            }
            const auto id = parse_number(value.substr(0, separator), "node id");
            if (id == 0 || id > UINT32_MAX || configuration.endpoints.contains(static_cast<NodeId>(id))) {
                usage_error("invalid or duplicate node id");
            }
            const auto node_id = static_cast<NodeId>(id);
            configuration.nodes.push_back(node_id);
            configuration.endpoints.emplace(node_id, parse_endpoint(value.substr(separator + 1)));
        } else if (option == "--timeout-ms") {
            configuration.options.timeout = std::chrono::milliseconds(parse_number(value, option));
        } else if (option == "--attempts") {
            configuration.options.max_attempts = static_cast<std::size_t>(parse_number(value, option));
        } else if (option == "--backoff-ms") {
            configuration.options.backoff = std::chrono::milliseconds(parse_number(value, option));
        } else {
            usage_error("unknown option: " + option);
        }
    }
    if (configuration.nodes.empty()) usage_error("at least one --node is required");
    return configuration;
}

const char* error_name(ServiceError error) noexcept {
    switch (error) {
    case ServiceError::None: return "None";
    case ServiceError::NotLeader: return "NotLeader";
    case ServiceError::NotCommitted: return "NotCommitted";
    case ServiceError::NoQuorum: return "NoQuorum";
    case ServiceError::Conflict: return "Conflict";
    case ServiceError::Timeout: return "Timeout";
    case ServiceError::InvalidRequest: return "InvalidRequest";
    }
    return "Unknown";
}

int print_write_result(const WriteResult& result) {
    if (!result.ok()) {
        std::cerr << "error=" << error_name(result.error) << '\n';
        return 1;
    }
    std::cout << "ok index=" << result.index << '\n';
    return 0;
}

int run_command(HttpClient& client, int argc, char* argv[], int index) {
    if (index >= argc) usage_error("a command is required");
    const std::string command = argv[index++];
    if (command == "put") {
        if (index + 2 != argc) usage_error("put requires <key> <value>");
        return print_write_result(client.put(argv[index], argv[index + 1]));
    }
    if (command == "get") {
        if (index + 1 != argc) usage_error("get requires <key>");
        const auto result = client.get(argv[index]);
        if (!result.ok()) {
            std::cerr << "error=" << error_name(result.error) << '\n';
            return 1;
        }
        if (result.value.has_value()) std::cout << "value=" << *result.value << '\n';
        else std::cout << "not_found\n";
        return 0;
    }
    if (command == "delete") {
        if (index + 1 != argc) usage_error("delete requires <key>");
        return print_write_result(client.erase(argv[index]));
    }
    if (command == "cas") {
        if (index + 3 != argc) usage_error("cas requires <key> <expected> <new-value>");
        return print_write_result(client.compare_and_set(argv[index], argv[index + 1], argv[index + 2]));
    }
    if (command == "transaction") {
        if (index >= argc || ((argc - index) % 2) != 0) {
            usage_error("transaction requires one or more <key> <value> pairs");
        }
        HttpTransaction transaction(client);
        while (index < argc) {
            const std::string key = argv[index++];
            const std::string value = argv[index++];
            transaction.write(key, value);
        }
        return print_write_result(transaction.commit());
    }
    usage_error("unknown command: " + command);
}

} // namespace

int main(int argc, char* argv[]) {
    try {
        if (argc == 1) {
            print_usage(std::cerr);
            return 2;
        }
        int index = 1;
        auto configuration = parse_options(index, argc, argv);
        HttpClient client(std::move(configuration.nodes), std::move(configuration.endpoints), configuration.options);
        return run_command(client, argc, argv, index);
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        std::cerr << "Use --help for usage.\n";
        return 2;
    }
}
