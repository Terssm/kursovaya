#include "raft/persistence.hpp"

#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace raftkv {
namespace {

constexpr std::uint32_t kMagic = 0x52414654; // RAFT
constexpr std::uint32_t kVersion = 2;

template <typename T>
void write_value(std::ostream& output, T value) {
    output.write(reinterpret_cast<const char*>(&value), sizeof(value));
    if (!output) throw PersistenceError("failed to write persistent state");
}

template <typename T>
T read_value(std::istream& input) {
    T value{};
    input.read(reinterpret_cast<char*>(&value), sizeof(value));
    if (!input) throw PersistenceError("corrupted persistent state");
    return value;
}

void write_string(std::ostream& output, const std::string& value) {
    write_value<std::uint64_t>(output, value.size());
    output.write(value.data(), static_cast<std::streamsize>(value.size()));
    if (!output) throw PersistenceError("failed to write persistent string");
}

std::string read_string(std::istream& input) {
    const auto size = read_value<std::uint64_t>(input);
    if (size > 16 * 1024 * 1024) throw PersistenceError("persistent string is too large");
    std::string value(size, '\0');
    input.read(value.data(), static_cast<std::streamsize>(size));
    if (!input) throw PersistenceError("corrupted persistent string");
    return value;
}

void write_command(std::ostream& output, const Command& command) {
    write_value<std::uint8_t>(output, static_cast<std::uint8_t>(command.type));
    write_string(output, command.key);
    write_string(output, command.value);
    write_string(output, command.expected_value);
    write_string(output, command.request_identity.client_id);
    write_string(output, command.request_identity.request_id);
    write_value<std::uint64_t>(output, command.transaction_operations.size());
    for (const auto& operation : command.transaction_operations) {
        write_value<std::uint8_t>(output, static_cast<std::uint8_t>(operation.type));
        write_string(output, operation.key);
        write_string(output, operation.value);
        write_string(output, operation.expected_value);
    }
}

void validate_state(const PersistentState& state) {
    if (state.commit_index > state.log.size()) {
        throw PersistenceError("commit index exceeds persistent log");
    }
    for (std::size_t position = 0; position < state.log.size(); ++position) {
        const auto& entry = state.log[position];
        const auto expected_index = static_cast<LogIndex>(position + 1);
        if (entry.index != expected_index) {
            throw PersistenceError("persistent log indexes are not contiguous");
        }
        if (entry.term > state.current_term) {
            throw PersistenceError("persistent log term exceeds current term");
        }
    }
}

Command read_command(std::istream& input, std::uint32_t version) {
    const auto type = read_value<std::uint8_t>(input);
    if (type > static_cast<std::uint8_t>(CommandType::TransactionCommit)) {
        throw PersistenceError("invalid command type");
    }
    Command command{
        .type = static_cast<CommandType>(type),
        .key = read_string(input),
        .value = read_string(input),
        .expected_value = read_string(input),
        .transaction_operations = {}};
    if (version >= 2) {
        command.request_identity = {read_string(input), read_string(input)};
    }
    const auto count = read_value<std::uint64_t>(input);
    if (count > 100000) throw PersistenceError("too many transaction operations");
    command.transaction_operations.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t index = 0; index < count; ++index) {
        const auto operation_type = read_value<std::uint8_t>(input);
        if (operation_type > static_cast<std::uint8_t>(CommandType::Delete)) {
            throw PersistenceError("invalid transaction operation type");
        }
        command.transaction_operations.push_back({
            .type = static_cast<CommandType>(operation_type),
            .key = read_string(input),
            .value = read_string(input),
            .expected_value = read_string(input)});
    }
    return command;
}

} // namespace

PersistentState RaftPersistence::load() const {
    std::ifstream input(path_, std::ios::binary);
    if (!input) throw PersistenceError("cannot open persistent state");
    if (read_value<std::uint32_t>(input) != kMagic) {
        throw PersistenceError("invalid persistent state header");
    }
    const auto version = read_value<std::uint32_t>(input);
    if (version < 1 || version > kVersion) throw PersistenceError("unsupported persistent state version");

    PersistentState state;
    state.current_term = read_value<Term>(input);
    if (read_value<std::uint8_t>(input) != 0) state.voted_for = read_value<NodeId>(input);
    state.commit_index = read_value<LogIndex>(input);
    const auto count = read_value<std::uint64_t>(input);
    if (count > 1000000) throw PersistenceError("persistent log is too large");
    state.log.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t index = 0; index < count; ++index) {
        state.log.push_back({read_value<Term>(input), read_value<LogIndex>(input), read_command(input, version)});
    }
    validate_state(state);
    return state;
}

void RaftPersistence::save(const PersistentState& state) const {
    validate_state(state);
    if (path_.has_parent_path()) std::filesystem::create_directories(path_.parent_path());
    const auto temporary = path_.string() + ".tmp";
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output) throw PersistenceError("cannot create persistent state");
    write_value<std::uint32_t>(output, kMagic);
    write_value<std::uint32_t>(output, kVersion);
    write_value<Term>(output, state.current_term);
    write_value<std::uint8_t>(output, state.voted_for.has_value() ? 1 : 0);
    if (state.voted_for.has_value()) write_value<NodeId>(output, state.voted_for.value());
    write_value<LogIndex>(output, state.commit_index);
    write_value<std::uint64_t>(output, state.log.size());
    for (const auto& entry : state.log) {
        write_value<Term>(output, entry.term);
        write_value<LogIndex>(output, entry.index);
        write_command(output, entry.command);
    }
    output.flush();
    if (!output) throw PersistenceError("failed to flush persistent state");
    output.close();
    std::filesystem::rename(temporary, path_);
}

} // namespace raftkv
