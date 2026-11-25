#include "network/http_server.hpp"

#include "network/transport.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <cctype>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <sstream>
#include <stdexcept>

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

    std::size_t content_length = 0;
    std::string header;
    while (std::getline(headers, header)) {
        if (!header.empty() && header.back() == '\r') header.pop_back();
        const auto separator = header.find(':');
        if (separator == std::string::npos) continue;
        auto name = header.substr(0, separator);
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (name == "content-length") content_length = std::stoull(header.substr(separator + 1));
        request.headers[name] = header.substr(separator + 1);
    }
    if (content_length > 16 * 1024 * 1024) throw TransportError("HTTP body is too large");
    const auto body_start = header_end + 4;
    if (raw.size() < body_start + content_length) throw TransportError("incomplete HTTP body");
    request.body = raw.substr(body_start, content_length);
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
        if (name == "content-length") return std::stoull(line.substr(separator + 1));
    }
    return 0;
}

void handle_client(int fd, const HttpServer::Handler& handler,
                   const HttpServer::StreamHandler& stream_handler,
                   const std::atomic<bool>& running) {
    std::string raw;
    std::array<char, 4096> buffer{};
    while (raw.find("\r\n\r\n") == std::string::npos && raw.size() <= 16 * 1024 * 1024) {
        const auto count = ::recv(fd, buffer.data(), buffer.size(), 0);
        if (count <= 0) return;
        raw.append(buffer.data(), static_cast<std::size_t>(count));
    }
    const auto header_end = raw.find("\r\n\r\n");
    const auto content_length = content_length_from_headers(raw, header_end);
    while (raw.size() < header_end + 4 + content_length && raw.size() <= 16 * 1024 * 1024) {
        const auto count = ::recv(fd, buffer.data(), buffer.size(), 0);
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
    if (running_.exchange(true)) return;
    try {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ < 0) throw TransportError(std::strerror(errno));
        int reuse = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port_);
        if (::inet_pton(AF_INET, host_.c_str(), &address.sin_addr) != 1) {
            throw TransportError("invalid HTTP IPv4 address");
        }
        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0 ||
            ::listen(listen_fd_, 32) < 0) {
            throw TransportError(std::strerror(errno));
        }
        sockaddr_in bound{};
        socklen_t length = sizeof(bound);
        if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&bound), &length) < 0) {
            throw TransportError(std::strerror(errno));
        }
        port_ = ntohs(bound.sin_port);
        accept_thread_ = std::thread(&HttpServer::accept_loop, this);
    } catch (...) {
        if (listen_fd_ >= 0) ::close(listen_fd_);
        listen_fd_ = -1;
        running_.store(false);
        throw;
    }
}

void HttpServer::stop() {
    if (!running_.exchange(false)) return;
    ::shutdown(listen_fd_, SHUT_RDWR);
    ::close(listen_fd_);
    listen_fd_ = -1;
    if (accept_thread_.joinable()) accept_thread_.join();

    {
        std::lock_guard lock(clients_mutex_);
        for (const auto client : client_fds_) ::shutdown(client, SHUT_RDWR);
    }
    for (auto& client_thread : client_threads_) {
        if (client_thread.joinable()) client_thread.join();
    }
    client_threads_.clear();
}

std::uint16_t HttpServer::port() const noexcept { return port_; }

void HttpServer::accept_loop() {
    while (running_) {
        const int client = ::accept(listen_fd_, nullptr, nullptr);
        if (client < 0) continue;
        client_threads_.emplace_back([this, client] { handle_client(client); });
    }
}

void HttpServer::handle_client(int client) {
    {
        std::lock_guard lock(clients_mutex_);
        client_fds_.insert(client);
    }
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
