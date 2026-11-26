#include "network/http_server.hpp"

#include "network/transport.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <cctype>
#include <netinet/in.h>
#include <sys/socket.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <sstream>
#include <stdexcept>
#include <optional>
#include <limits>

namespace raftkv {
namespace {

class SocketGuard {
public:
    explicit SocketGuard(int fd) noexcept : fd_(fd) {}
    ~SocketGuard() { if (fd_ >= 0) ::close(fd_); }
    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;
    int get() const noexcept { return fd_; }
private:
    int fd_;
};

const char* reason_phrase(int status) noexcept {
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default: return "Error";
    }
}

void write_all(int fd, const std::string& value) {
    std::size_t offset = 0;
    while (offset < value.size()) {
        const auto count = ::send(fd, value.data() + offset, value.size() - offset, MSG_NOSIGNAL);
        if (count <= 0) throw TransportError(std::strerror(errno));
        offset += static_cast<std::size_t>(count);
    }
}

HttpRequest parse_request(const std::string& raw) {
    const auto header_end = raw.find("\r\n\r\n");
    if (header_end == std::string::npos) throw TransportError("incomplete HTTP request");
    std::istringstream headers(raw.substr(0, header_end));
    std::string request_line;
    if (!std::getline(headers, request_line)) throw TransportError("invalid HTTP request");
    if (!request_line.empty() && request_line.back() == '\r') request_line.pop_back();
    std::istringstream line(request_line);
    HttpRequest request;
    std::string version;
    if (!(line >> request.method >> request.target >> version) || version != "HTTP/1.1") {
        throw TransportError("invalid HTTP request line");
    }

    std::optional<std::size_t> content_length;
    std::string header;
    while (std::getline(headers, header)) {
        if (!header.empty() && header.back() == '\r') header.pop_back();
        const auto separator = header.find(':');
        if (separator == std::string::npos) continue;
        auto name = header.substr(0, separator);
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        auto value = header.substr(separator + 1);
        while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.erase(value.begin());
        if (name == "transfer-encoding") throw TransportError("transfer encoding is unsupported");
        if (name == "content-length") {
            if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
                throw TransportError("invalid content length");
            std::size_t parsed = 0;
            try {
                const auto parsed_value = std::stoull(value);
                if (parsed_value > std::numeric_limits<std::size_t>::max()) throw std::out_of_range("length");
                parsed = static_cast<std::size_t>(parsed_value);
            } catch (...) { throw TransportError("invalid content length"); }
            if (content_length.has_value() && content_length.value() != parsed)
                throw TransportError("conflicting content length");
            content_length = parsed;
        }
        if (!request.headers.emplace(name, value).second && name != "content-length")
            throw TransportError("duplicate HTTP header");
    }
    const auto body_length = content_length.value_or(0);
    const auto body_start = header_end + 4;
    if (body_length > 16 * 1024 * 1024) throw TransportError("HTTP body is too large");
    if (raw.size() < body_start + body_length) throw TransportError("incomplete HTTP body");
    request.body = raw.substr(body_start, body_length);
    return request;
}

std::size_t content_length_from_headers(const std::string& raw, std::size_t header_end) {
    std::istringstream headers(raw.substr(0, header_end));
    std::string line;
    std::getline(headers, line); // request line
    while (std::getline(headers, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto separator = line.find(':');
        if (separator == std::string::npos) continue;
        auto name = line.substr(0, separator);
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (name == "transfer-encoding") throw TransportError("transfer encoding is unsupported");
        if (name == "content-length") {
            const auto value = line.substr(separator + 1);
            if (value.empty() || value.find_first_not_of("0123456789 \t") != std::string::npos)
                throw TransportError("invalid content length");
            return std::stoull(value);
        }
    }
    return 0;
}

void handle_client(int fd, const HttpServer::Handler& handler,
                   const HttpServer::StreamHandler& stream_handler,
                   const std::atomic<bool>& running) {
    std::string raw;
    std::array<char, 4096> buffer{};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    const auto receive = [&]() -> ssize_t {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) throw TransportError("HTTP request deadline expired");
        pollfd descriptor{fd, POLLIN, 0};
        const auto result = ::poll(&descriptor, 1, static_cast<int>(std::min<std::int64_t>(remaining, 60000)));
        if (result <= 0) throw TransportError(result == 0 ? "HTTP request deadline expired" : std::strerror(errno));
        if ((descriptor.revents & (POLLERR | POLLNVAL)) != 0) throw TransportError("HTTP client closed");
        return ::recv(fd, buffer.data(), buffer.size(), 0);
    };
    constexpr std::size_t max_header_size = 64 * 1024;
    while (raw.find("\r\n\r\n") == std::string::npos && raw.size() <= max_header_size) {
        const auto count = receive();
        if (count <= 0) return;
        raw.append(buffer.data(), static_cast<std::size_t>(count));
    }
    const auto header_end = raw.find("\r\n\r\n");
    if (header_end == std::string::npos) throw TransportError("HTTP headers are too large");
    const auto content_length = content_length_from_headers(raw, header_end);
    while (raw.size() < header_end + 4 + content_length && raw.size() <= 16 * 1024 * 1024) {
        const auto count = receive();
        if (count <= 0) return;
        raw.append(buffer.data(), static_cast<std::size_t>(count));
    }
    const auto request = parse_request(raw);
    if (stream_handler && request.method == "GET" && request.target == "/api/events") {
        stream_handler(fd, request, running);
        return;
    }
    const auto response = handler(request);
    std::ostringstream output;
    output << "HTTP/1.1 " << response.status << ' ' << reason_phrase(response.status) << "\r\n"
           << "Content-Type: " << response.content_type << "\r\n"
           << "Content-Length: " << response.body.size() << "\r\n";
    for (const auto& [name, value] : response.headers) output << name << ": " << value << "\r\n";
    output << "Connection: close\r\n\r\n" << response.body;
    write_all(fd, output.str());
}

} // namespace

HttpServer::HttpServer(std::string host, std::uint16_t port, Handler handler,
                       StreamHandler stream_handler)
    : host_(std::move(host)), port_(port), handler_(std::move(handler)),
      stream_handler_(std::move(stream_handler)) {}

HttpServer::~HttpServer() { stop(); }

void HttpServer::start() {
    std::lock_guard lifecycle_lock(lifecycle_mutex_);
    if (running_.exchange(true)) return;
    try {
        const int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        listen_fd_.store(listen_fd, std::memory_order_release);
        if (listen_fd < 0) throw TransportError(std::strerror(errno));
        int reuse = 1;
        ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port_);
        if (::inet_pton(AF_INET, host_.c_str(), &address.sin_addr) != 1) {
            throw TransportError("invalid HTTP IPv4 address");
        }
        if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0 ||
            ::listen(listen_fd, 32) < 0) {
            throw TransportError(std::strerror(errno));
        }
        sockaddr_in bound{};
        socklen_t length = sizeof(bound);
        if (::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&bound), &length) < 0) {
            throw TransportError(std::strerror(errno));
        }
        port_ = ntohs(bound.sin_port);
        client_threads_.reserve(64);
        accept_thread_ = std::thread(&HttpServer::accept_loop, this);
    } catch (...) {
        const auto failed_fd = listen_fd_.exchange(-1, std::memory_order_acq_rel);
        if (failed_fd >= 0) ::close(failed_fd);
        running_.store(false);
        throw;
    }
}

void HttpServer::stop() {
    std::unique_lock lifecycle_lock(lifecycle_mutex_);
    if (!running_.exchange(false)) return;
    // Keep the descriptor value stable until accept_loop has exited. The
    // shutdown wakes accept without racing a concurrent read of listen_fd_.
    const auto listen_fd = listen_fd_.load(std::memory_order_acquire);
    if (listen_fd >= 0) {
        ::shutdown(listen_fd, SHUT_RDWR);
    }
    if (accept_thread_.joinable()) accept_thread_.join();
    listen_fd_.store(-1, std::memory_order_release);
    if (listen_fd >= 0) ::close(listen_fd);

    {
        std::lock_guard lock(clients_mutex_);
        for (const auto client : client_fds_) ::shutdown(client, SHUT_RDWR);
    }
    std::lock_guard workers_lock(workers_mutex_);
    for (auto& worker : client_threads_) {
        if (worker.thread.joinable()) worker.thread.join();
    }
    client_threads_.clear();
}

std::uint16_t HttpServer::port() const noexcept { return port_; }

void HttpServer::accept_loop() {
    while (running_) {
        reap_finished_workers();
        int listen_fd = -1;
        listen_fd = listen_fd_.load(std::memory_order_acquire);
        if (listen_fd < 0) break;
        const int client = ::accept(listen_fd, nullptr, nullptr);
        if (client < 0) continue;
        {
            std::lock_guard lock(clients_mutex_);
            if (client_fds_.size() >= 64) {
                ::shutdown(client, SHUT_RDWR);
                ::close(client);
                continue;
            }
            client_fds_.insert(client);
        }
        auto done = std::make_shared<std::atomic<bool>>(false);
        try {
            std::lock_guard workers_lock(workers_mutex_);
            client_threads_.push_back({std::thread([this, client, done] {
                timeval timeout{0, 500000};
                ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
                ::setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
                handle_client(client);
                done->store(true);
            }), done});
        } catch (...) {
            ::shutdown(client, SHUT_RDWR);
            ::close(client);
            std::lock_guard lock(clients_mutex_);
            client_fds_.erase(client);
        }
    }
}

void HttpServer::reap_finished_workers() {
    std::lock_guard workers_lock(workers_mutex_);
    for (auto iterator = client_threads_.begin(); iterator != client_threads_.end();) {
        if (!iterator->done->load()) {
            ++iterator;
            continue;
        }
        if (iterator->thread.joinable()) iterator->thread.join();
        iterator = client_threads_.erase(iterator);
    }
}

void HttpServer::handle_client(int client) {
    SocketGuard guard(client);
    try {
        raftkv::handle_client(client, handler_, stream_handler_, running_);
    } catch (...) {
        // The connection is closed; malformed requests do not stop the server.
    }
    std::lock_guard lock(clients_mutex_);
    client_fds_.erase(client);
}

} // namespace raftkv
