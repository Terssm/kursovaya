#pragma once

#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>
#include <cstdint>
#include <utility>

namespace raftkv::json {

class Value {
public:
    using Object = std::map<std::string, Value>;
    using Array = std::vector<Value>;
    using Storage = std::variant<std::nullptr_t, bool, std::uint64_t, double, std::string, Object, Array>;

    Value() : value_(nullptr) {}
    explicit Value(Storage value) : value_(std::move(value)) {}

    bool is_object() const noexcept { return std::holds_alternative<Object>(value_); }
    bool is_array() const noexcept { return std::holds_alternative<Array>(value_); }
    bool is_null() const noexcept { return std::holds_alternative<std::nullptr_t>(value_); }
    bool is_string() const noexcept { return std::holds_alternative<std::string>(value_); }
    bool is_bool() const noexcept { return std::holds_alternative<bool>(value_); }
    bool is_number() const noexcept { return std::holds_alternative<std::uint64_t>(value_); }
    bool is_numeric() const noexcept {
        return std::holds_alternative<std::uint64_t>(value_) || std::holds_alternative<double>(value_);
    }
    const Object* object() const noexcept { return std::get_if<Object>(&value_); }
    const Array* array() const noexcept { return std::get_if<Array>(&value_); }
    const std::string* string() const noexcept { return std::get_if<std::string>(&value_); }
    const bool* boolean() const noexcept { return std::get_if<bool>(&value_); }
    const std::uint64_t* number() const noexcept { return std::get_if<std::uint64_t>(&value_); }

private:
    Storage value_;
};

std::optional<Value> parse(const std::string& input);
std::string escape(const std::string& value);

} // namespace raftkv::json
