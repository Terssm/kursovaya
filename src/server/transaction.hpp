#pragma once

#include "server/kv_service.hpp"

#include <string>
#include <optional>
#include <unordered_map>
#include <vector>

namespace raftkv {

class Transaction {
public:
    explicit Transaction(KvService& service) : service_(service) {}

    ReadResult read(const std::string& key);
    void write(std::string key, std::string value);
    void erase(std::string key);
    WriteResult commit();
    void abort() noexcept;
    bool active() const noexcept { return active_; }

private:
    KvService& service_;
    bool active_{true};
    std::vector<TransactionOperation> operations_;
    std::unordered_map<std::string, std::string> expected_values_;
    std::optional<ServiceError> pending_error_;
};

} // namespace raftkv
