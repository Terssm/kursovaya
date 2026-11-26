#include "client/client.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <unistd.h>

namespace raftkv {

namespace {
void sleep_backoff(std::chrono::milliseconds backoff,
                   std::chrono::steady_clock::time_point deadline) {
    if (backoff <= std::chrono::milliseconds::zero()) return;
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    if (remaining > std::chrono::milliseconds::zero()) std::this_thread::sleep_for(std::min(backoff, remaining));
}
}

Client::Client(std::vector<NodeId> nodes, std::map<NodeId, KvService*> services,
               ClientOptions options)
    : nodes_(std::move(nodes)), services_(std::move(services)), options_(options) {
    static std::atomic<std::uint64_t> counter{1};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    client_id_ = "client-" + std::to_string(static_cast<unsigned long long>(::getpid())) +
        "-" + std::to_string(stamp) + "-" + std::to_string(counter.fetch_add(1));
}

std::vector<NodeId> Client::attempt_order() const {
    std::vector<NodeId> order;
    order.reserve(nodes_.size());
    if (leader_hint_.has_value() && services_.contains(leader_hint_.value())) {
        order.push_back(leader_hint_.value());
    }
    for (const auto node : nodes_) {
        if (std::find(order.begin(), order.end(), node) == order.end()) order.push_back(node);
    }
    return order;
}

bool Client::retryable(ServiceError error) const noexcept {
    return error == ServiceError::NotLeader || error == ServiceError::NotCommitted ||
        error == ServiceError::NoQuorum || error == ServiceError::Timeout;
}

void Client::remember_leader(NodeId node) { leader_hint_ = node; }

RequestIdentity Client::next_identity() {
    return {.client_id = client_id_, .request_id = std::to_string(next_request_id_++)};
}

WriteResult Client::put(std::string key, std::string value) {
    const auto started = std::chrono::steady_clock::now();
    WriteResult last{.error = ServiceError::Timeout};
    const auto identity = next_identity();
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        if (std::chrono::steady_clock::now() - started >= options_.timeout) return last;
        for (const auto node : attempt_order()) {
            const auto service = services_.find(node);
            if (service == services_.end() || service->second == nullptr) continue;
            last = service->second->put(key, value, identity);
            if (last.ok()) { remember_leader(node); return last; }
            if (!retryable(last.error)) return last;
        }
        sleep_backoff(options_.backoff, started + options_.timeout);
    }
    return last;
}

WriteResult Client::erase(std::string key) {
    const auto started = std::chrono::steady_clock::now();
    WriteResult last{.error = ServiceError::Timeout};
    const auto identity = next_identity();
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        if (std::chrono::steady_clock::now() - started >= options_.timeout) return last;
        for (const auto node : attempt_order()) {
            const auto service = services_.find(node);
            if (service == services_.end() || service->second == nullptr) continue;
            last = service->second->erase(key, identity);
            if (last.ok()) { remember_leader(node); return last; }
            if (!retryable(last.error)) return last;
        }
        sleep_backoff(options_.backoff, started + options_.timeout);
    }
    return last;
}

WriteResult Client::compare_and_set(std::string key, std::string expected_value, std::string new_value) {
    return compare_and_set_with_presence(std::move(key), std::move(expected_value),
                                         std::move(new_value), true);
}

WriteResult Client::compare_and_set_with_presence(std::string key, std::string expected_value,
                                                  std::string new_value, bool expected_present) {
    const auto started = std::chrono::steady_clock::now();
    WriteResult last{.error = ServiceError::Timeout};
    const auto identity = next_identity();
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        if (std::chrono::steady_clock::now() - started >= options_.timeout) return last;
        for (const auto node : attempt_order()) {
            const auto service = services_.find(node);
            if (service == services_.end() || service->second == nullptr) continue;
            last = service->second->compare_and_set(key, expected_value, new_value, identity,
                                                    expected_present);
            if (last.ok()) { remember_leader(node); return last; }
            if (!retryable(last.error)) return last;
        }
        sleep_backoff(options_.backoff, started + options_.timeout);
    }
    return last;
}

ReadResult Client::get(const std::string& key) {
    const auto started = std::chrono::steady_clock::now();
    ReadResult last{.error = ServiceError::Timeout, .value = std::nullopt};
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        if (std::chrono::steady_clock::now() - started >= options_.timeout) return last;
        for (const auto node : attempt_order()) {
            const auto service = services_.find(node);
            if (service == services_.end() || service->second == nullptr) continue;
            last = service->second->get(key);
            if (last.ok()) { remember_leader(node); return last; }
            if (!retryable(last.error)) return last;
        }
        sleep_backoff(options_.backoff, started + options_.timeout);
    }
    return last;
}

std::optional<NodeId> Client::leader_hint() const noexcept { return leader_hint_; }

} // namespace raftkv
