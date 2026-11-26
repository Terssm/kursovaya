#include "raft/persistence.hpp"

#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <utility>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <sstream>
#include <vector>
#include <sys/file.h>

namespace raftkv {
namespace {

constexpr std::uint32_t kMagic = 0x52414654; // RAFT
constexpr std::uint32_t kVersion = 5;

std::uint64_t checksum(const std::string& data) noexcept {
    std::uint64_t value = 1469598103934665603ULL;
    for (const unsigned char byte : data) {
        value ^= byte;
        value *= 1099511628211ULL;
    }
    return value;
}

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

void sync_file(const std::filesystem::path& path, bool inject_failure) {
    if (inject_failure) throw PersistenceError("injected file sync failure");
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) throw PersistenceError(std::string("cannot open snapshot for fsync: ") + std::strerror(errno));
    if (::fsync(fd) != 0) {
        const auto error = std::strerror(errno);
        ::close(fd);
        throw PersistenceError("cannot fsync snapshot: " + std::string(error));
    }
    ::close(fd);
}

void sync_directory(const std::filesystem::path& path, bool inject_failure) {
    if (inject_failure) throw PersistenceError("injected directory sync failure");
    const auto directory = path.has_parent_path() ? path.parent_path() : std::filesystem::path{"."};
    const int fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY);
    if (fd < 0) throw PersistenceError(std::string("cannot open snapshot directory: ") + std::strerror(errno));
    if (::fsync(fd) != 0) {
        const auto error = std::strerror(errno);
        ::close(fd);
        throw PersistenceError("cannot fsync snapshot directory: " + std::string(error));
    }
    ::close(fd);
}

void write_command(std::ostream& output, const Command& command) {
    write_value<std::uint8_t>(output, static_cast<std::uint8_t>(command.type));
    write_string(output, command.key);
    write_string(output, command.value);
    write_string(output, command.expected_value);
    write_string(output, command.request_identity.client_id);
    write_string(output, command.request_identity.request_id);
    write_value<std::uint8_t>(output, command.expected_present ? 1 : 0);
    write_value<std::uint64_t>(output, command.transaction_operations.size());
    for (const auto& operation : command.transaction_operations) {
        write_value<std::uint8_t>(output, static_cast<std::uint8_t>(operation.type));
        write_string(output, operation.key);
        write_string(output, operation.value);
        write_string(output, operation.expected_value);
        write_value<std::uint8_t>(output, operation.expected_present ? 1 : 0);
    }
    write_value<std::uint64_t>(output, command.transaction_read_set.size());
    for (const auto& dependency : command.transaction_read_set) {
        write_string(output, dependency.key);
        write_string(output, dependency.expected_value);
        write_value<std::uint8_t>(output, dependency.expected_present ? 1 : 0);
    }
}

void validate_state(const PersistentState& state) {
    if (state.log.size() > kMaxPersistentLogEntries) {
        throw PersistenceError("persistent log is too large");
    }
    if (state.commit_index > state.log.size()) {
        throw PersistenceError("commit index exceeds persistent log");
    }
    for (std::size_t position = 0; position < state.log.size(); ++position) {
        const auto& entry = state.log[position];
        if (entry.command.transaction_operations.size() > kMaxTransactionItems ||
            entry.command.transaction_read_set.size() > kMaxTransactionItems) {
            throw PersistenceError("persistent transaction is too large");
        }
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
    if (type > static_cast<std::uint8_t>(CommandType::Noop)) {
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
    if (version >= 5) command.expected_present = read_value<std::uint8_t>(input) != 0;
    const auto count = read_value<std::uint64_t>(input);
    if (count > kMaxTransactionItems) throw PersistenceError("too many transaction operations");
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
            .expected_value = read_string(input),
            .expected_present = read_value<std::uint8_t>(input) != 0});
    }
    if (version >= 3) {
        const auto read_count = read_value<std::uint64_t>(input);
        if (read_count > kMaxTransactionItems) throw PersistenceError("too many transaction read dependencies");
        command.transaction_read_set.reserve(static_cast<std::size_t>(read_count));
        for (std::uint64_t index = 0; index < read_count; ++index) {
            command.transaction_read_set.push_back({CommandType::Put, read_string(input), {}, read_string(input),
                                                    read_value<std::uint8_t>(input) != 0});
        }
    }
    return command;
}

} // namespace

RaftPersistence::RaftPersistence(std::filesystem::path path) : path_(std::move(path)) {
    if (path_.has_parent_path()) std::filesystem::create_directories(path_.parent_path());
    const auto lock_path = path_.string() + ".lock";
    lock_fd_ = ::open(lock_path.c_str(), O_CREAT | O_RDWR, 0600);
    if (lock_fd_ < 0 || ::flock(lock_fd_, LOCK_EX | LOCK_NB) != 0) {
        if (lock_fd_ >= 0) ::close(lock_fd_);
        lock_fd_ = -1;
        throw PersistenceError("cannot acquire persistent state lock");
    }
}

RaftPersistence::~RaftPersistence() {
    if (lock_fd_ >= 0) {
        ::flock(lock_fd_, LOCK_UN);
        ::close(lock_fd_);
    }
}

PersistentState RaftPersistence::load() const {
    std::ifstream file(path_, std::ios::binary);
    if (!file) throw PersistenceError("cannot open persistent state");
    const std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (bytes.size() < sizeof(std::uint64_t)) throw PersistenceError("persistent state is truncated");
    const auto payload = bytes.substr(0, bytes.size() - sizeof(std::uint64_t));
    std::uint64_t stored_checksum = 0;
    std::memcpy(&stored_checksum, bytes.data() + payload.size(), sizeof(stored_checksum));
    std::istringstream input(payload, std::ios::in | std::ios::binary);
    if (checksum(payload) != stored_checksum) throw PersistenceError("persistent state checksum mismatch");
    if (!input) throw PersistenceError("cannot open persistent state");
    if (read_value<std::uint32_t>(input) != kMagic) {
        throw PersistenceError("invalid persistent state header");
    }
    const auto version = read_value<std::uint32_t>(input);
    if (version != kVersion) throw PersistenceError("unsupported persistent state version");

    PersistentState state;
    state.current_term = read_value<Term>(input);
    if (read_value<std::uint8_t>(input) != 0) state.voted_for = read_value<NodeId>(input);
    state.commit_index = read_value<LogIndex>(input);
    const auto count = read_value<std::uint64_t>(input);
    if (count > kMaxPersistentLogEntries) throw PersistenceError("persistent log is too large");
    state.log.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t index = 0; index < count; ++index) {
        state.log.push_back({read_value<Term>(input), read_value<LogIndex>(input), read_command(input, version)});
    }
    validate_state(state);
    input.peek();
    if (!input.eof()) throw PersistenceError("trailing persistent data");
    return state;
}

void RaftPersistence::save(const PersistentState& state) const {
    validate_state(state);
    if (path_.has_parent_path()) std::filesystem::create_directories(path_.parent_path());
    const auto temporary = path_.string() + ".tmp";
    std::ostringstream encoded(std::ios::binary);
    auto& output = encoded;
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
    if (!output) throw PersistenceError("failed to encode persistent state");
    const auto payload = encoded.str();
    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
    if (!file) throw PersistenceError("cannot create persistent state");
    file.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    write_value<std::uint64_t>(file, checksum(payload));
    file.flush();
    if (!file) throw PersistenceError("failed to flush persistent state");
    file.close();
    const auto failure = failure_point_;
    failure_point_ = PersistenceFailurePoint::None;
    sync_file(temporary, failure == PersistenceFailurePoint::FileSync);
    if (failure == PersistenceFailurePoint::Rename) {
        throw PersistenceError("injected rename failure");
    }
    std::filesystem::rename(temporary, path_);
    sync_directory(path_, failure == PersistenceFailurePoint::DirectorySync);
}

void RaftPersistence::fail_next(PersistenceFailurePoint point) const noexcept {
    failure_point_ = point;
}

} // namespace raftkv
