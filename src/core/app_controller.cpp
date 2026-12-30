#include "app_controller.hpp"
#include "patch_engine.hpp"
#include "process_freeze.hpp"
#include "win32_error.hpp"
#include <tlhelp32.h>
#include <fstream>
#include <sstream>
#include <string_view>

namespace heimdall {
namespace {
class Snapshot {
public:
    Snapshot(DWORD flags, DWORD pid = 0) : handle(CreateToolhelp32Snapshot(flags, pid)) {
        if (handle == INVALID_HANDLE_VALUE) throw win32Error("CreateToolhelp32Snapshot");
    }
    ~Snapshot() { CloseHandle(handle); }
    HANDLE handle;
};
DWORD gameProcess(DWORD preferred) {
    Snapshot snapshot(TH32CS_SNAPPROCESS);
    PROCESSENTRY32W entry{}; entry.dwSize = sizeof(entry);
    DWORD found = 0;
    if (!Process32FirstW(snapshot.handle, &entry)) throw win32Error("Process32FirstW");
    do {
        if (_wcsicmp(entry.szExeFile, L"GoWR.exe") == 0) {
            if (entry.th32ProcessID == preferred) return preferred;
            if (!found) found = entry.th32ProcessID;
        }
    } while (Process32NextW(snapshot.handle, &entry));
    if (GetLastError() != ERROR_NO_MORE_FILES) throw win32Error("Process32NextW");
    return found;
}
Address imageBase(DWORD pid) {
    Snapshot snapshot(TH32CS_SNAPMODULE, pid);
    MODULEENTRY32W module{}; module.dwSize = sizeof(module);
    if (!Module32FirstW(snapshot.handle, &module)) {
        if (GetLastError() == ERROR_NO_MORE_FILES) return 0;
        throw win32Error("Module32FirstW");
    }
    do {
        if (_wcsicmp(module.szModule, L"GoWR.exe") == 0)
            return reinterpret_cast<Address>(module.modBaseAddr);
    } while (Module32NextW(snapshot.handle, &module));
    if (GetLastError() != ERROR_NO_MORE_FILES) throw win32Error("Module32NextW");
    return 0;
}
// The only native interval that caches a matching slot handle before loading
// its owner is cac1a4..cac1aa (including the pending conditional jump).
// A frozen thread in that interval must finish
// before the handle/owner pair can be removed. Remote objects remain allocated.
bool readersIdle(DWORD pid, Address base) {
    Snapshot snapshot(TH32CS_SNAPTHREAD);
    THREADENTRY32 entry{}; entry.dwSize = sizeof(entry);
    if (!Thread32First(snapshot.handle, &entry)) throw win32Error("Thread32First");
    do {
        if (entry.th32OwnerProcessID != pid) continue;
        const auto thread = OpenThread(THREAD_GET_CONTEXT, FALSE, entry.th32ThreadID);
        if (!thread) throw win32Error("OpenThread(context)");
        CONTEXT context{}; context.ContextFlags = CONTEXT_CONTROL;
        const auto ok = GetThreadContext(thread, &context);
        const auto error = GetLastError();
        CloseHandle(thread);
        if (!ok) throw win32Error("GetThreadContext", error);
        if (context.Rip >= base + 0xcac1a4 && context.Rip <= base + 0xcac1aa) return false;
    } while (Thread32Next(snapshot.handle, &entry));
    if (GetLastError() != ERROR_NO_MORE_FILES) throw win32Error("Thread32Next");
    return true;
}
}

AppController::AppController(const std::filesystem::path& directory)
    : store_(directory / "config.ini"), journal_(directory / "recovery.bin"),
      logPath_(directory / "HeimdallReflex.log"), config_(store_.load()), saved_(journal_.load()) {
    connection(ConnectionState::WaitingForGame);
}

void AppController::diagnostic(const std::string& key, const std::string& line) {
    if (diagnostics_.contains(key)) return;
    std::ofstream log(logPath_, std::ios::app);
    log << line << '\n';
    log.flush(); log.close();
    if (log) diagnostics_.insert(key);
}

void AppController::connection(ConnectionState value) {
    state_.conn = value;
    state_.enabled = transaction_ && transaction_->active();
    state_.hasBackupSnapshot = transaction_ != nullptr;
    state_.mode = config_.mode;
    state_.omniDirectional = config_.omniDirectional;
    state_.soundFeedback = config_.soundFeedback;
    state_.hotkeyVk = config_.hotkeyVk;
    state_.hotkeyMods = config_.hotkeyMods;
    state_.processId = memory_ ? memory_->identity().pid : 0;
    switch (value) {
    case ConnectionState::WaitingForGame:
        state_.statusHeadline = L"等待游戏启动"; state_.detailLine = L"GoWR-6685700 · F9 快速切换"; break;
    case ConnectionState::PrivilegeDenied:
        state_.statusHeadline = L"需要管理员权限"; state_.detailLine = L"请以与游戏相同的权限运行工具"; break;
    case ConnectionState::VersionMismatch:
        state_.statusHeadline = L"版本不匹配 · 已保护"; state_.detailLine = L"仅支持 GoWR-6685700（详见日志）"; break;
    case ConnectionState::WaitingForHero:
        state_.statusHeadline = L"等待奎托斯载入"; state_.detailLine = L"当前非奎托斯或动作表未就绪"; break;
    case ConnectionState::AttachedStandby:
        state_.statusHeadline = L"已连接 · 原版判定"; state_.detailLine = L"GoWR-6685700 · F9 开启"; break;
    case ConnectionState::Armed:
        state_.statusHeadline = L"完美弹反已开启";
        state_.detailLine = config_.mode == ParryMode::AutoPerfectParry ? L"全自动 · 无需按住 LB/L1" :
            config_.omniDirectional ? L"举盾必完美 · 全向下次举盾生效" : L"举盾必完美 · 按住 LB/L1"; break;
    }
}

void AppController::recover() {
    if (!saved_) return;
    if (saved_->process != memory_->identity()) {
        journal_.remove(); saved_.reset(); return;
    }
    if (saved_->imageBase != base_ || saved_->heroDcb != hero_->dcb)
        throw std::runtime_error("Recovery belongs to an unloaded hero; restart the game before removing recovery.bin");
    memory_->enableWriting();
    bool removeRecord = false;
    {
        ProcessFreeze freeze(memory_->handle());
        const auto patch = PatchTransaction::inspectPrefix(*memory_, saved_->edits);
        if (patch.state == PatchState::Conflict) {
            freeze.release();
            throw std::runtime_error("Game bytes conflict with recovery.bin; snapshot retained");
        }
        requested_ = patch.state == PatchState::Applied;
        if (patch.state == PatchState::Original) removeRecord = true;
        else {
            transaction_ = std::make_unique<PatchTransaction>(*memory_, saved_->edits, patch.touched);
            config_.mode = saved_->mode;
            config_.omniDirectional = saved_->omniDirectional;
            if (!requested_ && readersIdle(memory_->identity().pid, base_)) {
                transaction_->rollback();
                removeRecord = true;
            }
        }
        freeze.release();
    }
    if (removeRecord) { journal_.remove(); transaction_.reset(); }
    saved_.reset();
}

bool AppController::disable() {
    if (!transaction_) return true;
    {
        ProcessFreeze freeze(memory_->handle());
        const auto patch = PatchTransaction::inspectPrefix(*memory_, transaction_->snapshot());
        if (patch.state == PatchState::Conflict || patch.touched != transaction_->applied()) {
            freeze.release();
            throw std::runtime_error("Patched fields changed; recovery snapshot retained");
        }
        if (!readersIdle(memory_->identity().pid, base_)) { freeze.release(); return false; }
        transaction_->rollback();
        freeze.release();
    }
    journal_.remove();
    transaction_.reset();
    return true;
}

bool AppController::enable() {
    memory_->enableWriting();
    const auto current = VersionGuard::findHero(*memory_, base_);
    if (!current || current != hero_ || !VersionGuard::matchesHero(*memory_, *current)) return false;
    if (!unpublishedArena_) unpublishedArena_ = memory_->allocate(PatchEngine::arenaSize);
    const auto arena = unpublishedArena_;
    const auto plan = PatchEngine::prepare(*memory_, base_, *hero_, config_.mode, config_.omniDirectional, arena);
    if (!memory_->write(arena, plan.data.data(), plan.data.size())) throw memoryError("Write unpublished patch data", arena);
    auto staged = std::make_unique<PatchTransaction>(*memory_);
    for (const auto& edit : plan.edits) staged->stage(edit);
    // Flush the undo record before publishing any game-owned pointer or field.
    journal_.save({memory_->identity(), base_, hero_->dcb, config_.mode, config_.omniDirectional, plan.edits});
    try {
        ProcessFreeze freeze(memory_->handle());
        if (readersIdle(memory_->identity().pid, base_) &&
            PatchEngine::matchesContext(*memory_, base_, *hero_, plan) &&
            PatchTransaction::inspect(*memory_, staged->snapshot()) == PatchState::Original) {
            staged->commit();
            unpublishedArena_ = 0; // Published objects live until the game exits.
        }
        freeze.release();
    } catch (...) {
        // Freeze has already unwound. Keep the original error even if removing
        // an unused record fails; an uncertain/partly applied patch keeps it.
        if (!staged->active()) {
            try { journal_.remove(); } catch (...) { }
        } else unpublishedArena_ = 0;
        throw;
    }
    if (!staged->active()) {
        journal_.remove();
        return false;
    }
    transaction_ = std::move(staged);
    return true;
}

void AppController::processExited() {
    transaction_.reset(); memory_.reset(); hero_.reset(); saved_.reset();
    unpublishedArena_ = 0;
    requested_ = false; journal_.remove();
    diagnostics_.clear();
    connection(ConnectionState::WaitingForGame);
}

void AppController::waitForRead(ConnectionState waiting) {
    if (!memory_->alive()) processExited();
    else if (!transaction_) connection(waiting);
}

void AppController::poll() {
    if (memory_ && !memory_->alive()) { processExited(); return; }
    if (!memory_) {
        const auto pid = gameProcess(saved_ ? saved_->process.pid : 0);
        if (!pid) { connection(ConnectionState::WaitingForGame); return; }
        try {
            memory_ = std::make_unique<ProcessMemory>(pid);
            base_ = imageBase(pid);
            if (!base_) { memory_.reset(); connection(ConnectionState::WaitingForGame); return; }
        } catch (const Win32Error& error) {
            memory_.reset();
            if (error.code == ERROR_ACCESS_DENIED) { connection(ConnectionState::PrivilegeDenied); return; }
            if (error.code == ERROR_INVALID_PARAMETER || error.code == ERROR_PARTIAL_COPY ||
                error.code == ERROR_BAD_LENGTH) {
                connection(ConnectionState::WaitingForGame); return;
            }
            throw;
        }
    }
    const auto image = VersionGuard::inspectImage(*memory_, base_);
    if (image.readFailed) { waitForRead(ConnectionState::WaitingForGame); return; }
    if (!image.matched) {
        std::ostringstream line;
        line << "[diag] image_mismatch pid=" << memory_->identity().pid << std::hex
             << " base=0x" << image.base << " reason=" << image.reason;
        if (image.headersRead)
            line << " ts=0x" << image.timestamp << " imgSize=0x" << image.imageSize
                 << " optBase=0x" << image.optionalImageBase;
        line << std::dec << " anchor=" << image.failedAnchorIndex;
        diagnostic(line.str(), line.str());
        connection(ConnectionState::VersionMismatch);
        return;
    }
    bool heroReadFailed = false;
    const auto current = VersionGuard::findHero(*memory_, base_, &heroReadFailed);
    if (heroReadFailed) { waitForRead(ConnectionState::WaitingForHero); return; }
    const auto hero = current ? VersionGuard::inspectHero(*memory_, *current) : HeroInspection{};
    if (hero.readFailed) { waitForRead(ConnectionState::WaitingForHero); return; }
    if (hero_ && hero_ != current && transaction_) {
        requested_ = false;
        if (!disable()) return;
    }
    hero_ = current;
    if (!hero_) { connection(ConnectionState::WaitingForHero); return; }
    if (!hero.matched) {
        std::ostringstream key;
        key << "hero_unmatched pid=" << memory_->identity().pid << " reason=" << hero.reason
             << " moves=" << hero.moveCount << " globals=" << hero.globalBranchCount
             << " failedMoveIdx=" << hero.failedMoveIndex;
        if (std::string_view(hero.reason) == "move_name") key << std::hex << " nameHash=0x" << hero.actualMoveName;
        std::ostringstream line;
        line << "[diag] " << key.str() << std::hex << " dcb=0x" << hero.dcb;
        diagnostic(key.str(), line.str());
        connection(ConnectionState::WaitingForHero);
        return;
    }
    diagnostics_.clear();
    recover();
    if ((!requested_ || reconfigure_) && transaction_) {
        if (!disable()) { state_.detailLine = L"等待当前命中判定结束"; return; }
    }
    if (requested_ && !transaction_) {
        if (!enable()) {
            connection(ConnectionState::AttachedStandby);
            state_.detailLine = L"等待主角状态稳定";
            return;
        }
    }
    reconfigure_ = false;
    connection(transaction_ ? ConnectionState::Armed : ConnectionState::AttachedStandby);
}

void AppController::toggle() {
    if (state_.conn != ConnectionState::AttachedStandby && state_.conn != ConnectionState::Armed) return;
    requested_ = !requested_;
    poll();
}
void AppController::configure(UserConfig config) {
    reconfigure_ = reconfigure_ || (transaction_ &&
        (config.mode != config_.mode || config.omniDirectional != config_.omniDirectional));
    config_ = config; store_.save(config_); poll();
}
void AppController::requestStop() { requested_ = false; poll(); }

} // namespace heimdall
