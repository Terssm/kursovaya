#include "storage/state_machine.hpp"

namespace raftkv {

namespace {
bool matches_expected(const Storage& storage, const TransactionOperation& operation) {
    const auto current = storage.get(operation.key);
    return current.has_value() == operation.expected_present &&
        (!operation.expected_present || current.value() == operation.expected_value);
}
}

ApplyResult KeyValueStateMachine::apply(const LogEntry& entry) {
    switch (entry.command.type) {
    case CommandType::Put:
        storage_.put(entry.command.key, entry.command.value);
        return {.success = true};
    case CommandType::Delete:
        storage_.erase(entry.command.key);
        return {.success = true};
    case CommandType::CompareAndSet:
        {
            const auto current = storage_.get(entry.command.key);
            const bool matches = entry.command.expected_present
                ? current.has_value() && current.value() == entry.command.expected_value
                : !current.has_value();
            if (!matches) return {.success = false};
        }
        storage_.put(entry.command.key, entry.command.value);
        return {.success = true};
    case CommandType::TransactionCommit: {
        for (const auto& dependency : entry.command.transaction_read_set) {
            if (!matches_expected(storage_, dependency)) {
                return {.success = false};
            }
        }
        for (const auto& operation : entry.command.transaction_operations) {
            if (!matches_expected(storage_, operation)) {
                return {.success = false};
            }
        }
        for (const auto& operation : entry.command.transaction_operations) {
            if (operation.type == CommandType::Delete) storage_.erase(operation.key);
            else storage_.put(operation.key, operation.value);
        }
        return {.success = true};
    }
    case CommandType::Noop:
        return {.success = true};
    }
    return {.success = false};
}

} // namespace raftkv
