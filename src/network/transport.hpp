#pragma once

#include "common/types.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <atomic>

namespace raftkv {

class Transport {
public:
    virtual ~Transport() = default;
    virtual RequestVoteResponse send_request_vote(NodeId target, const RequestVoteRequest& request) = 0;
    virtual AppendEntriesResponse send_append_entries(NodeId target, const AppendEntriesRequest& request) = 0;
};

struct TcpEndpoint {
    std::string host;
    std::uint16_t port{0};
};

class TransportError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class TcpTransport final : public Transport {
public:
    using RequestVoteHandler = std::function<RequestVoteResponse(const RequestVoteRequest&)>;
    using AppendEntriesHandler = std::function<AppendEntriesResponse(const AppendEntriesRequest&)>;

    TcpTransport(NodeId node_id, TcpEndpoint endpoint, std::map<NodeId, TcpEndpoint> peers,
                 std::chrono::milliseconds timeout = std::chrono::milliseconds{500});
    ~TcpTransport() override;

    TcpTransport(const TcpTransport&) = delete;
    TcpTransport& operator=(const TcpTransport&) = delete;

    void set_request_vote_handler(RequestVoteHandler handler);
    void set_append_entries_handler(AppendEntriesHandler handler);
    void start();
    void stop();
    std::uint16_t port() const noexcept;
    void set_peer_endpoint(NodeId peer, TcpEndpoint endpoint);

    RequestVoteResponse send_request_vote(NodeId target, const RequestVoteRequest& request) override;
    AppendEntriesResponse send_append_entries(NodeId target, const AppendEntriesRequest& request) override;

private:
    NodeId node_id_;
    TcpEndpoint endpoint_;
    std::map<NodeId, TcpEndpoint> peers_;
    std::chrono::milliseconds timeout_;
    RequestVoteHandler request_vote_handler_;
    AppendEntriesHandler append_entries_handler_;
    int listen_fd_{-1};
    std::uint16_t bound_port_{0};
    std::atomic<bool> running_{false};
    std::thread accept_thread_;

    void accept_loop();
};

} // namespace raftkv
