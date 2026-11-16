#pragma once

#include <optional>
#include <string>
#include <unordered_map>

namespace raftkv {

class Storage {
public:
    virtual ~Storage() = default;
    virtual void put(std::string key, std::string value) = 0;
    virtual bool erase(const std::string& key) = 0;
    virtual std::optional<std::string> get(const std::string& key) const = 0;
    virtual bool contains(const std::string& key) const = 0;
    virtual std::size_t size() const = 0;
};

class InMemoryStorage final : public Storage {
public:
    void put(std::string key, std::string value) override;
    bool erase(const std::string& key) override;
    std::optional<std::string> get(const std::string& key) const override;
    bool contains(const std::string& key) const override;
    std::size_t size() const override;

private:
    std::unordered_map<std::string, std::string> values_;
};

} // namespace raftkv
