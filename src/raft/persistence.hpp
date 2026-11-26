#pragma once

#include "common/types.hpp"

#include <filesystem>
#include <optional>
#include <stdexcept>
#include <vector>
#include <utility>

namespace raftkv {

enum class PersistenceFailurePoint { None, FileSync, Rename, DirectorySync };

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
    explicit RaftPersistence(std::filesystem::path path);
    ~RaftPersistence();

    RaftPersistence(const RaftPersistence&) = delete;
    RaftPersistence& operator=(const RaftPersistence&) = delete;

    PersistentState load() const;
    void save(const PersistentState& state) const;
    void fail_next(PersistenceFailurePoint point) const noexcept;

private:
    std::filesystem::path path_;
    int lock_fd_{-1};
    mutable PersistenceFailurePoint failure_point_{PersistenceFailurePoint::None};
};

} // namespace raftkv
