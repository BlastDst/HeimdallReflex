#pragma once
#include "config_store.hpp"
#include "process_memory.hpp"
#include "recovery_journal.hpp"
#include "version_guard.hpp"
#include <memory>
#include <set>

namespace heimdall {

class AppController {
public:
    explicit AppController(const std::filesystem::path& directory);
    void poll();
    void toggle();
    void configure(UserConfig config);
    void requestStop();
    [[nodiscard]] const UserConfig& config() const { return config_; }
    [[nodiscard]] const UiStateSnapshot& state() const { return state_; }
    [[nodiscard]] bool stopped() const { return !transaction_ && !(saved_ && memory_ && memory_->alive() &&
            saved_->process == memory_->identity()); }
private:
    friend struct AppControllerTests;
    void connection(ConnectionState state);
    bool disable();
    bool enable();
    bool recover();
    bool retireUnloadedHero(std::span<const PatchEdit> edits);
    void processExited();
    void waitForRead(ConnectionState waiting);
    void diagnostic(const std::string& key, const std::string& line);
    ConfigStore store_;
    RecoveryJournal journal_;
    std::filesystem::path logPath_;
    std::set<std::string> diagnostics_;
    UserConfig config_;
    UiStateSnapshot state_;
    std::unique_ptr<ProcessMemory> memory_;
    std::optional<HeroState> hero_;
    Address base_ = 0;
    Address unpublishedArena_ = 0;
    std::unique_ptr<PatchTransaction> transaction_;
    std::optional<std::uint64_t> boundHandle_;
    std::optional<RecoveryRecord> saved_;
    bool stopping_ = false;
    bool requested_ = false;
    bool reconfigure_ = false;
};

} // namespace heimdall
