#pragma once

#include "types.hpp"

#include <filesystem>

namespace heimdall {

class ConfigStore {
public:
    explicit ConfigStore(std::filesystem::path path);
    [[nodiscard]] UserConfig load() const;
    void save(const UserConfig& config) const;

private:
    std::filesystem::path path_;
};

} // namespace heimdall
