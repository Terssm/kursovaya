#include "network/transport.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <string>
#include <vector>

namespace raftkv {
namespace {

class UniqueSocket {
public:
    explicit UniqueSocket(int fd) noexcept : fd_(fd) {}
    ~UniqueSocket() {
        if (fd_ >= 0) ::close(fd_);
    }

    UniqueSocket(const UniqueSocket&) = delete;
    UniqueSocket& operator=(const UniqueSocket&) = delete;

    int get() const noexcept { return fd_; }

private:
    int fd_;
};

sockaddr_in resolve_endpoint(const TcpEndpoint& endpoint) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(endpoint.port);
    if (::inet_pton(AF_INET, endpoint.host.c_str(), &address.sin_addr) == 1) return address;

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* resolved = nullptr;
    const auto service = std::to_string(endpoint.port);
    const auto result = ::getaddrinfo(endpoint.host.c_str(), service.c_str(), &hints, &resolved);
    if (result != 0 || resolved == nullptr) {
        if (resolved != nullptr) ::freeaddrinfo(resolved);
        throw TransportError("invalid peer address: " + endpoint.host);
    }
    address = *reinterpret_cast<const sockaddr_in*>(resolved->ai_addr);
    ::freeaddrinfo(resolved);
    return address;
}

constexpr std::uint8_t kRequestVote = 1;
constexpr std::uint8_t kAppendEntries = 2;

void append_u64(std::vector<std::uint8_t>& data, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        data.push_back(static_cast<std::uint8_t>(value >> shift));
    }
}

std::uint64_t read_u64(const std::vector<std::uint8_t>& data, std::size_t& offset) {
    if (offset + 8 > data.size()) throw TransportError("invalid RPC payload");
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) value = (value << 8) | data[offset++];
    return value;
}

void append_u32(std::vector<std::uint8_t>& data, std::uint32_t value) {
    data.push_back(static_cast<std::uint8_t>(value >> 24));
    data.push_back(static_cast<std::uint8_t>(value >> 16));
    data.push_back(static_cast<std::uint8_t>(value >> 8));
    data.push_back(static_cast<std::uint8_t>(value));
}

std::uint32_t read_u32(const std::vector<std::uint8_t>& data, std::size_t& offset) {
    if (offset + 4 > data.size()) throw TransportError("invalid RPC payload");
    const auto value = (static_cast<std::uint32_t>(data[offset]) << 24) |
        (static_cast<std::uint32_t>(data[offset + 1]) << 16) |
        (static_cast<std::uint32_t>(data[offset + 2]) << 8) |
        data[offset + 3];
    offset += 4;
    return value;
}

void append_string(std::vector<std::uint8_t>& data, const std::string& value) {
    append_u32(data, static_cast<std::uint32_t>(value.size()));
    data.insert(data.end(), value.begin(), value.end());
}

std::string read_string(const std::vector<std::uint8_t>& data, std::size_t& offset) {
    const auto size = read_u32(data, offset);
    if (offset + size > data.size()) throw TransportError("invalid RPC string");
    std::string value(data.begin() + static_cast<std::ptrdiff_t>(offset),
                      data.begin() + static_cast<std::ptrdiff_t>(offset + size));
    offset += size;
    return value;
}

std::vector<std::uint8_t> encode_request_vote(const RequestVoteRequest& request) {
    std::vector<std::uint8_t> payload{kRequestVote};
    append_u64(payload, request.term);
    append_u32(payload, request.candidate_id);
    append_u64(payload, request.last_log_index);
    append_u64(payload, request.last_log_term);
    return payload;
}

std::vector<std::uint8_t> encode_append_entries(const AppendEntriesRequest& request) {
    std::vector<std::uint8_t> payload{kAppendEntries};
    append_u64(payload, request.term);
    append_u32(payload, request.leader_id);
    append_u64(payload, request.prev_log_index);
    append_u64(payload, request.prev_log_term);
    append_u32(payload, static_cast<std::uint32_t>(request.entries.size()));
    for (const auto& entry : request.entries) {
        append_u64(payload, entry.term);
        append_u64(payload, entry.index);
        payload.push_back(static_cast<std::uint8_t>(entry.command.type));
        append_string(payload, entry.command.key);
        append_string(payload, entry.command.value);
    append_string(payload, entry.command.expected_value);
        append_string(payload, entry.command.request_identity.client_id);
        append_string(payload, entry.command.request_identity.request_id);
        append_u32(payload, static_cast<std::uint32_t>(entry.command.transaction_operations.size()));
        for (const auto& operation : entry.command.transaction_operations) {
            payload.push_back(static_cast<std::uint8_t>(operation.type));
            append_string(payload, operation.key);
            append_string(payload, operation.value);
            append_string(payload, operation.expected_value);
        }
    }
    append_u64(payload, request.leader_commit);
    return payload;
}

void write_all(int fd, const void* buffer, std::size_t size) {
    const auto* bytes = static_cast<const std::uint8_t*>(buffer);
    while (size != 0) {
        const auto written = ::send(fd, bytes, size, MSG_NOSIGNAL);
        if (written <= 0) throw TransportError(std::strerror(errno));
        bytes += written;
        size -= static_cast<std::size_t>(written);
    }
}

void read_all(int fd, void* buffer, std::size_t size) {
    auto* bytes = static_cast<std::uint8_t*>(buffer);
    while (size != 0) {
        const auto received = ::recv(fd, bytes, size, 0);
        if (received <= 0) throw TransportError(received == 0 ? "connection closed" : std::strerror(errno));
        bytes += received;
        size -= static_cast<std::size_t>(received);
    }
}

std::vector<std::uint8_t> request(int fd, const std::vector<std::uint8_t>& payload) {
    const auto size = static_cast<std::uint32_t>(payload.size());
    std::array<std::uint8_t, 4> header{
        static_cast<std::uint8_t>(size >> 24), static_cast<std::uint8_t>(size >> 16),
        static_cast<std::uint8_t>(size >> 8), static_cast<std::uint8_t>(size)};
    write_all(fd, header.data(), header.size());
    write_all(fd, payload.data(), payload.size());
    read_all(fd, header.data(), header.size());
    const auto response_size = (static_cast<std::uint32_t>(header[0]) << 24) |
        (static_cast<std::uint32_t>(header[1]) << 16) | (static_cast<std::uint32_t>(header[2]) << 8) | header[3];
    if (response_size > 1024 * 1024) throw TransportError("RPC response is too large");
    std::vector<std::uint8_t> response(response_size);
    read_all(fd, response.data(), response.size());
    return response;
}

std::pair<Term, bool> decode_response(const std::vector<std::uint8_t>& response) {
    if (response.size() != 10 || response[0] != 0) throw TransportError("invalid RPC response");
    std::size_t offset = 1;
    return {read_u64(response, offset), response[offset] != 0};
}

void send_response(int fd, Term term, bool success) {
    std::vector<std::uint8_t> payload{0};
    append_u64(payload, term);
    payload.push_back(success ? 1 : 0);
    const auto size = static_cast<std::uint32_t>(payload.size());
    const std::array<std::uint8_t, 4> header{static_cast<std::uint8_t>(size >> 24), static_cast<std::uint8_t>(size >> 16),
        static_cast<std::uint8_t>(size >> 8), static_cast<std::uint8_t>(size)};
    write_all(fd, header.data(), header.size());
    write_all(fd, payload.data(), payload.size());
}

} // namespace

TcpTransport::TcpTransport(NodeId node_id, TcpEndpoint endpoint, std::map<NodeId, TcpEndpoint> peers,
                           std::chrono::milliseconds timeout)
    : node_id_(node_id), endpoint_(std::move(endpoint)), peers_(std::move(peers)), timeout_(timeout) {}

TcpTransport::~TcpTransport() { stop(); }

void TcpTransport::set_request_vote_handler(RequestVoteHandler handler) { request_vote_handler_ = std::move(handler); }
void TcpTransport::set_append_entries_handler(AppendEntriesHandler handler) { append_entries_handler_ = std::move(handler); }

void TcpTransport::start() {
    if (running_.exchange(true)) return;
    try {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ < 0) throw TransportError(std::strerror(errno));
        int reuse = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(endpoint_.port);
        if (::inet_pton(AF_INET, endpoint_.host.c_str(), &address.sin_addr) != 1) {
            throw TransportError("invalid IPv4 address");
        }
        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
            throw TransportError(std::strerror(errno));
        }
        if (::listen(listen_fd_, 16) < 0) throw TransportError(std::strerror(errno));
        sockaddr_in bound{};
        socklen_t length = sizeof(bound);
        if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&bound), &length) < 0) {
            throw TransportError(std::strerror(errno));
        }
        bound_port_ = ntohs(bound.sin_port);
        accept_thread_ = std::thread(&TcpTransport::accept_loop, this);
    } catch (...) {
        if (listen_fd_ >= 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
        running_.store(false);
        throw;
    }
}

void TcpTransport::stop() {
    if (!running_.exchange(false)) return;
    ::shutdown(listen_fd_, SHUT_RDWR);
    ::close(listen_fd_);
    listen_fd_ = -1;
    if (accept_thread_.joinable()) accept_thread_.join();
}

std::uint16_t TcpTransport::port() const noexcept { return bound_port_; }

void TcpTransport::set_peer_endpoint(NodeId peer, TcpEndpoint endpoint) {
    peers_[peer] = std::move(endpoint);
}

void TcpTransport::set_link_blocked(NodeId peer, bool blocked) {
    std::lock_guard lock(link_faults_mutex_);
    link_faults_[peer].blocked = blocked;
}

void TcpTransport::set_link_delay(NodeId peer, std::chrono::milliseconds delay) {
    if (delay < std::chrono::milliseconds::zero()) {
        throw std::invalid_argument("link delay cannot be negative");
    }
    std::lock_guard lock(link_faults_mutex_);
    link_faults_[peer].delay = delay;
}

void TcpTransport::apply_link_fault(NodeId peer) const {
    LinkFault fault;
    {
        std::lock_guard lock(link_faults_mutex_);
        const auto found = link_faults_.find(peer);
        if (found != link_faults_.end()) fault = found->second;
    }
    if (fault.blocked) throw TransportError("link blocked by test fault");
    if (fault.delay > std::chrono::milliseconds::zero()) std::this_thread::sleep_for(fault.delay);
}

RequestVoteResponse TcpTransport::send_request_vote(NodeId target, const RequestVoteRequest& value) {
    apply_link_fault(target);
    const auto peer = peers_.find(target);
    if (peer == peers_.end()) throw TransportError("unknown peer");
    UniqueSocket socket_fd(::socket(AF_INET, SOCK_STREAM, 0));
    if (socket_fd.get() < 0) throw TransportError(std::strerror(errno));
    const int fd = socket_fd.get();
    timeval timeout{static_cast<long>(timeout_.count() / 1000), static_cast<long>((timeout_.count() % 1000) * 1000)};
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    auto address = resolve_endpoint(peer->second);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
        throw TransportError(std::strerror(errno));
    }
    const auto response = request(fd, encode_request_vote(value));
    const auto decoded = decode_response(response);
    return RequestVoteResponse{.term = decoded.first, .vote_granted = decoded.second};
}

AppendEntriesResponse TcpTransport::send_append_entries(NodeId target, const AppendEntriesRequest& value) {
    apply_link_fault(target);
    const auto peer = peers_.find(target);
    if (peer == peers_.end()) throw TransportError("unknown peer");
    UniqueSocket socket_fd(::socket(AF_INET, SOCK_STREAM, 0));
    if (socket_fd.get() < 0) throw TransportError(std::strerror(errno));
    const int fd = socket_fd.get();
    auto address = resolve_endpoint(peer->second);
    timeval timeout{static_cast<long>(timeout_.count() / 1000), static_cast<long>((timeout_.count() % 1000) * 1000)};
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
        throw TransportError(std::strerror(errno));
    }
    const auto response = request(fd, encode_append_entries(value));
    const auto decoded = decode_response(response);
    return AppendEntriesResponse{.term = decoded.first, .success = decoded.second};
}

void TcpTransport::accept_loop() {
    while (running_) {
        const int client = ::accept(listen_fd_, nullptr, nullptr);
        if (client < 0) continue;
        try {
            std::array<std::uint8_t, 4> header{}; read_all(client, header.data(), header.size());
            const auto size = (static_cast<std::uint32_t>(header[0]) << 24) | (static_cast<std::uint32_t>(header[1]) << 16) |
                (static_cast<std::uint32_t>(header[2]) << 8) | header[3];
            if (size > 1024 * 1024) throw TransportError("RPC request is too large");
            std::vector<std::uint8_t> payload(size); read_all(client, payload.data(), payload.size());
            std::size_t offset = 1;
            if (payload.empty()) throw TransportError("empty RPC request");
            if (payload[0] == kRequestVote && request_vote_handler_) {
                const RequestVoteRequest request{read_u64(payload, offset), read_u32(payload, offset), read_u64(payload, offset), read_u64(payload, offset)};
                const auto response = request_vote_handler_(request); send_response(client, response.term, response.vote_granted);
            } else if (payload[0] == kAppendEntries && append_entries_handler_) {
                AppendEntriesRequest request{
                    .term = read_u64(payload, offset),
                    .leader_id = read_u32(payload, offset),
                    .prev_log_index = read_u64(payload, offset),
                    .prev_log_term = read_u64(payload, offset),
                    .entries = {},
                    .leader_commit = 0};
                const auto entry_count = read_u32(payload, offset);
                if (entry_count > 10000) throw TransportError("too many log entries");
                request.entries.reserve(entry_count);
                for (std::uint32_t index = 0; index < entry_count; ++index) {
                    request.entries.push_back(LogEntry{
                        .term = read_u64(payload, offset),
                        .index = read_u64(payload, offset),
                        .command = Command{
                            .type = static_cast<CommandType>(payload.at(offset++)),
                            .key = read_string(payload, offset),
                            .value = read_string(payload, offset),
                             .expected_value = read_string(payload, offset),
                             .transaction_operations = {},
                             .request_identity = {read_string(payload, offset), read_string(payload, offset)}}});
                    const auto operation_count = read_u32(payload, offset);
                    if (operation_count > 10000) throw TransportError("too many transaction operations");
                    request.entries.back().command.transaction_operations.reserve(operation_count);
                    for (std::uint32_t operation_index = 0; operation_index < operation_count; ++operation_index) {
                        request.entries.back().command.transaction_operations.push_back({
                            .type = static_cast<CommandType>(payload.at(offset++)),
                            .key = read_string(payload, offset),
                            .value = read_string(payload, offset),
                            .expected_value = read_string(payload, offset)});
                    }
                }
                request.leader_commit = read_u64(payload, offset);
                const auto response = append_entries_handler_(request); send_response(client, response.term, response.success);
            } else throw TransportError("unsupported RPC request");
        } catch (...) { ::shutdown(client, SHUT_RDWR); }
        ::close(client);
    }
}

} // namespace raftkv
