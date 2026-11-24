#include "storage/state_machine.hpp"

namespace raftkv {

ApplyResult KeyValueStateMachine::apply(const LogEntry& entry) {
    switch (entry.command.type) {
    case CommandType::Put:
        storage_.put(entry.command.key, entry.command.value);
        return {.success = true};
    case CommandType::Delete:
        storage_.erase(entry.command.key);
        return {.success = true};
    case CommandType::CompareAndSet:
        if (storage_.get(entry.command.key).value_or("") != entry.command.expected_value) {
            return {.success = false};
        }
        storage_.put(entry.command.key, entry.command.value);
        return {.success = true};
    case CommandType::TransactionCommit: {
        for (const auto& operation : entry.command.transaction_operations) {
            if (storage_.get(operation.key).value_or("") != operation.expected_value) {
                return {.success = false};
            }
        }
        for (const auto& operation : entry.command.transaction_operations) {
            if (operation.type == CommandType::Delete) storage_.erase(operation.key);
            else storage_.put(operation.key, operation.value);
        }
        return {.success = true};
    }
    }
    return {.success = false};
}

} // namespace raftkv
