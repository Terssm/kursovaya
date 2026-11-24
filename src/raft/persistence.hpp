#pragma once

#include "common/types.hpp"

#include <filesystem>
#include <optional>
#include <stdexcept>
#include <vector>

namespace raftkv {

struct PersistentState {
    Term current_term{0};
    std::optional<NodeId> voted_for;
    LogIndex commit_index{0};
    std::vector<LogEntry> log;
};

class PersistenceError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class RaftPersistence {
public:
    explicit RaftPersistence(std::filesystem::path path) : path_(std::move(path)) {}

    PersistentState load() const;
    void save(const PersistentState& state) const;

private:
    std::filesystem::path path_;
};

} // namespace raftkv
