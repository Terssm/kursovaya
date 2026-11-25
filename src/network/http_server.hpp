#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace raftkv {

struct HttpRequest {
    std::string method;
    std::string target;
    std::string body;
    std::map<std::string, std::string> headers;
};

struct HttpResponse {
    int status{200};
    std::string content_type{"application/json"};
    std::string body;
    std::map<std::string, std::string> headers;
};

class HttpServer final {
public:
    using Handler = std::function<HttpResponse(const HttpRequest&)>;
    using StreamHandler = std::function<void(int, const HttpRequest&, const std::atomic<bool>&)>;

    HttpServer(std::string host, std::uint16_t port, Handler handler,
               StreamHandler stream_handler = {});
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    void start();
    void stop();
    std::uint16_t port() const noexcept;

private:
    std::string host_;
    std::uint16_t port_{0};
    Handler handler_;
    StreamHandler stream_handler_;
    int listen_fd_{-1};
    std::atomic<bool> running_{false};
    std::thread accept_thread_;
    std::mutex clients_mutex_;
    std::set<int> client_fds_;
    std::vector<std::thread> client_threads_;

    void accept_loop();
    void handle_client(int client);
};

} // namespace raftkv
