#include "client/client.hpp"

#include <algorithm>
#include <thread>

namespace raftkv {

Client::Client(std::vector<NodeId> nodes, std::map<NodeId, KvService*> services,
               ClientOptions options)
    : nodes_(std::move(nodes)), services_(std::move(services)), options_(options) {}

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

WriteResult Client::put(std::string key, std::string value) {
    const auto started = std::chrono::steady_clock::now();
    WriteResult last{.error = ServiceError::Timeout};
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        if (std::chrono::steady_clock::now() - started >= options_.timeout) return last;
        for (const auto node : attempt_order()) {
            const auto service = services_.find(node);
            if (service == services_.end() || service->second == nullptr) continue;
            last = service->second->put(key, value);
            if (last.ok()) { remember_leader(node); return last; }
            if (!retryable(last.error)) return last;
        }
        if (options_.backoff > std::chrono::milliseconds::zero()) std::this_thread::sleep_for(options_.backoff);
    }
    return last;
}

WriteResult Client::erase(std::string key) {
    const auto started = std::chrono::steady_clock::now();
    WriteResult last{.error = ServiceError::Timeout};
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        if (std::chrono::steady_clock::now() - started >= options_.timeout) return last;
        for (const auto node : attempt_order()) {
            const auto service = services_.find(node);
            if (service == services_.end() || service->second == nullptr) continue;
            last = service->second->erase(key);
            if (last.ok()) { remember_leader(node); return last; }
            if (!retryable(last.error)) return last;
        }
        if (options_.backoff > std::chrono::milliseconds::zero()) std::this_thread::sleep_for(options_.backoff);
    }
    return last;
}

WriteResult Client::compare_and_set(std::string key, std::string expected_value, std::string new_value) {
    const auto started = std::chrono::steady_clock::now();
    WriteResult last{.error = ServiceError::Timeout};
    const auto attempts = std::max<std::size_t>(1, options_.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        if (std::chrono::steady_clock::now() - started >= options_.timeout) return last;
        for (const auto node : attempt_order()) {
            const auto service = services_.find(node);
            if (service == services_.end() || service->second == nullptr) continue;
            last = service->second->compare_and_set(key, expected_value, new_value);
            if (last.ok()) { remember_leader(node); return last; }
            if (!retryable(last.error)) return last;
        }
        if (options_.backoff > std::chrono::milliseconds::zero()) std::this_thread::sleep_for(options_.backoff);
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
        if (options_.backoff > std::chrono::milliseconds::zero()) std::this_thread::sleep_for(options_.backoff);
    }
    return last;
}

std::optional<NodeId> Client::leader_hint() const noexcept { return leader_hint_; }

} // namespace raftkv
