#pragma once
#include "patch_transaction.hpp"
#include "process_memory.hpp"
#include "types.hpp"
#include <filesystem>
#include <optional>

namespace heimdall {

struct RecoveryRecord {
    ProcessIdentity process;
    Address imageBase;
    Address heroDcb;
    ParryMode mode;
    bool omniDirectional;
    std::vector<PatchEdit> edits;
};

class RecoveryJournal {
public:
    explicit RecoveryJournal(std::filesystem::path path) : path_(std::move(path)) {}
    void save(const RecoveryRecord& record) const;
    [[nodiscard]] std::optional<RecoveryRecord> load() const;
    void remove() const;
private:
    std::filesystem::path path_;
};

} // namespace heimdall
