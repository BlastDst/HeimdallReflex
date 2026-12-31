#include "app_controller.hpp"
#include "patch_engine.hpp"
#include "gowr_offsets.hpp"
#include "process_freeze.hpp"
#include "win32_error.hpp"
#include <tlhelp32.h>
#include <fstream>
#include <sstream>
#include <string_view>
#include <algorithm>
#include <cstring>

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
        const auto thread = OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ThreadID);
        if (!thread) {
            const auto error = GetLastError();
            if (error == ERROR_INVALID_PARAMETER) continue;
            throw win32Error("OpenThread(context)", error);
        }
        CONTEXT context{}; context.ContextFlags = CONTEXT_CONTROL;
        const auto ok = GetThreadContext(thread, &context);
        const auto error = GetLastError();
        DWORD exitCode = STILL_ACTIVE;
        const bool exited = !ok && error != ERROR_ACCESS_DENIED && GetExitCodeThread(thread, &exitCode) &&
                            exitCode != STILL_ACTIVE;
        CloseHandle(thread);
        if (exited) continue;
        if (!ok) throw win32Error("GetThreadContext", error);
        if (context.Rip >= base + 0xcac1a4 && context.Rip <= base + 0xcac1aa) return false;
    } while (Thread32Next(snapshot.handle, &entry));
    if (GetLastError() != ERROR_NO_MORE_FILES) throw win32Error("Thread32Next");
    return true;
}

bool inGlobalSlots(Address base, Address address) {
    const auto first = base + gowr::globalBlockSlots;
    return address >= first && address < first + gowr::globalBlockSlotCount * 16;
}
bool isActivation(Address base, const PatchEdit& edit) {
    if (inGlobalSlots(base, edit.address) || edit.original.size() != 8 || edit.replacement.size() != 8 ||
        !std::ranges::all_of(edit.original, [](auto b) { return b == std::byte{}; })) return false;
    std::uint64_t mask;
    std::memcpy(&mask, edit.replacement.data(), sizeof(mask));
    // A recovery record from an earlier build may still own the old mask.
    return mask == gowr::blockHitFlags || mask == UINT64_MAX;
}

enum class HiddenHero { Present, Unloaded, ReadFailed };
HiddenHero probeHiddenHero(const IMemoryAccessor& memory, Address dcb) {
    Address moves;
    // Only probe the DCB header while the player is hidden; never touch old edits.
    if (!memory.read(dcb + gowr::moveList, &moves, sizeof(moves))) return HiddenHero::Unloaded;
    HeroState candidate{}; candidate.dcb = dcb; candidate.moves = moves;
    const auto hero = VersionGuard::inspectHero(memory, candidate);
    if (hero.readFailed) return HiddenHero::ReadFailed;
    return hero.matched ? HiddenHero::Present : HiddenHero::Unloaded;
}
HiddenHero inspectOwner(const IMemoryAccessor& memory, Address base, Address dcb,
                        std::optional<HeroState>& current) {
    bool readFailed = false;
    current = VersionGuard::findHero(memory, base, &readFailed);
    if (readFailed) return HiddenHero::ReadFailed;
    if (!current) return probeHiddenHero(memory, dcb);
    if (current->dcb != dcb) return HiddenHero::Unloaded;
    const auto hero = VersionGuard::inspectHero(memory, *current);
    if (hero.readFailed) return HiddenHero::ReadFailed;
    return hero.matched ? HiddenHero::Present : HiddenHero::Unloaded;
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
    state_.pendingEnable = value == ConnectionState::WaitingForHero && requested_;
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
        state_.statusHeadline = L"等待奎托斯载入";
        state_.detailLine = state_.enabled && requested_ ? L"过场隐藏 · 补丁保持待恢复" :
            requested_ ? L"等待奎托斯 · 载入后自动开启" : L"当前非奎托斯或动作表未就绪"; break;
    case ConnectionState::AttachedStandby:
        state_.statusHeadline = L"已连接 · 原版判定"; state_.detailLine = L"GoWR-6685700 · F9 开启"; break;
    case ConnectionState::Armed:
        state_.statusHeadline = L"完美弹反已开启";
        state_.detailLine = config_.mode == ParryMode::AutoPerfectParry ? L"全自动 · 无需按住 LB/L1" :
            config_.omniDirectional ? L"举盾必完美 · 全向下次举盾生效" : L"举盾必完美 · 按住 LB/L1"; break;
    }
    if (stopping_ && !stopped()) state_.detailLine = L"等待恢复原判定后退出";
}

bool AppController::retireUnloadedHero(std::span<const PatchEdit> edits) {
    if (!memory_->alive()) { processExited(); return true; }
    std::vector<PatchEdit> slots, activation;
    for (const auto& edit : edits)
        if (inGlobalSlots(base_, edit.address)) slots.push_back(edit);
    // PatchEngine appends the manual omni activation after all DCB edits.
    if (!edits.empty() && isActivation(base_, edits.back())) activation.push_back(edits.back());
    if (slots.empty() && activation.empty()) {
        journal_.remove(); transaction_.reset(); boundHandle_.reset(); return true;
    }
    std::vector<std::string> notices;
    try {
        memory_->enableWriting();
        ProcessFreeze freeze(memory_->handle());
        if (memory_->alive() && !slots.empty() && !readersIdle(memory_->identity().pid, base_)) {
            freeze.release(); connection(ConnectionState::WaitingForHero);
            state_.detailLine = stopping_ ? L"等待恢复原判定后退出" : L"等待当前命中判定结束"; return false;
        }
        const auto restore = [&](const std::vector<PatchEdit>& fields) {
            if (fields.empty() || !memory_->alive()) return;
            try {
                const auto patch = PatchTransaction::inspectPrefix(*memory_, fields);
                if (patch.state == PatchState::Conflict) {
                    notices.emplace_back("retire_conflict"); return;
                }
                // Treat the owner/handle pair together: a foreign handle must
                // also keep its owner. Only undo the prefix that we still own.
                PatchTransaction cleanup(*memory_, fields, patch.touched);
                cleanup.rollback();
            } catch (const MemoryReadError&) { notices.emplace_back("retire_unreadable"); }
        };
        restore(slots); restore(activation);
        freeze.release();
    } catch (const std::runtime_error&) {
        if (!memory_ || memory_->alive()) throw;
    }
    if (memory_ && !memory_->alive()) { processExited(); return true; }
    for (const auto& reason : notices) {
        const auto line = "[diag] " + reason + " pid=" + std::to_string(memory_->identity().pid);
        diagnostic(line, line);
    }
    journal_.remove(); transaction_.reset(); boundHandle_.reset();
    return true;
}

bool AppController::recover() {
    if (!saved_) return true;
    if (saved_->process != memory_->identity()) {
        journal_.remove(); saved_.reset(); return true;
    }
    if (saved_->imageBase != base_)
        throw std::runtime_error("Recovery image base conflicts with the running game; snapshot retained");
    if (!stopping_) {
        bool readFailed = false;
        const auto current = VersionGuard::findHero(*memory_, base_, &readFailed);
        if (!readFailed && !current && probeHiddenHero(*memory_, saved_->heroDcb) == HiddenHero::Present) {
            connection(ConnectionState::WaitingForHero);
            state_.detailLine = L"过场隐藏 · 待载入后接管恢复";
            return false;
        }
    }
    const auto retire = [&] {
        if (!retireUnloadedHero(saved_->edits)) return false;
        saved_.reset();
        if (memory_) {
            const auto line = "[diag] retired_stale_recovery pid=" + std::to_string(memory_->identity().pid);
            diagnostic(line, line);
        }
        return true;
    };
    // A known different DCB with no resident fields needs no write permission or freeze.
    if (hero_ && hero_->dcb != saved_->heroDcb &&
        std::ranges::none_of(saved_->edits, [&](const auto& edit) { return inGlobalSlots(base_, edit.address); }) &&
        (saved_->edits.empty() || !isActivation(base_, saved_->edits.back()))) return retire();
    std::optional<std::uint64_t> handle;
    if (saved_->mode == ParryMode::AutoPerfectParry) {
        for (const auto& edit : saved_->edits) {
            if (inGlobalSlots(base_, edit.address) && (edit.address - base_ - gowr::globalBlockSlots) % 16 == 0) {
                if (edit.replacement.size() != sizeof(std::uint64_t))
                    throw std::runtime_error("Invalid recovery slot handle width; snapshot retained");
                std::uint64_t value;
                std::memcpy(&value, edit.replacement.data(), sizeof(value));
                handle = value;
            }
        }
    }
    bool removeRecord = false, unloaded = false, waiting = false, hidden = false;
    try {
        memory_->enableWriting();
        ProcessFreeze freeze(memory_->handle());
        try {
            const auto adopt = [&] {
                if (!memory_->alive()) return;
                std::optional<HeroState> current;
                const auto owner = inspectOwner(*memory_, base_, saved_->heroDcb, current);
                if (!memory_->alive()) return;
                unloaded = owner == HiddenHero::Unloaded;
                waiting = owner == HiddenHero::ReadFailed;
                hidden = !current && owner == HiddenHero::Present;
                if (unloaded || waiting || hidden) return;
                const auto patch = PatchTransaction::inspectPrefix(*memory_, saved_->edits);
                if (patch.state == PatchState::Conflict)
                    throw std::runtime_error("Game bytes conflict with recovery.bin; snapshot retained");
                requested_ = !stopping_ && patch.state == PatchState::Applied;
                if (patch.state == PatchState::Original) removeRecord = true;
                else {
                    transaction_ = std::make_unique<PatchTransaction>(*memory_, saved_->edits, patch.touched);
                    hero_ = current;
                    config_.mode = saved_->mode;
                    config_.omniDirectional = saved_->omniDirectional;
                    boundHandle_ = handle;
                    if (!requested_ && readersIdle(memory_->identity().pid, base_)) {
                        transaction_->rollback();
                        removeRecord = true;
                    }
                }
            };
            adopt();
        } catch (const MemoryReadError&) {
            // Waiting is a normal return: report a failed explicit resume as an error.
            waiting = true;
        }
        freeze.release();
    } catch (const std::runtime_error&) {
        if (!memory_ || memory_->alive()) throw;
    }
    // Filesystem cleanup is outside the process-error catch, even after process exit.
    if (memory_ && !memory_->alive()) { processExited(); return true; }
    if (waiting) { waitForRead(ConnectionState::WaitingForHero); return false; }
    if (hidden) {
        connection(ConnectionState::WaitingForHero);
        if (!stopping_) state_.detailLine = L"过场隐藏 · 待载入后接管恢复";
        return false;
    }
    if (unloaded) return retire();
    if (removeRecord) { journal_.remove(); transaction_.reset(); boundHandle_.reset(); }
    saved_.reset();
    if (transaction_ && !requested_) {
        connection(ConnectionState::WaitingForHero);
        state_.detailLine = stopping_ ? L"等待恢复原判定后退出" : L"等待当前命中判定结束";
        return false;
    }
    if (transaction_) connection(ConnectionState::Armed);
    return true;
}

bool AppController::disable() {
    if (!transaction_) return true;
    if (memory_ && !memory_->alive()) { processExited(); return true; }
    bool unloaded = false, waiting = false, busy = false;
    try {
        ProcessFreeze freeze(memory_->handle());
        try {
            const auto restore = [&] {
                if (!memory_->alive()) return;
                std::optional<HeroState> current;
                const auto owner = inspectOwner(*memory_, base_, hero_->dcb, current);
                if (!memory_->alive()) return;
                unloaded = owner == HiddenHero::Unloaded;
                waiting = owner == HiddenHero::ReadFailed;
                if (unloaded || waiting) return;
                const auto patch = PatchTransaction::inspectPrefix(*memory_, transaction_->snapshot());
                if (patch.state == PatchState::Conflict || patch.touched != transaction_->applied())
                    throw std::runtime_error("Patched fields changed; recovery snapshot retained");
                busy = !readersIdle(memory_->identity().pid, base_);
                if (!busy) transaction_->rollback();
            };
            restore();
        } catch (const MemoryReadError&) {
            waiting = true;
        }
        freeze.release();
    } catch (const std::runtime_error&) {
        if (!memory_ || memory_->alive()) throw;
    }
    if (memory_ && !memory_->alive()) { processExited(); return true; }
    if (waiting) { waitForRead(ConnectionState::WaitingForHero); return false; }
    if (unloaded) return retireUnloadedHero(transaction_->snapshot());
    if (busy) {
        connection(ConnectionState::WaitingForHero);
        state_.detailLine = stopping_ ? L"等待恢复原判定后退出" : L"等待当前命中判定结束";
        return false;
    }
    journal_.remove();
    transaction_.reset(); boundHandle_.reset();
    return true;
}

bool AppController::enable() {
    std::unique_ptr<PatchTransaction> staged;
    std::optional<std::uint64_t> handle;
    bool enabled = false;
    std::exception_ptr failure;
    try {
        const auto publish = [&] {
            memory_->enableWriting();
            const auto current = VersionGuard::findHero(*memory_, base_);
            if (!current || current != hero_ || !VersionGuard::matchesHero(*memory_, *current)) return;
            if (config_.mode == ParryMode::AutoPerfectParry && !PatchEngine::playerHandle(*memory_, *current)) return;
            if (!unpublishedArena_) unpublishedArena_ = memory_->allocate(PatchEngine::arenaSize);
            const auto arena = unpublishedArena_;
            const auto plan = PatchEngine::prepare(*memory_, base_, *hero_, config_.mode, config_.omniDirectional, arena);
            if (!memory_->write(arena, plan.data.data(), plan.data.size())) {
                if (!memory_->alive()) return;
                throw memoryError("Write unpublished patch data", arena);
            }
            staged = std::make_unique<PatchTransaction>(*memory_);
            for (const auto& edit : plan.edits) staged->stage(edit);
            journal_.save({memory_->identity(), base_, hero_->dcb, config_.mode, config_.omniDirectional, plan.edits});
            ProcessFreeze freeze(memory_->handle());
            try {
                if (memory_->alive() && readersIdle(memory_->identity().pid, base_) &&
                    PatchEngine::matchesContext(*memory_, base_, *hero_, plan) &&
                    PatchTransaction::inspect(*memory_, staged->snapshot()) == PatchState::Original) {
                    staged->commit();
                    unpublishedArena_ = 0; // Published objects live until the game exits.
                }
            } catch (const MemoryReadError&) {
                freeze.release();
                throw;
            }
            freeze.release();
            enabled = staged->active();
            handle = plan.playerHandle;
        };
        publish();
    } catch (const MemoryReadError&) {
        if (staged && staged->active()) failure = std::current_exception();
    } catch (const std::runtime_error&) {
        failure = std::current_exception();
    }
    if (memory_ && !memory_->alive()) { processExited(); return false; }
    if (failure) {
        // Preserve the process/write error if cleanup of an unused journal also fails.
        if (staged && !staged->active()) {
            try { journal_.remove(); } catch (...) { }
        } else if (staged) unpublishedArena_ = 0;
        std::rethrow_exception(failure);
    }
    if (!enabled) { journal_.remove(); return false; }
    transaction_ = std::move(staged);
    boundHandle_ = handle;
    return true;
}

void AppController::processExited() {
    transaction_.reset(); memory_.reset(); hero_.reset(); saved_.reset();
    unpublishedArena_ = 0; boundHandle_.reset();
    requested_ = false; journal_.remove();
    diagnostics_.clear();
    connection(ConnectionState::WaitingForGame);
}

void AppController::waitForRead(ConnectionState waiting) {
    if (memory_ && !memory_->alive()) { processExited(); return; }
    if (!transaction_) connection(waiting);
    state_.pendingEnable = state_.conn == ConnectionState::WaitingForHero && requested_;
    state_.detailLine = stopping_ && !stopped() ? L"等待恢复原判定后退出" : L"游戏内存暂不可读 · 自动重试";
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
    auto current = VersionGuard::findHero(*memory_, base_, &heroReadFailed);
    if (heroReadFailed) { waitForRead(ConnectionState::WaitingForHero); return; }
    auto hero = current ? VersionGuard::inspectHero(*memory_, *current) : HeroInspection{};
    if (hero.readFailed) { waitForRead(ConnectionState::WaitingForHero); return; }
    const auto refreshHero = [&] {
        current = VersionGuard::findHero(*memory_, base_, &heroReadFailed);
        if (heroReadFailed) { waitForRead(ConnectionState::WaitingForHero); return false; }
        hero = current ? VersionGuard::inspectHero(*memory_, *current) : HeroInspection{};
        if (hero.readFailed) { waitForRead(ConnectionState::WaitingForHero); return false; }
        return true;
    };
    // hero_ belongs to transaction_. Observations stay local until that transaction
    // has been restored or retired, including observations made after recovery thaws.
    const auto reconcileHero = [&] {
        if (!transaction_) { hero_ = current; return true; }
        if (!current) {
            const auto hidden = probeHiddenHero(*memory_, hero_->dcb);
            if (hidden == HiddenHero::ReadFailed) { waitForRead(ConnectionState::WaitingForHero); return false; }
            if (hidden == HiddenHero::Present && requested_) {
                connection(ConnectionState::WaitingForHero); return false;
            }
            if (!(hidden == HiddenHero::Present ? disable() : retireUnloadedHero(transaction_->snapshot())))
                return false;
        } else if (hero_ != current || !hero.matched) {
            if (!(current->dcb == hero_->dcb ? disable() : retireUnloadedHero(transaction_->snapshot())))
                return false;
        } else return true;
        if (!memory_ || !refreshHero()) return false;
        hero_ = current; // No transaction remains after successful restoration/retirement.
        return true;
    };
    if (!reconcileHero()) return;
    if (saved_) {
        if (!recover()) return;
        if (!memory_ || !refreshHero() || !reconcileHero()) return;
    }
    if (!current) { connection(ConnectionState::WaitingForHero); return; }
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
    if (transaction_ && requested_ && boundHandle_ && !reconfigure_) {
        try {
            const auto handle = PatchEngine::playerHandle(*memory_, *hero_);
            if (!handle) { connection(ConnectionState::WaitingForHero); return; }
            if (*handle != *boundHandle_) reconfigure_ = true;
        } catch (const MemoryReadError&) { waitForRead(ConnectionState::WaitingForHero); return; }
    }
    if ((!requested_ || reconfigure_) && transaction_) {
        if (!disable()) return;
        if (!memory_ || !refreshHero()) return;
        hero_ = current;
        if (!current || !hero.matched) { connection(ConnectionState::WaitingForHero); return; }
    }
    if (requested_ && !transaction_) {
        if (!enable()) {
            if (!memory_) return;
            connection(ConnectionState::WaitingForHero);
            state_.detailLine = L"等待主角状态稳定";
            return;
        }
    }
    reconfigure_ = false;
    connection(transaction_ ? ConnectionState::Armed : ConnectionState::AttachedStandby);
}

void AppController::toggle() {
    if (state_.conn != ConnectionState::AttachedStandby && state_.conn != ConnectionState::Armed &&
        !(state_.conn == ConnectionState::WaitingForHero && requested_)) return;
    requested_ = !requested_;
    if (requested_) stopping_ = false;
    poll();
}
void AppController::configure(UserConfig config) {
    reconfigure_ = reconfigure_ || (transaction_ &&
        (config.mode != config_.mode || config.omniDirectional != config_.omniDirectional));
    config_ = config; store_.save(config_); poll();
}
void AppController::requestStop() { stopping_ = true; requested_ = false; poll(); }

} // namespace heimdall
