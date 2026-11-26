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
#include <mutex>
#include <set>
#include <vector>
#include <memory>
#include <optional>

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
    void set_link_blocked(NodeId peer, bool blocked);
    void set_link_delay(NodeId peer, std::chrono::milliseconds delay);

    RequestVoteResponse send_request_vote(NodeId target, const RequestVoteRequest& request) override;
    AppendEntriesResponse send_append_entries(NodeId target, const AppendEntriesRequest& request) override;

private:
    NodeId node_id_;
    TcpEndpoint endpoint_;
    std::map<NodeId, TcpEndpoint> peers_;
    std::chrono::milliseconds timeout_;
    RequestVoteHandler request_vote_handler_;
    AppendEntriesHandler append_entries_handler_;
    std::atomic<int> listen_fd_{-1};
    std::uint16_t bound_port_{0};
    std::atomic<bool> running_{false};
    std::thread accept_thread_;
    std::mutex clients_mutex_;
    std::set<int> client_fds_;
    struct ClientWorker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::vector<ClientWorker> client_threads_;
    mutable std::mutex lifecycle_mutex_;
    struct LinkFault {
        bool blocked{false};
        std::chrono::milliseconds delay{0};
    };
    std::map<NodeId, LinkFault> link_faults_;
    mutable std::mutex link_faults_mutex_;

    void accept_loop();
    void reap_finished_clients();
    void apply_link_fault(NodeId peer, std::chrono::steady_clock::time_point deadline) const;
};

} // namespace raftkv
