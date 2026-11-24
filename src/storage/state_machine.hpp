#pragma once

#include "common/types.hpp"
#include "storage/storage.hpp"

namespace raftkv {

struct ApplyResult {
    bool success{true};
};

class StateMachine {
public:
    virtual ~StateMachine() = default;
    virtual ApplyResult apply(const LogEntry& entry) = 0;
};

class KeyValueStateMachine final : public StateMachine {
public:
    explicit KeyValueStateMachine(Storage& storage) : storage_(storage) {}

    ApplyResult apply(const LogEntry& entry) override;

private:
    Storage& storage_;
};

} // namespace raftkv
