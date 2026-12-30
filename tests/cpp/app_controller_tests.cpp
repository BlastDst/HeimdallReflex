#include "../../src/core/app_controller.hpp"
#include "../../src/core/patch_engine.hpp"
#include "../../src/core/process_freeze.hpp"
#include "../../src/core/gowr_offsets.hpp"
#include <cassert>
#include <cstring>
#include <functional>
#include <iostream>
#include <map>
#include <set>

using namespace heimdall;

namespace {
// Link-time process boundary doubles; AppController, PatchEngine, VersionGuard,
// PatchTransaction and the on-disk RecoveryJournal are the production code.
std::map<Address, std::byte> bytes;
std::function<void()> onFreeze;
std::set<std::size_t> failedWrites;
std::size_t gameWrites, allocations;
Address failedRead;
bool frozen;
std::filesystem::path journalPath;
constexpr Address arena = 0x900000, branch = 0x700000, handleObject = 0x720000;
constexpr Address slot = gowr::imageBase + gowr::globalBlockSlots;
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

void fixture() {
    bytes.clear(); onFreeze = {}; failedWrites.clear();
    gameWrites = allocations = 0; failedRead = 0; frozen = false;
    seed(gowr::imageBase + gowr::player, hero.gameObject);
    seed(hero.gameObject + gowr::creature, hero.creature);
    seed<Address>(hero.creature + gowr::moveSystem, 0x150000);
    seed(0x150000, hero.moveSystem);
    seed(hero.moveSystem + gowr::dcbData, hero.dcb);
    seed(hero.dcb + gowr::moveList, hero.moves);
    seed(hero.dcb + gowr::moveList + 8, gowr::moveCount);
    seed<Address>(hero.dcb + gowr::globalBranches, 0x810000);
    seed(hero.dcb + gowr::globalBranches + 8, gowr::globalBranchCount);
    for (auto known : gowr::knownMoves) {
        zero(move(known.index), 0x80);
        seed(hero.moves + known.index * 8, move(known.index));
        seed(move(known.index) + 0x68, known.name);
    }
    seed(hero.moves + 1009 * 8, move(1009));
    seed<Address>(move(2422), 0x800000);
    seed<std::uint32_t>(move(2422) + 8, 1);
    seed(0x800000, branch);
    zero(branch, 0x50);
    seed(branch, move(1008));
    seed<Address>(branch + 8, 0x730000);
    seed<std::uint16_t>(branch + 0x42, 0x42);
    zero(0x730000, 8); // Minimal native expression for publication tests.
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
ProcessMemory::ProcessMemory(DWORD pid) : handle_(GetCurrentProcess()), identity_{pid, 1} {}
ProcessMemory::~ProcessMemory() = default;
void ProcessMemory::enableWriting() { writable_ = true; }
bool ProcessMemory::alive() const { return true; }
Address ProcessMemory::allocate(std::size_t size) { ++allocations; zero(arena, size); return arena; }
bool ProcessMemory::read(Address address, void* data, std::size_t size) const {
    if (frozen && address == failedRead) { failedRead = 0; return false; }
    auto* out = static_cast<std::byte*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        const auto it = bytes.find(address + i);
        if (it == bytes.end()) return false;
        out[i] = it->second;
    }
    return true;
}
bool ProcessMemory::write(Address address, const void* data, std::size_t size) {
    assert(writable_);
    if (address == arena) { assert(!frozen); seed(address, data, size); return true; }
    assert(frozen);
    const bool fail = failedWrites.contains(++gameWrites);
    seed(address, data, fail ? size / 2 : size);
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
    frozen = false;
}

struct AppControllerTests {
    static void run(const std::filesystem::path& directory) {
        journalPath = directory / "recovery.bin";
        const auto controller = [&] {
            fixture();
            RecoveryJournal(journalPath).remove();
            auto app = std::make_unique<AppController>(directory);
            app->memory_ = std::make_unique<ProcessMemory>(GetCurrentProcessId());
            app->base_ = gowr::imageBase; app->hero_ = hero;
            app->config_.mode = ParryMode::AutoPerfectParry;
            return app;
        };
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
        rejects([] { seed<std::uint16_t>(handleObject + 0x1dc, 0x2345); });
        rejects([] { seed<std::uint64_t>(move(1008) + 0x68, 0); });
        std::cout << "PASS production enable rejects occupied slot, stale field, hero, handle and move identity; zero game writes\n";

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
            app->reconfigure_ = true;
            auto config = app->config_; config.soundFeedback = !config.soundFeedback;
            // An empty player chain delays poll without cancelling reconfiguration.
            seed<Address>(gowr::imageBase + gowr::player, 0);
            // configure writes config before poll, so check the pending flag after its
            // expected image-header read failure from this minimal fixture.
            try { app->configure(config); } catch (const std::runtime_error&) { }
            assert(app->reconfigure_);
        }
        std::cout << "PASS rejected attempts reuse unpublished arena; publication and journal share bytes; pending reconfiguration persists\n";

        const auto throwsAndCleans = [&](auto inject, std::set<std::size_t> failures = {}) {
            auto app = controller();
            onFreeze = inject; failedWrites = std::move(failures);
            bool caught = false;
            try { app->enable(); } catch (const std::runtime_error&) { caught = true; }
            assert(caught && !frozen && !std::filesystem::exists(journalPath));
            assert(load<Address>(*app->memory_, branch + 8) == 0x730000);
            assert(load<std::uint32_t>(*app->memory_, branch + 0x18) == 0);
        };
        throwsAndCleans([] { throw std::runtime_error("freeze constructor failure"); });
        throwsAndCleans([] { bytes.erase(gowr::imageBase + gowr::player); });
        throwsAndCleans([] { failedRead = branch + 0x18; });
        throwsAndCleans([] {}, {2});
        std::cout << "PASS freeze/check exceptions and fully restored partial writes clean journal after unfreeze\n";
        {
            auto app = controller(); failedWrites = {2, 3};
            bool caught = false;
            try { app->enable(); } catch (const std::runtime_error&) { caught = true; }
            assert(caught && !frozen && std::filesystem::exists(journalPath));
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
    }
};
}

int main(int argc, char** argv) {
    assert(argc == 2);
    AppControllerTests::run(argv[1]);
}
