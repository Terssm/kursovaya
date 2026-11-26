#include "serialization/json.hpp"

#include <cctype>
#include <limits>
#include <utility>
#include <cstdlib>

namespace raftkv::json {
namespace {

class Parser {
public:
    explicit Parser(const std::string& input) : input_(input) {}

    std::optional<Value> parse_document() {
        const auto result = value();
        whitespace();
        return result && position_ == input_.size() ? result : std::nullopt;
    }

private:
    const std::string& input_;
    std::size_t position_{0};

    void whitespace() {
        while (position_ < input_.size() &&
               std::isspace(static_cast<unsigned char>(input_[position_]))) ++position_;
    }

    bool consume(char expected) {
        whitespace();
        if (position_ >= input_.size() || input_[position_] != expected) return false;
        ++position_;
        return true;
    }

    std::optional<Value> value() {
        whitespace();
        if (position_ >= input_.size()) return std::nullopt;
        if (input_[position_] == '"') {
            const auto parsed = string();
            return parsed ? std::optional<Value>(Value{Value::Storage{*parsed}}) : std::nullopt;
        }
        if (input_[position_] == '{') return object();
        if (input_[position_] == '[') return array();
        if (input_.compare(position_, 4, "true") == 0) {
            position_ += 4;
            return Value{Value::Storage{true}};
        }
        if (input_.compare(position_, 5, "false") == 0) {
            position_ += 5;
            return Value{Value::Storage{false}};
        }
        if (input_.compare(position_, 4, "null") == 0) {
            position_ += 4;
            return Value{};
        }
        if (input_[position_] == '-' || (input_[position_] >= '0' && input_[position_] <= '9')) {
            const auto begin = position_;
            if (input_[position_] == '-') ++position_;
            if (position_ >= input_.size()) return std::nullopt;
            if (input_[position_] == '0') {
                ++position_;
                if (position_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[position_]))) return std::nullopt;
            } else {
                if (input_[position_] < '1' || input_[position_] > '9') return std::nullopt;
                while (position_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[position_]))) ++position_;
            }
            bool fractional = false;
            if (position_ < input_.size() && input_[position_] == '.') {
                fractional = true;
                ++position_;
                const auto fraction_begin = position_;
                while (position_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[position_]))) ++position_;
                if (fraction_begin == position_) return std::nullopt;
            }
            if (position_ < input_.size() && (input_[position_] == 'e' || input_[position_] == 'E')) {
                fractional = true;
                ++position_;
                if (position_ < input_.size() && (input_[position_] == '+' || input_[position_] == '-')) ++position_;
                const auto exponent_begin = position_;
                while (position_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[position_]))) ++position_;
                if (exponent_begin == position_) return std::nullopt;
            }
            const auto token = input_.substr(begin, position_ - begin);
            if (fractional || token.front() == '-') {
                char* end = nullptr;
                const auto parsed = std::strtod(token.c_str(), &end);
                if (end == nullptr || *end != '\0') return std::nullopt;
                return Value{Value::Storage{parsed}};
            }
            std::uint64_t number = 0;
            for (const char character : token) {
                const auto digit = static_cast<std::uint64_t>(character - '0');
                if (number > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) return std::nullopt;
                number = number * 10 + digit;
            }
            return Value{Value::Storage{number}};
        }
        return std::nullopt;
    }

    std::optional<std::string> string() {
        whitespace();
        if (position_ >= input_.size() || input_[position_++] != '"') return std::nullopt;
        std::string result;
        while (position_ < input_.size()) {
            const auto character = input_[position_++];
            if (character == '"') return result;
            if (static_cast<unsigned char>(character) < 0x20) return std::nullopt;
            if (character != '\\') {
                result.push_back(character);
                continue;
            }
            if (position_ >= input_.size()) return std::nullopt;
            const auto escaped = input_[position_++];
            switch (escaped) {
            case '"': result.push_back('"'); break;
            case '\\': result.push_back('\\'); break;
            case '/': result.push_back('/'); break;
            case 'b': result.push_back('\b'); break;
            case 'f': result.push_back('\f'); break;
            case 'n': result.push_back('\n'); break;
            case 'r': result.push_back('\r'); break;
            case 't': result.push_back('\t'); break;
            case 'u': {
                if (position_ + 4 > input_.size()) return std::nullopt;
                unsigned int codepoint = 0;
                for (int index = 0; index < 4; ++index) {
                    const auto digit = input_[position_++];
                    codepoint <<= 4;
                    if (digit >= '0' && digit <= '9') codepoint += digit - '0';
                    else if (digit >= 'a' && digit <= 'f') codepoint += digit - 'a' + 10;
                    else if (digit >= 'A' && digit <= 'F') codepoint += digit - 'A' + 10;
                    else return std::nullopt;
                }
                if (codepoint >= 0xd800 && codepoint <= 0xdbff) {
                    if (position_ + 6 > input_.size() || input_[position_] != '\\' || input_[position_ + 1] != 'u') return std::nullopt;
                    position_ += 2;
                    unsigned int low = 0;
                    for (int index = 0; index < 4; ++index) {
                        const auto digit = input_[position_++];
                        low <<= 4;
                        if (digit >= '0' && digit <= '9') low += digit - '0';
                        else if (digit >= 'a' && digit <= 'f') low += digit - 'a' + 10;
                        else if (digit >= 'A' && digit <= 'F') low += digit - 'A' + 10;
                        else return std::nullopt;
                    }
                    if (low < 0xdc00 || low > 0xdfff) return std::nullopt;
                    codepoint = 0x10000 + ((codepoint - 0xd800) << 10) + (low - 0xdc00);
                } else if (codepoint >= 0xdc00 && codepoint <= 0xdfff) return std::nullopt;
                if (codepoint <= 0x7f) result.push_back(static_cast<char>(codepoint));
                else if (codepoint <= 0x7ff) {
                    result.push_back(static_cast<char>(0xc0 | (codepoint >> 6)));
                    result.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
                } else if (codepoint <= 0xffff) {
                    result.push_back(static_cast<char>(0xe0 | (codepoint >> 12)));
                    result.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
                    result.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
                } else {
                    result.push_back(static_cast<char>(0xf0 | (codepoint >> 18)));
                    result.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3f)));
                    result.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
                    result.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
                }
                break;
            }
            default: return std::nullopt;
            }
        }
        return std::nullopt;
    }

    std::optional<Value> object() {
        if (!consume('{')) return std::nullopt;
        Value::Object result;
        whitespace();
        if (consume('}')) return Value{Value::Storage{std::move(result)}};
        while (true) {
            const auto key = string();
            if (!key || !consume(':')) return std::nullopt;
            const auto item = value();
            if (!item || !result.emplace(*key, *item).second) return std::nullopt;
            if (consume('}')) return Value{Value::Storage{std::move(result)}};
            if (!consume(',')) return std::nullopt;
        }
    }

    std::optional<Value> array() {
        if (!consume('[')) return std::nullopt;
        Value::Array result;
        whitespace();
        if (consume(']')) return Value{Value::Storage{std::move(result)}};
        while (true) {
            const auto item = value();
            if (!item) return std::nullopt;
            result.push_back(*item);
            if (consume(']')) return Value{Value::Storage{std::move(result)}};
            if (!consume(',')) return std::nullopt;
        }
    }
};

} // namespace

std::optional<Value> parse(const std::string& input) { return Parser(input).parse_document(); }

std::string escape(const std::string& value) {
    std::string result;
    for (const char character : value) {
        switch (character) {
        case '"': result += "\\\""; break;
        case '\\': result += "\\\\"; break;
        case '\b': result += "\\b"; break;
        case '\f': result += "\\f"; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        case '\t': result += "\\t"; break;
        default: result.push_back(character); break;
        }
    }
    return result;
}

} // namespace raftkv::json
