#include "../../src/core/app_controller.hpp"
#include "../../src/core/patch_engine.hpp"
#include "../../src/core/process_freeze.hpp"
#include "../../src/core/gowr_offsets.hpp"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <functional>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>

using namespace heimdall;

namespace {
// Link-time process boundary doubles; AppController, PatchEngine, VersionGuard,
// PatchTransaction and the on-disk RecoveryJournal are the production code.
std::map<Address, std::byte> bytes;
std::function<void()> onFreeze;
std::function<void()> onThaw;
bool failRelease;
unsigned releaseFailures, writingEnables;
std::function<void(Address, std::size_t)> onRead;
std::function<void()> onArenaWritten;
std::set<std::size_t> failedWrites;
std::vector<std::size_t> failedWriteHits;
std::vector<std::uint32_t> failedWindowValues;
std::vector<Address> writeAddresses;
std::map<Address, std::size_t> forbiddenReads;
Address allowedDcbProbe;
bool failArenaWrite;
unsigned arenaWriteFailures;
std::size_t gameWrites, allocations;
DWORD fixturePid = MAXDWORD;
Address failedRead;
bool frozen;
bool processAlive = true;
std::filesystem::path journalPath;
constexpr Address arena = 0x900000, branch = 0x700000, handleObject = 0x720000;
constexpr Address reactionGroup = 0x750000, reactionsHeader = 0x760000, reaction = 0x770000;
constexpr Address guardBranches = 0x840000, reactions = 0x850000;
constexpr std::array guardMoves{998u, 1002u, 1010u, 2421u, 2424u, 2448u, 2450u, 2460u, 2463u};
Address slot = gowr::imageBase + gowr::globalBlockSlots;
constexpr std::uint32_t originalWindow = 0x11223344;
constexpr HeroState hero{0x100000, 0x110000, 0x120000, 0x130000, 0x140000};

void seed(Address address, const void* data, std::size_t size) {
    const auto* source = static_cast<const std::byte*>(data);
    for (std::size_t i = 0; i < size; ++i) bytes[address + i] = source[i];
}
template<class T> void seed(Address address, T value) { seed(address, &value, sizeof(value)); }
void zero(Address address, std::size_t size) {
    const std::vector<std::byte> data(size);
    seed(address, data.data(), size);
}
Address move(unsigned index) { return 0x200000 + index * 0x100; }

// A real, never-started child supplies a suspended thread in readersIdle's
// critical interval, without adding a production injection layer.
struct SuspendedReader {
    PROCESS_INFORMATION process{};
    explicit SuspendedReader(Address base = gowr::imageBase) {
        wchar_t executable[32768];
        assert(GetModuleFileNameW(nullptr, executable, 32768));
        STARTUPINFOW startup{}; startup.cb = sizeof(startup);
        assert(CreateProcessW(executable, nullptr, nullptr, nullptr, FALSE,
            CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process));
        instructionPointer(base + 0xcac1a4);
    }
    void instructionPointer(Address rip) {
        CONTEXT context{}; context.ContextFlags = CONTEXT_CONTROL;
        assert(GetThreadContext(process.hThread, &context));
        context.Rip = rip;
        assert(SetThreadContext(process.hThread, &context));
    }
    ~SuspendedReader() {
        TerminateProcess(process.hProcess, 0);
        WaitForSingleObject(process.hProcess, 5000);
        CloseHandle(process.hThread); CloseHandle(process.hProcess);
    }
};

void fixture(Address base = gowr::imageBase) {
    bytes.clear(); onFreeze = {}; onThaw = {}; failRelease = false; releaseFailures = writingEnables = 0; onRead = {}; onArenaWritten = {}; failedWrites.clear();
    failedWriteHits.clear(); failedWindowValues.clear(); writeAddresses.clear(); fixturePid = MAXDWORD;
    forbiddenReads.clear(); allowedDcbProbe = 0; failArenaWrite = false; arenaWriteFailures = 0;
    gameWrites = allocations = 0; failedRead = 0; frozen = false; processAlive = true;
    slot = base + gowr::globalBlockSlots;
    seed<std::uint16_t>(base, 0x5a4d);
    seed<std::uint32_t>(base + 0x3c, 0x100);
    seed<std::uint32_t>(base + 0x100, 0x4550);
    seed<std::uint16_t>(base + 0x104, 0x8664);
    seed(base + 0x108, gowr::timestamp);
    seed<std::uint16_t>(base + 0x118, 0x20b);
    seed(base + 0x130, gowr::imageBase);
    seed(base + 0x150, gowr::imageSize);
    for (const auto& anchor : gowr::anchors) seed(base + anchor.rva, anchor.bytes.data(), anchor.bytes.size());
    seed(base + gowr::player, hero.gameObject);
    seed(hero.gameObject + gowr::creature, hero.creature);
    seed<Address>(hero.creature + gowr::moveSystem, 0x150000);
    seed(0x150000, hero.moveSystem);
    seed(hero.moveSystem + gowr::dcbData, hero.dcb);
    seed(hero.dcb + gowr::moveList, hero.moves);
    seed(hero.dcb + gowr::moveList + 8, gowr::moveCount);
    seed<Address>(hero.dcb + gowr::globalBranches, 0x810000);
    seed(hero.dcb + gowr::globalBranches + 8, gowr::globalBranchCount);
    zero(hero.moves, gowr::moveCount * sizeof(Address));
    for (auto known : gowr::knownMoves) {
        zero(move(known.index), 0x80);
        seed(hero.moves + known.index * 8, move(known.index));
        seed(move(known.index) + 0x68, known.name);
    }
    seed(hero.moves + 1009 * 8, move(1009));
    for (const auto index : {999u, 1000u, 2422u}) {
        seed(hero.moves + index * 8, move(index));
        seed<Address>(move(index), 0x800000);
        seed<std::uint32_t>(move(index) + 8, 1);
    }
    seed(0x800000, branch);
    zero(branch, 0x50);
    seed(branch, move(1008));
    seed<Address>(branch + 8, 0x730000);
    seed(branch + 0x18, originalWindow);
    seed<std::uint16_t>(branch + 0x42, 0x42);
    zero(0x730000, 8); // Minimal native expression for publication tests.
    zero(0x740000, 0x48);
    seed<std::uint8_t>(0x740000, 1); // Native action container template.
    seed<Address>(move(2449) + 0x20, 0x820000);
    seed<std::uint32_t>(move(2449) + 0x28, 1);
    seed<Address>(0x820000, 0x740000);
    for (const auto index : guardMoves) {
        seed(hero.moves + index * 8, move(index));
        const Address list = 0x830000 + index * 8;
        seed(move(index) + 0x20, list);
        seed<std::uint32_t>(move(index) + 0x28, 1);
        seed<Address>(list, 0x740000);
    }
    seed(hero.moves + 1022 * 8, move(1022));
    seed(move(1002), guardBranches);
    seed<std::uint32_t>(move(1002) + 8, 1);
    seed(guardBranches, reactionGroup);
    seed<std::uint8_t>(reactionGroup + 0x1c, 14);
    seed(reactionGroup + 0x20, reactionsHeader);
    seed(reactionsHeader, reactions);
    seed<std::uint32_t>(reactionsHeader + 8, 1);
    seed(reactions, reaction);
    seed(reaction, move(1022));
    seed<std::uint16_t>(reaction + 0x42, 0x42);
    for (unsigned i = 0; i < gowr::globalBranchCount; ++i) seed(0x810000 + i * 8, branch);
    seed(hero.creature + 8, handleObject);
    zero(handleObject, 0x200);
    seed<std::uint32_t>(handleObject + 0x1e8, 1u << 25);
    seed<std::uint16_t>(handleObject + 0x1dc, 0x1234);
    seed<std::uint16_t>(handleObject + 0x1de, 7);
    zero(slot, 512);
}
}

namespace heimdall {
// No real threads belong to this synthetic process: readersIdle is deterministic
// without requesting an unsuspended current thread's context.
ProcessMemory::ProcessMemory(DWORD) : handle_(GetCurrentProcess()), identity_{fixturePid, 1} {}
ProcessMemory::~ProcessMemory() = default;
void ProcessMemory::enableWriting() { ++writingEnables; writable_ = true; }
bool ProcessMemory::alive() const { return processAlive; }
Address ProcessMemory::allocate(std::size_t size) {
    const auto address = arena + allocations++ * PatchEngine::arenaSize;
    zero(address, size); return address;
}
bool ProcessMemory::read(Address address, void* data, std::size_t size) const {
    for (const auto& [start, length] : forbiddenReads)
        assert(address + size <= start || start + length <= address ||
               (address == allowedDcbProbe && size == sizeof(Address)));
    if (frozen && address == failedRead) { failedRead = 0; return false; }
    auto* out = static_cast<std::byte*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        const auto it = bytes.find(address + i);
        if (it == bytes.end()) return false;
        out[i] = it->second;
    }
    const auto callback = onRead;
    if (callback) callback(address, size);
    return true;
}
bool ProcessMemory::write(Address address, const void* data, std::size_t size) {
    assert(writable_);
    if (!frozen && address >= arena && address < arena + allocations * PatchEngine::arenaSize) {
        if (failArenaWrite) {
            ++arenaWriteFailures;
            if (onArenaWritten) onArenaWritten();
            return false;
        }
        assert(!frozen); seed(address, data, size);
        if (onArenaWritten) onArenaWritten();
        return true;
    }
    assert(frozen);
    writeAddresses.push_back(address);
    const bool fail = failedWrites.contains(++gameWrites);
    seed(address, data, fail ? size / 2 : size);
    if (fail) {
        failedWriteHits.push_back(gameWrites);
        if (address == branch + 0x18) failedWindowValues.push_back(load<std::uint32_t>(*this, address));
    }
    return !fail;
}
ProcessFreeze::ProcessFreeze(HANDLE) {
    assert(!resume_ && !suspendedProcess_);
    assert(!frozen && std::filesystem::exists(journalPath));
    if (onFreeze) onFreeze();
    frozen = true;
}
ProcessFreeze::~ProcessFreeze() noexcept {
    if (frozen) { assert(std::filesystem::exists(journalPath)); frozen = false; }
}
void ProcessFreeze::release() {
    assert(frozen && std::filesystem::exists(journalPath));
    if (failRelease) { ++releaseFailures; throw std::runtime_error("injected resume failure"); }
    frozen = false;
    const auto callback = onThaw;
    if (callback) callback();
}

struct AppControllerTests {
    static void run(const std::filesystem::path& directory) {
        journalPath = directory / "recovery.bin";
        const auto controller = [&](Address base = gowr::imageBase, DWORD pid = MAXDWORD) {
            fixture(base); fixturePid = pid;
            RecoveryJournal(journalPath).remove();
            std::filesystem::remove(directory / "HeimdallReflex.log");
            auto app = std::make_unique<AppController>(directory);
            app->memory_ = std::make_unique<ProcessMemory>(GetCurrentProcessId());
            app->base_ = base; app->hero_ = hero;
            app->config_.mode = ParryMode::AutoPerfectParry;
            app->config_.omniDirectional = true;
            return app;
        };
        constexpr Address relocated = 0x00007ff7a3210000;
        {
            auto app = controller(relocated);
            const auto originals = bytes;
            app->poll();
            assert(app->state().conn == ConnectionState::AttachedStandby && !app->state().enabled);
            assert(!std::filesystem::exists(directory / "HeimdallReflex.log"));
            app->toggle();
            assert(app->state().conn == ConnectionState::Armed && app->state().enabled);
            const auto record = *app->journal_.load();
            assert(record.imageBase == relocated && slot == relocated + 0x6099640);
            const auto owner = load<Address>(*app->memory_, slot + 8);
            assert(owner >= arena && owner < arena + PatchEngine::arenaSize);
            assert(record.edits.back().address == slot);
            assert(load<std::uint64_t>(*app->memory_, slot) != 0);
            app->toggle();
            assert(app->state().conn == ConnectionState::AttachedStandby && !app->state().enabled);
            assert(!std::filesystem::exists(journalPath) && !std::filesystem::exists(directory / "HeimdallReflex.log"));
            for (const auto& [address, value] : originals) assert(bytes.at(address) == value);
        }
        {
            SuspendedReader reader(relocated);
            reader.instructionPointer(relocated + 0xcac1ab);
            auto app = controller(relocated, reader.process.dwProcessId);
            app->poll(); app->toggle();
            assert(app->state().conn == ConnectionState::Armed);
            const auto writes = gameWrites;
            reader.instructionPointer(relocated + 0xcac1a4);
            app->toggle();
            assert(app->transaction_ && gameWrites == writes && std::filesystem::exists(journalPath));
            reader.instructionPointer(relocated + 0xcac1aa);
            app->poll();
            assert(app->transaction_ && gameWrites == writes);
            reader.instructionPointer(relocated + 0xcac1ab);
            app->poll();
            assert(app->state().conn == ConnectionState::AttachedStandby && !std::filesystem::exists(journalPath));
        }
        std::cout << "PASS ASLR production poll/toggle cycle, relocated slot/journal and both reader interval endpoints\n";

        const auto logLines = [&] {
            std::ifstream log(directory / "HeimdallReflex.log");
            std::vector<std::string> lines;
            for (std::string line; std::getline(log, line);) lines.push_back(line);
            return lines;
        };
        {
            auto app = controller(relocated);
            seed<std::uint32_t>(hero.dcb + gowr::moveList + 8, 2100);
            for (int i = 0; i < 4; ++i) { app->poll(); app->toggle(); }
            assert(app->state().conn == ConnectionState::WaitingForHero && !app->state().enabled);
            assert(app->state().statusHeadline == L"等待奎托斯载入" && gameWrites == 0 && allocations == 0);
            auto lines = logLines();
            assert(lines.size() == 1 && lines[0].find("hero_unmatched pid=") != std::string::npos &&
                   lines[0].find("moves=2100 globals=1153") != std::string::npos);
            seed(hero.dcb + gowr::moveList + 8, gowr::moveCount);
            app->poll(); assert(app->state().conn == ConnectionState::AttachedStandby && logLines().size() == 1);
            seed<std::uint32_t>(hero.dcb + gowr::moveList + 8, 2100);
            app->poll(); assert(logLines().size() == 2); // A successful validation resets deduplication.
        }
        {
            auto app = controller(relocated);
            seed(relocated + 0x108, gowr::timestamp + 1);
            for (int i = 0; i < 4; ++i) { app->poll(); app->toggle(); }
            assert(app->state().conn == ConnectionState::VersionMismatch && !app->state().enabled &&
                   app->state().detailLine == L"仅支持 GoWR-6685700（详见日志）" && gameWrites == 0 && allocations == 0);
            const auto lines = logLines();
            assert(lines.size() == 1 && lines[0].find("base=0x7ff7a3210000 reason=timestamp") != std::string::npos &&
                   lines[0].find("imgSize=0x69d6000 optBase=0x140000000 anchor=-1") != std::string::npos);
        }
        for (const auto field : {relocated, relocated + gowr::anchors[0].rva,
                                relocated + gowr::player, hero.dcb + gowr::moveList + 8,
                                move(gowr::knownMoves[0].index) + 0x68}) {
            auto app = controller(relocated);
            const auto old = bytes.at(field); bytes.erase(field);
            app->poll(); app->poll();
            assert(app->state().conn == ((field == relocated || field == relocated + gowr::anchors[0].rva)
                ? ConnectionState::WaitingForGame : ConnectionState::WaitingForHero));
            assert(gameWrites == 0 && allocations == 0 && logLines().empty());
            bytes[field] = old; app->poll();
            assert(app->state().conn == ConnectionState::AttachedStandby);
        }
        std::cout << "PASS non-Kratos waiting and image mismatch lock switches, deduplicate diagnostics, reset after recovery;\n"
                     "     transient PE/anchor/player/DCB/name read failures wait and recover without writes\n";

        const auto journalBytes = [&] {
            std::ifstream input(journalPath, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
        };
        for (const auto field : {relocated + gowr::anchors[0].rva, relocated + gowr::player,
                                hero.dcb + gowr::moveList + 8}) {
            auto app = controller(relocated);
            app->poll(); app->toggle();
            assert(app->state().conn == ConnectionState::Armed);
            const auto* transaction = app->transaction_.get();
            const auto savedJournal = journalBytes();
            const auto writes = gameWrites;
            unsigned freezes = 0;
            onFreeze = [&] { ++freezes; };
            const auto old = bytes.at(field); bytes.erase(field);
            app->poll(); app->poll();
            assert(freezes == 0 && gameWrites == writes && app->requested_ &&
                   app->transaction_.get() == transaction && app->hero_ == hero);
            assert(app->state().conn == ConnectionState::Armed && app->state().enabled &&
                   journalBytes() == savedJournal && logLines().empty());
            bytes[field] = old;
            app->poll();
            assert(app->state().conn == ConnectionState::Armed && app->requested_);
            app->toggle();
            assert(freezes == 1 && app->state().conn == ConnectionState::AttachedStandby &&
                   !std::filesystem::exists(journalPath));
        }
        for (const auto stage : {0, 1, 2}) {
            auto app = controller(relocated);
            app->poll(); app->toggle();
            const auto writes = gameWrites;
            const Address trigger = stage == 0 ? relocated + 0x150 : stage == 1
                ? relocated + gowr::anchors.back().rva : hero.dcb + gowr::moveList;
            const Address field = stage == 0 ? relocated + gowr::anchors[0].rva : stage == 1
                ? relocated + gowr::player : hero.dcb + gowr::moveList + 8;
            unsigned hits = 0, freezes = 0;
            onFreeze = [&] { ++freezes; };
            onRead = [&](Address address, std::size_t) {
                if (address == trigger && !hits) {
                    ++hits; processAlive = false; bytes.erase(field);
                }
            };
            app->poll();
            assert(hits == 1 && freezes == 0 && gameWrites == writes && !frozen);
            assert(!app->memory_ && !app->transaction_ && !app->hero_ && !app->saved_ &&
                   !app->unpublishedArena_ && !app->requested_ && app->diagnostics_.empty());
            assert(app->state().conn == ConnectionState::WaitingForGame && !app->state().enabled &&
                   !std::filesystem::exists(journalPath) && logLines().empty());
        }
        {
            auto app = controller(relocated);
            app->poll(); app->toggle();
            unsigned freezes = 0;
            onFreeze = [&] { ++freezes; };
            seed<Address>(relocated + gowr::player, 0);
            app->poll();
            assert(freezes == 0 && app->requested_ && app->transaction_ && app->state().pendingEnable &&
                   std::filesystem::exists(journalPath) && app->state().conn == ConnectionState::WaitingForHero);
        }
        std::cout << "PASS Armed read failures preserve request, hero, transaction and journal;\n"
                     "     image/player/hero exit races clean up without freezing; readable hidden DCB retains its transaction\n";

        for (const auto failure : {0, 1, 2}) {
            auto app = controller(relocated);
            const auto known = gowr::knownMoves[1];
            const Address field = hero.moves + known.index * 8;
            if (failure == 0) seed<Address>(field, 0);
            else if (failure == 1) bytes.erase(field);
            else seed<std::uint64_t>(move(known.index) + 0x68, 0x12345678);
            app->poll(); app->poll();
            assert(app->state().conn == ConnectionState::WaitingForHero && gameWrites == 0);
            const auto lines = logLines();
            if (failure == 1) assert(lines.empty());
            else {
                assert(lines.size() == 1 && lines[0].find("failedMoveIdx=1042") != std::string::npos);
                if (failure == 0) assert(lines[0].find("reason=move_pointer") != std::string::npos &&
                                         lines[0].find("nameHash=") == std::string::npos);
                else assert(lines[0].find("reason=move_name") != std::string::npos &&
                            lines[0].find("nameHash=0x12345678") != std::string::npos);
            }
        }
        {
            auto app = controller(relocated);
            seed(relocated + 0x108, gowr::timestamp + 1);
            const HANDLE lockedLog = CreateFileW((directory / "HeimdallReflex.log").c_str(),
                GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            assert(lockedLog != INVALID_HANDLE_VALUE);
            app->poll(); app->poll();
            assert(app->state().conn == ConnectionState::VersionMismatch && app->diagnostics_.empty());
            assert(CloseHandle(lockedLog));
            app->poll(); app->poll();
            assert(logLines().size() == 1 && app->diagnostics_.size() == 1);
        }
        {
            auto app = controller(relocated);
            seed<std::uint32_t>(hero.dcb + gowr::moveList + 8, 2100);
            app->poll();
            constexpr Address newDcb = 0x160000;
            seed(newDcb + gowr::moveList, hero.moves);
            seed<std::uint32_t>(newDcb + gowr::moveList + 8, 2100);
            seed(newDcb + gowr::globalBranches + 8, gowr::globalBranchCount);
            seed(hero.moveSystem + gowr::dcbData, newDcb);
            app->poll(); app->poll();
            const auto lines = logLines();
            assert(app->hero_->dcb == newDcb && lines.size() == 1 && app->diagnostics_.size() == 1 &&
                   lines[0].find("dcb=0x130000") != std::string::npos);
        }
        for (const auto failure : {0, 1, 2}) {
            auto app = controller(relocated);
            if (failure == 0) app->base_ = relocated + 1;
            else if (failure == 1) seed<std::uint16_t>(relocated, 0);
            else seed<std::uint32_t>(relocated + 0x3c, 0);
            app->poll();
            const auto lines = logLines();
            assert(lines.size() == 1 && lines[0].find(" ts=") == std::string::npos &&
                   lines[0].find(" imgSize=") == std::string::npos && lines[0].find(" optBase=") == std::string::npos);
        }
        std::cout << "PASS second move diagnostics contain only its actual name; log I/O failure retries after unlock,\n"
                     "     DCB-only changes deduplicate, unread PE fields and transient read diagnostics are omitted\n";

        const auto rejects = [&](auto mutate) {
            auto app = controller();
            onFreeze = mutate;
            assert(!app->enable());
            assert(!frozen && !std::filesystem::exists(journalPath) && gameWrites == 0);
        };
        rejects([] { seed<std::uint64_t>(slot, 0xabcdef); seed<Address>(slot + 8, 0x123400); });
        assert(load<std::uint64_t>(ProcessMemory(GetCurrentProcessId()), slot) == 0xabcdef);
        rejects([] { seed<std::uint32_t>(branch + 0x18, 0x99999999); });
        rejects([] { seed<Address>(gowr::imageBase + gowr::player, 0); });
        rejects([] { bytes.erase(gowr::imageBase + gowr::player); });
        rejects([] { seed<std::uint16_t>(handleObject + 0x1dc, 0x2345); });
        rejects([] { seed<std::uint32_t>(handleObject + 0x1e8, 0); });
        rejects([] { seed<std::uint64_t>(move(1008) + 0x68, 0); });
        std::cout << "PASS production enable rejects occupied slot, stale field, hero, handle and move identity; zero game writes\n";

        for (const auto mode : {ParryMode::AutoPerfectParry, ParryMode::AlwaysPerfectOnBlock}) {
            for (const bool missing : {false, true}) {
                auto app = controller(); app->config_.mode = mode;
                if (missing) seed<std::uint32_t>(move(1002) + 8, 0);
                else seed(reaction, move(1008));
                const auto originals = bytes;
                bool rejected = false;
                try { PatchEngine::prepare(*app->memory_, gowr::imageBase, hero, mode, true, arena); }
                catch (const std::runtime_error& error) {
                    rejected = std::string(error.what()) == "Native BLOCKLIST_BLOCK_REACTIONS group not found";
                }
                assert(rejected && bytes == originals && gameWrites == 0 && !std::filesystem::exists(journalPath));
            }
        }
        rejects([] { seed<std::uint32_t>(reactionsHeader + 8, 2); });
        for (const auto index : guardMoves) {
            auto app = controller(); app->config_.mode = ParryMode::AlwaysPerfectOnBlock;
            onFreeze = [=] { seed<std::uint32_t>(move(index) + 0x28, 2); };
            assert(!app->enable() && gameWrites == 0 && !std::filesystem::exists(journalPath));
        }
        for (const bool unload : {false, true}) {
            auto app = controller(); app->config_.mode = ParryMode::AlwaysPerfectOnBlock;
            onFreeze = [=] {
                if (unload) seed<Address>(gowr::imageBase + gowr::player, 0);
                else seed<std::uint64_t>(move(1008) + 0x68, 0);
                forbiddenReads[reactionsHeader + 8] = sizeof(std::uint32_t);
                for (const auto index : guardMoves) forbiddenReads[move(index) + 0x28] = sizeof(std::uint32_t);
            };
            assert(!app->enable() && gameWrites == 0 && !std::filesystem::exists(journalPath));
        }
        std::cout << "PASS reaction group required; group and nine guard counts rechecked only after confirming hero\n";

        const auto rejectsSourceSwap = [&](ParryMode mode, Address field, Address source, std::size_t copiedSize) {
            auto app = controller(); app->config_.mode = mode;
            constexpr Address replacementSource = 0x880000;
            const auto sourceBytes = readBytes(*app->memory_, source, copiedSize);
            seed(replacementSource, sourceBytes.data(), sourceBytes.size());
            unsigned hits = 0;
            onRead = [&](Address address, std::size_t size) {
                if (!frozen && address == source && size == copiedSize && !hits) {
                    ++hits;
                    seed(field, replacementSource); // Happens after source A was copied.
                }
            };
            assert(!app->enable());
            assert(hits == 1 && !frozen && gameWrites == 0 && !std::filesystem::exists(journalPath));
            assert(load<Address>(*app->memory_, field) == replacementSource);
        };
        rejectsSourceSwap(ParryMode::AutoPerfectParry, branch + 8, 0x730000, 8);
        rejectsSourceSwap(ParryMode::AutoPerfectParry, hero.dcb + gowr::globalBranches,
                          0x810000, gowr::globalBranchCount * sizeof(Address));
        rejectsSourceSwap(ParryMode::AlwaysPerfectOnBlock, reactionsHeader, reactions, sizeof(Address));
        rejectsSourceSwap(ParryMode::AlwaysPerfectOnBlock, move(2421) + 0x20, 0x830000 + 2421 * 8, 8);
        std::cout << "PASS production prepare rejects expression, global table and held-action source swaps after copying;\n"
                     "     injected once, replacement source preserved, zero game writes, journal removed after thaw\n";
        for (const bool replacePointer : {false, true}) {
            auto app = controller(); app->config_.mode = ParryMode::AlwaysPerfectOnBlock;
            constexpr auto field = 0x200000 + 2421 * 0x100 + 0x20;
            constexpr Address newList = 0x880000;
            seed<Address>(newList, 0x740000); seed<Address>(newList + 8, 0x740000);
            unsigned hits = 0;
            onRead = [&](Address address, std::size_t size) {
                if (!frozen && address == field && size == 12 && !hits) {
                    ++hits;
                    if (replacePointer) seed(field, newList);
                    seed<std::uint32_t>(field + 8, 2);
                }
            };
            assert(!app->enable());
            assert(hits == 1 && !frozen && gameWrites == 0 && !std::filesystem::exists(journalPath));
            assert(load<Address>(*app->memory_, field) == (replacePointer ? newList : 0x830000 + 2421 * 8));
            assert(load<std::uint32_t>(*app->memory_, field + 8) == 2);
        }
        std::cout << "PASS held-action header pointer/count swap and count-only growth after 12-byte read reject publication\n";
        {
            auto app = controller(); unsigned hits = 0;
            onArenaWritten = [&] { ++hits; seed<std::uint64_t>(slot, 0xabcdef); };
            assert(!app->enable());
            assert(hits == 1 && !frozen && gameWrites == 0 && !std::filesystem::exists(journalPath));
            assert(load<std::uint64_t>(*app->memory_, slot) == 0xabcdef);
        }
        std::cout << "PASS slot stolen after arena upload and before transaction loading is preserved without publication\n";

        {
            auto app = controller();
            onFreeze = [&] { seed<std::uint16_t>(handleObject + 0x1dc,
                load<std::uint16_t>(*app->memory_, handleObject + 0x1dc) + 1); };
            for (int i = 0; i < 4; ++i) assert(!app->enable());
            assert(allocations == 1 && gameWrites == 0);
            onFreeze = {};
            assert(app->enable());
            assert(app->transaction_->active() && !app->unpublishedArena_);
            const auto saved = app->journal_.load();
            assert(saved && PatchTransaction::inspect(*app->memory_, saved->edits) == PatchState::Applied);
            app->requested_ = true;
            app->connection(ConnectionState::Armed);
            unsigned freezes = 0;
            onFreeze = [&] {
                if (++freezes > 1) seed<std::uint16_t>(handleObject + 0x1dc,
                    load<std::uint16_t>(*app->memory_, handleObject + 0x1dc) + 1);
            };
            auto config = app->config_; config.omniDirectional = false;
            app->configure(config); // Old patch restored; replacement plan rejected.
            assert(freezes == 2 && app->reconfigure_ && !app->transaction_);
            assert(app->state_.conn == ConnectionState::WaitingForHero && app->state_.pendingEnable &&
                   !app->state_.enabled && !app->state_.hasBackupSnapshot && !std::filesystem::exists(journalPath));
            config.soundFeedback = !config.soundFeedback;
            app->configure(config);
            assert(freezes == 3 && app->reconfigure_ && !app->state_.enabled);
            onFreeze = {};
            app->poll();
            assert(!app->reconfigure_ && app->state_.conn == ConnectionState::Armed && app->state_.enabled &&
                   app->state_.hasBackupSnapshot && !app->state_.omniDirectional);
            const auto updated = app->journal_.load();
            assert(updated && !updated->omniDirectional &&
                   PatchTransaction::inspect(*app->memory_, updated->edits) == PatchState::Applied);
        }
        std::cout << "PASS rejected attempts reuse unpublished arena; publication and journal share bytes; pending reconfiguration persists\n";

        const auto throwsAndCleans = [&](auto inject, const std::string& error, std::size_t writes,
                                         std::set<std::size_t> failures = {}) {
            auto app = controller();
            unsigned hits = 0;
            onFreeze = [&] { ++hits; inject(); }; failedWrites = failures;
            bool caught = false;
            try { app->enable(); }
            catch (const std::runtime_error& failure) { caught = std::string(failure.what()).starts_with(error); }
            assert(caught && hits == 1 && !frozen && !std::filesystem::exists(journalPath));
            assert(gameWrites == writes && failedWriteHits == std::vector<std::size_t>(failures.begin(), failures.end()));
            if (!failures.empty()) assert(failedWindowValues == std::vector<std::uint32_t>{0x11220000});
            assert(load<Address>(*app->memory_, branch + 8) == 0x730000);
            assert(load<std::uint32_t>(*app->memory_, branch + 0x18) == originalWindow);
        };
        throwsAndCleans([] { throw std::runtime_error("freeze constructor failure"); }, "freeze constructor failure", 0);
        {
            auto app = controller();
            unsigned hits = 0;
            onFreeze = [&] { ++hits; failedRead = branch + 0x18; };
            assert(!app->enable() && !frozen && gameWrites == 0 && !std::filesystem::exists(journalPath));
            assert(hits == 1 && failedRead == 0);
        }
        throwsAndCleans([] {}, "Patch write failed; original bytes restored", 4, {2});
        std::cout << "PASS freeze/check exceptions and fully restored partial writes clean journal after unfreeze\n";
        {
            auto app = controller(); failedWrites = {2, 3};
            bool caught = false;
            try { app->enable(); }
            catch (const std::runtime_error& error) {
                caught = std::string(error.what()).starts_with("Restore failed; snapshot retained");
            }
            assert(caught && !frozen && std::filesystem::exists(journalPath));
            assert(gameWrites == 3 && (failedWriteHits == std::vector<std::size_t>{2, 3}));
            assert((failedWindowValues == std::vector<std::uint32_t>{0x11220000, originalWindow}));
            assert(!app->unpublishedArena_);
            const auto record = app->journal_.load();
            assert(record && PatchTransaction::inspect(*app->memory_, record->edits) == PatchState::Partial);
        }
        std::cout << "PASS failed partial-write rollback retains recovery journal\n";
        {
            auto app = controller();
            HANDLE locked = INVALID_HANDLE_VALUE;
            onFreeze = [&] {
                locked = CreateFileW(journalPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                assert(locked != INVALID_HANDLE_VALUE);
                throw std::runtime_error("original freeze error");
            };
            bool caught = false;
            try { app->enable(); }
            catch (const std::runtime_error& error) { caught = std::string(error.what()) == "original freeze error"; }
            CloseHandle(locked);
            assert(caught && !frozen && std::filesystem::exists(journalPath));
        }
        RecoveryJournal(journalPath).remove();
        std::cout << "PASS cleanup failure preserves original exception\n";

        const auto reopen = [&] {
            // Keep bytes and recovery.bin: exercise the production restart path.
            auto app = std::make_unique<AppController>(directory);
            app->memory_ = std::make_unique<ProcessMemory>(GetCurrentProcessId());
            app->base_ = gowr::imageBase;
            return app;
        };
        const auto assertOriginals = [&](const auto& originals) {
            for (const auto& [address, value] : originals) assert(bytes.at(address) == value);
        };
        for (const bool partial : {false, true}) {
            auto app = controller(); app->config_.omniDirectional = false;
            const auto originals = bytes;
            assert(app->enable());
            const auto record = *app->journal_.load();
            if (partial) {
                const auto& last = record.edits.back();
                seed(last.address, last.original.data(), last.original.size());
            }
            auto differentConfig = app->config_;
            differentConfig.mode = ParryMode::AlwaysPerfectOnBlock;
            differentConfig.omniDirectional = true;
            app->store_.save(differentConfig);
            app.reset(); gameWrites = 0; writeAddresses.clear();
            unsigned firstFieldReads = 0, freezes = 0;
            onFreeze = [&] { ++freezes; };
            onRead = [&](Address address, std::size_t size) {
                if (address == record.edits.front().address && size == record.edits.front().original.size()) {
                    assert(frozen); ++firstFieldReads;
                }
            };
            app = reopen(); app->poll();
            assert(!frozen && freezes == 1 && firstFieldReads == 1 && !app->saved_);
            assert(app->config_.mode == record.mode && app->config_.omniDirectional == record.omniDirectional);
            if (!partial) {
                assert(app->state_.conn == ConnectionState::Armed && app->state_.enabled &&
                       app->state_.hasBackupSnapshot && app->requested_ && gameWrites == 0);
                assert(app->transaction_->applied() == record.edits.size() && std::filesystem::exists(journalPath));
                app->requestStop();
            }
            const auto touched = record.edits.size() - (partial ? 1 : 0);
            assert(gameWrites == touched && writeAddresses.size() == touched);
            for (std::size_t i = 0; i < touched; ++i)
                assert(writeAddresses[i] == record.edits[touched - i - 1].address);
            assert(app->state_.conn == ConnectionState::AttachedStandby && !app->state_.enabled &&
                   !app->state_.hasBackupSnapshot && !app->transaction_ && !std::filesystem::exists(journalPath));
            assertOriginals(originals);
        }
        std::cout << "PASS production restart: one frozen inspection adopts complete patch, stays Armed, then stops exactly;\n"
                     "     partial restart rolls back only the touched prefix in the same freeze and deletes journal after thaw\n";

        for (const bool grow : {false, true}) {
            auto app = controller(); const auto originals = bytes;
            assert(app->enable()); const auto record = *app->journal_.load();
            const auto& last = record.edits.back();
            if (grow) seed(last.address, last.original.data(), last.original.size());
            app.reset(); gameWrites = 0; writeAddresses.clear();
            unsigned hits = 0;
            onFreeze = [&] {
                ++hits;
                if (grow) seed(last.address, last.replacement.data(), last.replacement.size());
                else for (const auto& edit : record.edits) seed(edit.address, edit.original.data(), edit.original.size());
            };
            app = reopen(); app->poll();
            assert(hits == 1 && !frozen && gameWrites == 0);
            assert(app->state_.enabled == grow && app->requested_ == grow);
            assert(app->state_.conn == (grow ? ConnectionState::Armed : ConnectionState::AttachedStandby));
            if (grow) {
                assert(app->transaction_->applied() == record.edits.size() && std::filesystem::exists(journalPath));
                onFreeze = {}; app->requestStop();
            }
            assert(!app->transaction_ && !std::filesystem::exists(journalPath));
            assertOriginals(originals);
        }
        std::cout << "PASS production recovery uses frozen state after pre-freeze prefix growth or complete shrink\n";

        {
            auto app = controller(); assert(app->enable());
            auto record = *app->journal_.load();
            const auto& last = record.edits.back();
            seed(last.address, last.original.data(), last.original.size());
            SuspendedReader reader;
            fixturePid = reader.process.dwProcessId;
            record.process = {fixturePid, 1};
            app->journal_.save(record);
            app.reset(); gameWrites = 0; writeAddresses.clear();
            app = reopen(); app->hero_ = hero; app->recover();
            assert(!frozen && !app->saved_ && !app->requested_ && gameWrites == 0);
            assert(app->transaction_->applied() == record.edits.size() - 1 && std::filesystem::exists(journalPath));
            unsigned hits = 0;
            std::map<Address, std::byte> changed;
            onFreeze = [&] {
                ++hits; seed(last.address, last.replacement.data(), last.replacement.size()); changed = bytes;
            };
            bool caught = false;
            try { app->poll(); }
            catch (const std::runtime_error& error) {
                caught = std::string(error.what()) == "Patched fields changed; recovery snapshot retained";
            }
            assert(caught && hits == 1 && !frozen && gameWrites == 0 && writeAddresses.empty());
            assert(bytes == changed && std::filesystem::exists(journalPath));
        }
        for (const bool shrinkAll : {false, true}) {
            auto app = controller(); assert(app->enable());
            const auto record = *app->journal_.load();
            app.reset(); gameWrites = 0; writeAddresses.clear();
            app = reopen(); app->poll();
            assert(app->state_.enabled && gameWrites == 0);
            unsigned hits = 0;
            std::map<Address, std::byte> changed;
            onFreeze = [&] {
                ++hits;
                const auto first = shrinkAll ? 0 : record.edits.size() - 1;
                for (std::size_t i = first; i < record.edits.size(); ++i) {
                    const auto& edit = record.edits[i]; seed(edit.address, edit.original.data(), edit.original.size());
                }
                changed = bytes;
            };
            bool caught = false;
            try { app->requestStop(); }
            catch (const std::runtime_error& error) {
                caught = std::string(error.what()) == "Patched fields changed; recovery snapshot retained";
            }
            assert(caught && hits == 1 && !frozen && gameWrites == 0 && writeAddresses.empty());
            assert(bytes == changed && std::filesystem::exists(journalPath));
        }
        RecoveryJournal(journalPath).remove();
        std::cout << "PASS delayed partial recovery rejects prefix growth; adopted complete recovery rejects partial/full shrink;\n"
                     "     zero rollback writes, mutated game bytes and recovery journal retained\n";

        const auto unload = [&](const RecoveryRecord& record) {
            bytes.erase(bytes.lower_bound(hero.gameObject), bytes.lower_bound(arena));
            forbiddenReads[hero.gameObject] = arena - hero.gameObject;
            allowedDcbProbe = hero.dcb + gowr::moveList;
            assert(bytes.lower_bound(hero.gameObject) == bytes.lower_bound(arena));
            seed<Address>(record.imageBase + gowr::player, 0);
            gameWrites = 0; writeAddresses.clear();
        };
        constexpr Address delta = 0x1000000;
        const auto installNewHero = [&](const auto& originals, Address base) {
            for (const auto& [address, value] : originals)
                if (address >= hero.gameObject && address < arena) bytes[address + delta] = value;
            const auto relocate = [&](Address field) {
                Address pointer = 0;
                for (unsigned i = 0; i < 8; ++i)
                    pointer |= static_cast<Address>(std::to_integer<unsigned char>(originals.at(field + i))) << (i * 8);
                seed(field + delta, pointer + delta);
            };
            for (const auto field : {hero.gameObject + gowr::creature, hero.creature + gowr::moveSystem,
                 Address{0x150000}, hero.moveSystem + gowr::dcbData, hero.dcb + gowr::moveList,
                 hero.dcb + gowr::globalBranches, hero.creature + 8, branch, branch + 8,
                 move(999), move(1000), move(1002), move(2422), move(2449) + 0x20, Address{0x800000},
                 Address{0x820000}, guardBranches, reactionGroup + 0x20, reactionsHeader, reactions, reaction}) relocate(field);
            for (const auto known : gowr::knownMoves) relocate(hero.moves + known.index * 8);
            for (const auto index : {999u, 1000u, 1009u, 1022u}) relocate(hero.moves + index * 8);
            for (const auto index : guardMoves) {
                relocate(hero.moves + index * 8); relocate(move(index) + 0x20);
                relocate(0x830000 + index * 8);
            }
            for (unsigned i = 0; i < gowr::globalBranchCount; ++i) relocate(0x810000 + i * 8);
            seed(base + gowr::player, hero.gameObject + delta);
        };
        const auto reopenedAt = [&](Address base) {
            auto app = std::make_unique<AppController>(directory);
            app->memory_ = std::make_unique<ProcessMemory>(GetCurrentProcessId());
            app->base_ = base; return app;
        };
        {
            auto app = controller(relocated); const auto originals = bytes;
            app->poll(); app->toggle(); const auto record = *app->journal_.load();
            unload(record); app->poll();
            assert(gameWrites == 2 && (writeAddresses == std::vector<Address>{slot, slot + 8}));
            assert(!app->transaction_ && !std::filesystem::exists(journalPath) && app->requested_ &&
                   app->state().conn == ConnectionState::WaitingForHero && app->state().pendingEnable &&
                   app->state().detailLine == L"等待奎托斯 · 载入后自动开启");
            installNewHero(originals, relocated); app->poll();
            assert(app->state().conn == ConnectionState::Armed && app->requested_ && allocations == 2);
            const auto next = *app->journal_.load();
            assert(next.heroDcb == hero.dcb + delta && next.imageBase == relocated);
            assert(next.edits.back().address == slot);
            app->toggle(); assert(!std::filesystem::exists(journalPath));
        }
        std::cout << "PASS ASLR unload never reads/writes old DCB, clears handle then owner; new DCB auto-rearms with new journal\n";
        for (const int action : {0, 1, 2}) {
            auto app = controller(relocated); const auto originals = bytes;
            app->poll(); app->toggle(); unload(*app->journal_.load()); app->poll();
            installNewHero(originals, relocated);
            seed<std::uint32_t>(handleObject + delta + 0x1e8, 0);
            const auto allocated = allocations, writes = gameWrites;
            unsigned freezes = 0; onFreeze = [&] { ++freezes; };
            app->poll(); app->poll();
            assert(allocations == allocated && gameWrites == writes && freezes == 0 &&
                   !app->transaction_ && !std::filesystem::exists(journalPath) && app->requested_ &&
                   app->state().conn == ConnectionState::WaitingForHero && app->state().pendingEnable);
            if (action == 1) app->toggle();
            if (action == 2) app->requestStop();
            seed<std::uint32_t>(handleObject + delta + 0x1e8, 1u << 25);
            app->poll(); app->poll();
            if (action == 0) {
                const auto next = *app->journal_.load();
                assert(app->state().conn == ConnectionState::Armed && next.heroDcb == hero.dcb + delta &&
                       allocations == allocated + 1 && freezes == 1 && gameWrites == writes + next.edits.size());
                app->toggle(); assert(!app->transaction_ && !std::filesystem::exists(journalPath));
            } else {
                assert(!app->requested_ && !app->transaction_ && !app->state().pendingEnable &&
                       app->state().conn == ConnectionState::AttachedStandby && app->stopped() &&
                       allocations == allocated && gameWrites == writes && freezes == 0 &&
                       !std::filesystem::exists(journalPath));
            }
        }
        {
            auto app = controller(relocated); app->poll(); unsigned hits = 0;
            onFreeze = [&] { ++hits; seed<std::uint32_t>(handleObject + 0x1e8, 0); };
            app->toggle(); onFreeze = {};
            assert(hits == 1 && allocations == 1 && gameWrites == 0);
            app->poll(); app->poll();
            assert(allocations == 1 && gameWrites == 0 && !std::filesystem::exists(journalPath) &&
                   app->state().pendingEnable);
            seed<std::uint32_t>(handleObject + 0x1e8, 1u << 25); app->poll();
            assert(app->state().conn == ConnectionState::Armed && allocations == 1);
            app->toggle();
        }
        std::cout << "PASS unavailable native handle waits across polls without allocation/publication; ready handle rearms once, toggle/stop cancel\n";
        {
            auto app = controller(relocated); app->poll(); app->toggle();
            const auto record = *app->journal_.load(); unload(record);
            seed<std::uint64_t>(slot, 0xabcdef0123456789);
            const auto owner = load<Address>(*app->memory_, slot + 8);
            app->poll(); app->poll();
            assert(gameWrites == 0 && load<std::uint64_t>(*app->memory_, slot) == 0xabcdef0123456789 &&
                   load<Address>(*app->memory_, slot + 8) == owner && !std::filesystem::exists(journalPath));
            const auto lines = logLines();
            assert(lines.size() == 1 && lines[0].find("retire_conflict") != std::string::npos);
        }
        for (const bool legacyMask : {false, true}) {
            auto app = controller(relocated); app->config_.mode = ParryMode::AlwaysPerfectOnBlock;
            app->poll(); app->toggle(); auto record = *app->journal_.load();
            auto& activation = record.edits.back();
            assert(load<std::uint64_t>(*app->memory_, activation.address) == gowr::blockHitFlags);
            if (legacyMask) {
                std::ranges::fill(activation.replacement, std::byte{0xff});
                seed(activation.address, UINT64_MAX);
                app->journal_.save(record);
                app = reopenedAt(relocated);
            }
            unload(record); app->poll();
            assert(gameWrites == 1 && writeAddresses == std::vector<Address>{activation.address} &&
                   load<std::uint64_t>(*app->memory_, activation.address) == 0 && !std::filesystem::exists(journalPath));
        }
        {
            auto app = controller(relocated); app->poll(); app->toggle();
            const auto record = *app->journal_.load(); unload(record);
            failedRead = slot;
            app->poll();
            assert(failedRead == 0 && gameWrites == 0 && !app->transaction_ && !frozen &&
                   !std::filesystem::exists(journalPath));
            const auto lines = logLines();
            assert(lines.size() == 1 && lines[0].find("retire_unreadable") != std::string::npos);
        }
        std::cout << "PASS unload preserves foreign slot/owner with one diagnostic; manual omni retires only remote activation\n";
        {
            auto app = controller(relocated); app->poll(); app->toggle();
            const auto record = *app->journal_.load();
            constexpr Address creature = 0x180000, system = 0x190000, object = 0x1a0000;
            seed(hero.gameObject + gowr::creature, creature);
            seed(creature + gowr::moveSystem, system); seed(system, hero.moveSystem);
            seed(creature + 8, object); zero(object, 0x200);
            seed<std::uint32_t>(object + 0x1e8, 1u << 25);
            seed<std::uint16_t>(object + 0x1dc, 0x2345); seed<std::uint16_t>(object + 0x1de, 8);
            gameWrites = 0; writeAddresses.clear(); app->poll();
            assert(app->state().conn == ConnectionState::Armed && app->hero_->dcb == hero.dcb &&
                   app->hero_->creature == creature && gameWrites == record.edits.size() * 2);
            for (std::size_t i = 0; i < record.edits.size(); ++i)
                assert(writeAddresses[i] == record.edits[record.edits.size() - 1 - i].address);
            assert(load<std::uint64_t>(*app->memory_, slot) == ((8u << 18) | (0x2345u << 1) | 1));
            app->requestStop();
        }
        std::cout << "PASS same-DCB creature change fully restores old transaction then publishes new handle\n";
        for (const int method : {0, 1, 2}) {
            auto app = controller(relocated); app->poll(); app->toggle();
            const auto record = *app->journal_.load();
            unsigned hits = 0;
            if (method < 2) unload(record);
            else {
                onFreeze = [&] { if (++hits == 1) unload(record); };
            }
            if (method == 0) app->toggle(); else app->requestStop();
            assert(!frozen && !app->requested_ && !app->transaction_ && !std::filesystem::exists(journalPath));
            assert((writeAddresses == std::vector<Address>{slot, slot + 8}));
        }
        for (const bool stop : {false, true}) {
            auto app = controller(relocated); const auto originals = bytes;
            app->poll(); app->toggle(); unload(*app->journal_.load()); app->poll();
            if (stop) app->requestStop(); else app->toggle();
            assert(!app->requested_ && !app->state().pendingEnable);
            installNewHero(originals, relocated); app->poll();
            assert(app->state().conn == ConnectionState::AttachedStandby && !app->transaction_);
        }
        std::cout << "PASS toggle/stop and frozen disable tolerate unload; waiting toggle/stop cancel automatic reattach\n";
        for (const int state : {0, 1, 2}) {
            auto app = controller(relocated); const auto originals = bytes;
            app->poll(); app->toggle(); const auto record = *app->journal_.load(); app.reset();
            if (state == 2) {
                seed<Address>(relocated + gowr::player, 0); gameWrites = 0; writeAddresses.clear();
            } else {
                unload(record);
                if (state == 0) installNewHero(originals, relocated);
            }
            app = reopenedAt(relocated); app->poll();
            if (state == 2) {
                assert(app->saved_ && gameWrites == 0 && std::filesystem::exists(journalPath));
                seed(relocated + gowr::player, hero.gameObject); app->poll();
                assert(app->state().conn == ConnectionState::Armed); app->requestStop();
            } else {
                assert(!app->saved_ && !app->transaction_ && !std::filesystem::exists(journalPath) &&
                       gameWrites == 2 && (writeAddresses == std::vector<Address>{slot, slot + 8}));
                assert(app->state().conn == (state == 0 ? ConnectionState::AttachedStandby : ConnectionState::WaitingForHero));
            }
        }
        {
            auto app = controller(relocated); app->poll(); app->toggle();
            const auto record = *app->journal_.load(); app.reset();
            unsigned hits = 0;
            onFreeze = [&] { if (++hits == 1) unload(record); };
            app = reopenedAt(relocated); app->poll();
            assert(hits == 2 && !frozen && gameWrites == 2 && !app->transaction_ &&
                   !app->saved_ && !std::filesystem::exists(journalPath));
        }
        std::cout << "PASS restart retires stale DCB with new hero or no hero; readable hidden DCB waits then adopts Armed\n";
        {
            SuspendedReader reader(relocated); reader.instructionPointer(relocated + 0xcac1ab);
            auto app = controller(relocated, reader.process.dwProcessId); app->poll(); app->toggle();
            const auto record = *app->journal_.load(); unload(record);
            reader.instructionPointer(relocated + 0xcac1a4); app->poll();
            assert(gameWrites == 0 && app->transaction_ && std::filesystem::exists(journalPath));
            reader.instructionPointer(relocated + 0xcac1ab); app->poll();
            assert(gameWrites == 2 && !app->transaction_ && !std::filesystem::exists(journalPath));
        }
        for (const bool exited : {false, true}) {
            auto app = controller(relocated); app->poll();
            unsigned hits = 0;
            onRead = [&](Address address, std::size_t) {
                if (!hits && address == branch + 8) {
                    ++hits; bytes.erase(0x730000); processAlive = !exited;
                }
            };
            app->toggle();
            assert(hits == 1 && gameWrites == 0 && !std::filesystem::exists(journalPath));
            assert(app->state().conn == (exited ? ConnectionState::WaitingForGame : ConnectionState::WaitingForHero));
        }
        std::cout << "PASS busy native reader delays retirement; prepare read failure waits, target exit cleans up without publication\n";
        for (const int action : {0, 1, 2}) {
            auto app = controller(relocated); const auto originals = bytes;
            app->poll(); app->toggle(); const auto record = *app->journal_.load();
            const auto transaction = app->transaction_.get();
            const auto journal = journalBytes();
            unsigned freezes = 0; onFreeze = [&] { ++freezes; };
            gameWrites = 0; writeAddresses.clear();
            for (const auto& edit : record.edits)
                if (edit.address < slot || edit.address >= slot + 512)
                    forbiddenReads[edit.address] = edit.original.size();
            seed<Address>(relocated + gowr::player, 0); app->poll(); app->poll();
            assert(freezes == 0 && gameWrites == 0 && app->transaction_.get() == transaction &&
                   journalBytes() == journal && app->requested_ && app->state().pendingEnable &&
                   app->hero_ == hero && app->state().conn == ConnectionState::WaitingForHero);
            if (action == 0) {
                seed(relocated + gowr::player, hero.gameObject); app->poll();
                assert(gameWrites == 0 && freezes == 0 && allocations == 1 &&
                       app->transaction_.get() == transaction && app->state().conn == ConnectionState::Armed);
                forbiddenReads.clear(); app->toggle();
            } else { forbiddenReads.clear(); if (action == 1) app->toggle(); else app->requestStop(); }
            assert(freezes == 1 && gameWrites == record.edits.size() && !app->transaction_ &&
                   !app->requested_ && !app->state().pendingEnable && !std::filesystem::exists(journalPath));
            for (std::size_t i = 0; i < record.edits.size(); ++i)
                assert(writeAddresses[i] == record.edits[record.edits.size() - 1 - i].address);
            for (const auto& [address, value] : originals) {
                if (action && address >= relocated + gowr::player && address < relocated + gowr::player + 8) continue;
                assert(bytes.at(address) == value);
            }
        }
        std::cout << "PASS hidden live DCB retains complete transaction/journal; same DCB resumes without publication; cancel/stop restore all fields\n";
        for (const Address readField : {slot, relocated + gowr::player, hero.dcb + gowr::moveList + 8})
        for (const bool restart : {false, true}) {
            auto app = controller(relocated); const auto originals = bytes;
            app->poll(); app->toggle(); const auto record = *app->journal_.load();
            const auto journal = journalBytes();
            if (restart) { app.reset(); app = reopenedAt(relocated); }
            gameWrites = 0; writeAddresses.clear(); unsigned hits = 0;
            onFreeze = [&] { if (++hits == 1) failedRead = readField; };
            if (restart) app->poll(); else app->requestStop();
            assert(hits == 1 && failedRead == 0 && !frozen && gameWrites == 0 &&
                   journalBytes() == journal && (restart ? app->saved_.has_value() : app->transaction_ != nullptr));
            onFreeze = {};
            app->poll();
            if (restart) {
                assert(app->state().conn == ConnectionState::Armed && app->boundHandle_ == 0x1c2469 &&
                       !app->saved_ && gameWrites == 0);
                app->toggle();
            }
            assert(!std::filesystem::exists(journalPath) && !app->transaction_ && gameWrites == record.edits.size());
            for (std::size_t i = 0; i < record.edits.size(); ++i)
                assert(writeAddresses[i] == record.edits[record.edits.size() - 1 - i].address);
            for (const auto& [address, value] : originals) assert(bytes.at(address) == value);
        }
        std::cout << "PASS live slot read failure during disable/recover keeps full journal and retries complete restoration\n";
        {
            auto app = controller(relocated); app->poll(); app->toggle();
            const auto record = *app->journal_.load(); unload(record);
            seed<std::uint64_t>(slot, 0x1c0069);
            const auto owner = load<Address>(*app->memory_, slot + 8);
            app->poll();
            assert(gameWrites == 0 && load<std::uint64_t>(*app->memory_, slot) == 0x1c0069 &&
                   load<Address>(*app->memory_, slot + 8) == owner && !std::filesystem::exists(journalPath));
            assert(logLines().size() == 1 && logLines()[0].find("retire_conflict") != std::string::npos);
        }
        for (const bool restart : {false, true}) {
            auto app = controller(relocated); app->poll(); app->toggle();
            const auto old = *app->journal_.load();
            if (restart) { app.reset(); app = reopenedAt(relocated); }
            seed<std::uint16_t>(handleObject + 0x1dc, 0x5678);
            gameWrites = 0; writeAddresses.clear(); app->poll();
            const auto handle = (7u << 18) | (0x5678u << 1) | 1;
            assert(app->hero_ == hero && app->state().conn == ConnectionState::Armed &&
                   app->boundHandle_ == handle && load<std::uint64_t>(*app->memory_, slot) == handle &&
                   gameWrites == old.edits.size() * 2 && allocations == 2);
            for (std::size_t i = 0; i < old.edits.size(); ++i)
                assert(writeAddresses[i] == old.edits[old.edits.size() - 1 - i].address);
            const auto next = *app->journal_.load();
            std::uint64_t savedHandle; std::memcpy(&savedHandle, next.edits.back().replacement.data(), 8);
            assert(savedHandle == handle); app->toggle();
        }
        std::cout << "PASS noncontiguous foreign handle preserves owner; handle-only changes rebind live and recovered transactions\n";
        for (const bool exited : {false, true}) {
            auto app = controller(relocated); app->poll();
            failArenaWrite = true;
            onArenaWritten = [&] { processAlive = !exited; };
            bool caught = false;
            try { app->toggle(); }
            catch (const std::runtime_error& error) {
                caught = true;
                assert(!exited);
                const std::string message = error.what();
                assert(message.find("Write unpublished patch data") != std::string::npos &&
                       message.find(std::to_string(arena)) != std::string::npos);
            }
            assert(caught == !exited && arenaWriteFailures == 1 && gameWrites == 0 && !frozen &&
                   !app->transaction_ && !std::filesystem::exists(journalPath));
            if (exited) assert(!app->memory_ && app->state().conn == ConnectionState::WaitingForGame);
        }
        for (const int action : {0, 1, 2, 3}) {
            auto app = controller(relocated); app->poll();
            if (action) app->toggle();
            if (action == 2) { app.reset(); app = reopenedAt(relocated); }
            if (action == 3) unload(*app->journal_.load());
            gameWrites = 0; unsigned hits = 0;
            onFreeze = [&] { ++hits; processAlive = false; throw std::runtime_error("target exited at freeze"); };
            if (action == 0) app->toggle(); else if (action == 1) app->requestStop(); else app->poll();
            assert(hits == 1 && gameWrites == 0 && !frozen && !app->memory_ && !app->transaction_ &&
                   !app->saved_ && !std::filesystem::exists(journalPath) &&
                   app->state().conn == ConnectionState::WaitingForGame);
        }
        {
            auto app = controller(relocated); app->config_.mode = ParryMode::AlwaysPerfectOnBlock;
            app->config_.omniDirectional = false; app->poll(); app->toggle();
            unload(*app->journal_.load()); unsigned hits = 0; onFreeze = [&] { ++hits; };
            app->poll();
            assert(hits == 0 && gameWrites == 0 && !app->transaction_ && !std::filesystem::exists(journalPath));
        }
        {
            SuspendedReader reader(relocated); reader.instructionPointer(relocated + 0xcac1ab);
            auto app = controller(relocated, reader.process.dwProcessId); app->poll(); app->toggle();
            unload(*app->journal_.load()); reader.instructionPointer(relocated + 0xcac1a4); app->poll();
            assert(app->state().pendingEnable && app->transaction_ &&
                   app->state().detailLine == L"等待当前命中判定结束");
            bytes.erase(relocated + gowr::player); app->requestStop();
            assert(!app->state().pendingEnable && !app->requested_ && app->transaction_ &&
                   std::filesystem::exists(journalPath));
        }
        std::cout << "PASS live arena write failure surfaces address; dead target/freeze races clean up; empty retirement skips freeze; cancellation snapshot updates\n";
        // R1: the observation made after recovery thaws must not change tx ownership.
        for (const bool newDcb : {false, true}) {
            auto app = controller(relocated); const auto originals = bytes;
            app->poll(); app->toggle(); const auto record = *app->journal_.load(); app.reset();
            app = reopenedAt(relocated); gameWrites = 0; writeAddresses.clear();
            unsigned thaws = 0;
            onThaw = [&] {
                if (++thaws != 1) return;
                if (newDcb) { unload(record); installNewHero(originals, relocated); }
                else {
                    seed<Address>(relocated + gowr::player, 0);
                    for (const auto& edit : record.edits)
                        if (edit.address < slot || edit.address >= slot + 512)
                            forbiddenReads[edit.address] = edit.original.size();
                }
            };
            app->poll(); onThaw = {};
            assert(thaws >= 1 && !app->saved_ && app->transaction_ && app->requested_);
            if (newDcb) {
                const auto next = *app->journal_.load();
                assert(thaws == 3 && app->hero_->dcb == hero.dcb + delta && next.heroDcb == app->hero_->dcb &&
                       app->state().conn == ConnectionState::Armed && allocations == 2 &&
                       gameWrites == 2 + next.edits.size());
                assert(writeAddresses[0] == slot && writeAddresses[1] == slot + 8);
                app->toggle(); assert(!app->transaction_ && !std::filesystem::exists(journalPath));
            } else {
                assert(thaws == 1 && app->hero_ == hero && app->state().conn == ConnectionState::WaitingForHero &&
                       gameWrites == 0 && app->journal_.load()->heroDcb == hero.dcb &&
                       app->state().detailLine == L"过场隐藏 · 补丁保持待恢复");
                seed(relocated + gowr::player, hero.gameObject); app->poll();
                assert(app->hero_ == hero && app->state().conn == ConnectionState::Armed && gameWrites == 0);
                forbiddenReads.clear(); app->toggle(); assertOriginals(originals);
            }
        }
        std::cout << "PASS recovery-thaw new DCB retires old owner before publishing; hidden player retains transaction ownership\n";

        // R2: saved_ for this live process is unfinished work even before adoption.
        for (const bool hidden : {false, true}) {
            auto app = controller(relocated); const auto originals = bytes;
            app->poll(); app->toggle(); const auto record = *app->journal_.load(); app.reset();
            app = reopenedAt(relocated); gameWrites = 0; writeAddresses.clear();
            const auto journal = journalBytes(); unsigned hits = 0;
            if (hidden) seed<Address>(relocated + gowr::player, 0);
            else onFreeze = [&] { ++hits; failedRead = slot; };
            if (hidden) onFreeze = [&] { ++hits; };
            app->poll();
            assert(app->saved_ && !app->transaction_ && !app->stopped() && journalBytes() == journal);
            if (hidden) {
                app->poll();
                assert(hits == 0 && app->state().conn == ConnectionState::WaitingForHero &&
                       app->state().detailLine == L"过场隐藏 · 待载入后接管恢复");
            }
            app->requestStop();
            assert(app->stopping_ && !app->requested_ && app->saved_ && !app->stopped() &&
                   gameWrites == 0 && journalBytes() == journal && !frozen &&
                   app->state().detailLine == L"等待恢复原判定后退出");
            if (hidden) assert(hits == 1);
            if (!hidden) assert(hits == 2 && failedRead == 0);
            onFreeze = {}; seed(relocated + gowr::player, hero.gameObject); app->poll();
            assert(app->stopped() && !app->requested_ && !app->saved_ && !app->transaction_ &&
                   app->state().conn == ConnectionState::AttachedStandby && !std::filesystem::exists(journalPath));
            assert(gameWrites == record.edits.size() && writeAddresses.size() == record.edits.size());
            for (std::size_t i = 0; i < record.edits.size(); ++i)
                assert(writeAddresses[i] == record.edits[record.edits.size() - 1 - i].address);
            assertOriginals(originals);
        }
        {
            auto app = controller(relocated); app->poll(); app->toggle(); app.reset();
            app = reopenedAt(relocated); assert(!app->stopped());
            auto pending = *app->saved_;
            app->memory_.reset(); assert(app->stopped());
            app->memory_ = std::make_unique<ProcessMemory>(MAXDWORD);
            ++pending.process.created; app->saved_ = pending; assert(app->stopped());
            --pending.process.created; app->saved_ = pending; processAlive = false; assert(app->stopped());
        }
        std::cout << "PASS pending live recovery blocks exit; explicit stop persists through hidden/read-failed adoption and restores in reverse\n";
        {
            auto app = controller(relocated); const auto originals = bytes;
            app->poll(); app->toggle(); app.reset(); app = reopenedAt(relocated);
            unsigned thaws = 0;
            onThaw = [&] { if (++thaws == 1) bytes.erase(relocated + gowr::player); };
            app->poll(); onThaw = {};
            assert(thaws == 1 && app->transaction_ && !app->saved_ && app->requested_ &&
                   app->state().conn == ConnectionState::Armed && app->state().enabled &&
                   app->state().hasBackupSnapshot);
            app->toggle();
            assert(!app->requested_ && app->transaction_ && std::filesystem::exists(journalPath));
            seed(relocated + gowr::player, hero.gameObject); app->poll();
            assert(app->stopped() && !std::filesystem::exists(journalPath)); assertOriginals(originals);
        }
        for (const bool stop : {false, true}) {
            SuspendedReader reader(relocated); reader.instructionPointer(relocated + 0xcac1ab);
            auto app = controller(relocated, reader.process.dwProcessId); const auto originals = bytes;
            app->poll(); app->toggle(); const auto record = *app->journal_.load();
            if (!stop) {
                const auto& last = record.edits.back(); seed(last.address, last.original.data(), last.original.size());
            }
            app.reset(); app = reopenedAt(relocated); app->stopping_ = stop;
            reader.instructionPointer(relocated + 0xcac1a4);
            unsigned hits = 0; onFreeze = [&] { ++hits; }; gameWrites = 0; writeAddresses.clear();
            app->poll();
            assert(hits == 1 && !frozen && app->transaction_ && !app->saved_ && !app->requested_ &&
                   gameWrites == 0 && std::filesystem::exists(journalPath) &&
                   app->state().detailLine == (stop ? L"等待恢复原判定后退出" : L"等待当前命中判定结束"));
            reader.instructionPointer(relocated + 0xcac1ab); app->poll();
            assert(hits == 2 && app->stopped() && !std::filesystem::exists(journalPath));
            const auto touched = record.edits.size() - (stop ? 0 : 1);
            assert(writeAddresses.size() == touched);
            for (std::size_t i = 0; i < touched; ++i)
                assert(writeAddresses[i] == record.edits[touched - 1 - i].address);
            assertOriginals(originals);
        }
        std::cout << "PASS adoption snapshot stays cancellable after thaw read failure; busy adoption freezes only once per poll\n";

        // R3: deterministic mismatch on the same five pointers must reach frozen retirement.
        for (const bool stop : {false, true}) {
            auto app = controller(relocated); app->poll(); app->toggle();
            const auto record = *app->journal_.load();
            seed<std::uint32_t>(hero.dcb + gowr::moveList + 8, 2100);
            for (const auto& edit : record.edits)
                if (edit.address < slot || edit.address >= slot + 512)
                    forbiddenReads[edit.address] = edit.original.size();
            gameWrites = 0; writeAddresses.clear(); unsigned hits = 0;
            onFreeze = [&] { ++hits; };
            if (stop) app->requestStop(); else app->toggle();
            assert(hits == 2 && app->stopped() && !app->transaction_ && !app->requested_ &&
                   !std::filesystem::exists(journalPath) && app->state().conn == ConnectionState::WaitingForHero &&
                   (writeAddresses == std::vector<Address>{slot, slot + 8}));
        }
        std::cout << "PASS same-address confirmed hero mismatch allows toggle/exit to retire only resident fields\n";

        // R4: deletion failures after successful thaw remain filesystem errors, never null dereferences.
        for (const int action : {0, 1, 2, 3}) {
            auto app = controller(relocated); app->poll();
            if (action) app->toggle();
            if (action == 2) { app.reset(); app = reopenedAt(relocated); }
            if (action == 3) unload(*app->journal_.load());
            HANDLE locked = INVALID_HANDLE_VALUE; unsigned hits = 0;
            onFreeze = [&] {
                ++hits; processAlive = false;
                locked = CreateFileW(journalPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                assert(locked != INVALID_HANDLE_VALUE);
            };
            bool caught = false;
            try {
                if (action == 0) app->enable();
                else if (action == 1) app->disable();
                else if (action == 2) app->recover();
                else app->retireUnloadedHero(app->transaction_->snapshot());
            } catch (const std::filesystem::filesystem_error& error) {
                caught = true;
                assert(error.path1() == journalPath && error.code().value() != 0);
            }
            assert(caught && hits == 1 && !frozen && !app->memory_ && std::filesystem::exists(journalPath));
            assert(CloseHandle(locked)); onFreeze = {};
        }
        std::cout << "PASS exited target plus locked recovery exposes filesystem deletion error from all four operations\n";

        // Recoverable reads still explicitly verify resume, so a live resume failure is visible.
        for (const int action : {0, 1, 2}) {
            auto app = controller(relocated); app->poll();
            if (action) app->toggle();
            if (action == 2) { app.reset(); app = reopenedAt(relocated); }
            gameWrites = 0; unsigned hits = 0;
            onFreeze = [&] { ++hits; failedRead = action ? slot : branch + 0x18; failRelease = true; };
            bool caught = false;
            try {
                if (action == 0) app->enable(); else if (action == 1) app->disable(); else app->recover();
            } catch (const std::runtime_error& error) { caught = std::string(error.what()) == "injected resume failure"; }
            assert(caught && hits == 1 && failedRead == 0 && releaseFailures == 1 && !frozen &&
                   processAlive && gameWrites == 0);
            if (action) assert(std::filesystem::exists(journalPath));
        }
        {
            auto app = controller(relocated); app->poll(); app->toggle(); auto record = *app->journal_.load();
            record.edits.back().original.resize(1); record.edits.back().replacement.resize(1);
            app->journal_.save(record); app.reset(); app = reopenedAt(relocated);
            const auto journal = journalBytes(); gameWrites = 0;
            bool caught = false;
            try { app->poll(); }
            catch (const std::runtime_error& error) {
                caught = std::string(error.what()) == "Invalid recovery slot handle width; snapshot retained";
            }
            assert(caught && app->saved_ && gameWrites == 0 && journalBytes() == journal);
        }
        {
            auto app = controller(relocated); const auto originals = bytes;
            app->config_.mode = ParryMode::AlwaysPerfectOnBlock; app->config_.omniDirectional = false;
            app->poll(); app->toggle(); const auto record = *app->journal_.load();
            app.reset(); unload(record); installNewHero(originals, relocated); app = reopenedAt(relocated);
            const auto enables = writingEnables; unsigned hits = 0; onFreeze = [&] { ++hits; };
            app->poll();
            assert(hits == 0 && writingEnables == enables && gameWrites == 0 && !app->saved_ &&
                   !std::filesystem::exists(journalPath) && app->state().conn == ConnectionState::AttachedStandby);
        }
        {
            auto app = controller(relocated); app->poll(); unsigned hits = 0;
            onFreeze = [&] { ++hits; seed<std::uint16_t>(handleObject + 0x1dc, 0x5678); };
            app->toggle();
            assert(hits == 1 && !app->transaction_ && app->state().pendingEnable &&
                   app->state().conn == ConnectionState::WaitingForHero && app->requested_);
            onFreeze = {}; app->toggle();
            assert(!app->requested_ && !app->state().pendingEnable && !app->transaction_);
            app->poll(); assert(app->state().conn == ConnectionState::AttachedStandby && allocations == 1);
        }
        std::cout << "PASS read retry verifies resume; short recovery handle rejected; resident-free restart skips writing/freeze; blocked enable stays cancellable\n";
        RecoveryJournal(journalPath).remove();
    }
};
}

int main(int argc, char** argv) {
    assert(argc == 2);
    AppControllerTests::run(argv[1]);
}
