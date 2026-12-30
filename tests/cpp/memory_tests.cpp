#include "../../src/core/version_guard.hpp"
#include "../../src/core/gowr_offsets.hpp"
#include "../../src/core/patch_transaction.hpp"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <iostream>
#include <map>

using namespace heimdall;

class Memory final : public IMemoryAccessor {
public:
    std::map<Address, std::byte> bytes;
    std::size_t writes = 0;
    std::size_t failWrite = 0;
    bool read(Address address, void* data, std::size_t size) const override {
        auto* out = static_cast<std::byte*>(data);
        for (std::size_t i = 0; i < size; ++i) {
            const auto it = bytes.find(address + i);
            if (it == bytes.end()) return false;
            out[i] = it->second;
        }
        return true;
    }
    bool write(Address address, const void* data, std::size_t size) override {
        ++writes;
        const bool partial = writes == failWrite;
        seed(address, data, partial ? size / 2 : size);
        return !partial;
    }
    void seed(Address address, const void* data, std::size_t size) {
        const auto* input = static_cast<const std::byte*>(data);
        for (std::size_t i = 0; i < size; ++i) bytes[address + i] = input[i];
    }
    template<class T> void seed(Address address, T value) { seed(address, &value, sizeof(value)); }
};

template<class F> void mustThrow(F&& action) {
    bool threw = false;
    try { action(); } catch (const std::runtime_error&) { threw = true; }
    assert(threw);
}

Memory baseline() {
    Memory m;
    const auto b = gowr::imageBase;
    m.seed<std::uint16_t>(b, 0x5a4d);
    m.seed<std::uint32_t>(b + 0x3c, 0x100);
    m.seed<std::uint32_t>(b + 0x100, 0x4550);
    m.seed<std::uint16_t>(b + 0x104, 0x8664);
    m.seed(b + 0x108, gowr::timestamp);
    m.seed<std::uint16_t>(b + 0x118, 0x20b);
    m.seed(b + 0x130, b);
    m.seed(b + 0x150, gowr::imageSize);
    for (const auto& a : gowr::anchors) m.seed(b + a.rva, a.bytes.data(), a.bytes.size());
    m.seed<Address>(b + gowr::player, 0);
    return m;
}

int main() {
    auto m = baseline();
    assert(VersionGuard::matchesImage(m, gowr::imageBase));
    assert(!VersionGuard::matchesImage(m, gowr::imageBase + 0x10000));
    assert(!VersionGuard::findHero(m, gowr::imageBase));
    for (const auto& a : gowr::anchors) {
        auto altered = m;
        altered.seed<std::uint8_t>(gowr::imageBase + a.rva, a.bytes[0] ^ 1);
        assert(!VersionGuard::matchesImage(altered, gowr::imageBase));
        assert(altered.writes == 0);
    }
    auto changed = m;
    changed.seed(gowr::imageBase + 0x108, gowr::timestamp + 1);
    assert(!VersionGuard::matchesImage(changed, gowr::imageBase));
    assert(changed.writes == 0);
    std::cout << "PASS image headers, six anchor mismatches, read-only rejection\n";

    const HeroState hero{0x10000,0x20000,0x30000,0x40000,0x50000};
    m.seed(gowr::imageBase + gowr::player, hero.gameObject);
    m.seed(hero.gameObject + 8, hero.creature);
    m.seed<Address>(hero.creature + gowr::moveSystem, 0x60000);
    m.seed<Address>(0x60000, hero.moveSystem);
    m.seed(hero.moveSystem + gowr::dcbData, hero.dcb);
    m.seed(hero.dcb + gowr::moveList, hero.moves);
    m.seed(hero.dcb + gowr::moveList + 8, gowr::moveCount);
    m.seed(hero.dcb + gowr::globalBranches + 8, gowr::globalBranchCount);
    Address next = 0x70000;
    for (const auto& a : gowr::knownMoves) {
        m.seed(hero.moves + a.index * 8, next);
        m.seed(next + 0x68, a.name);
        next += 0x100;
    }
    assert(VersionGuard::findHero(m, gowr::imageBase) == hero);
    assert(VersionGuard::matchesHero(m, hero));
    m.seed<std::uint64_t>(0x70000 + 0x68, 0);
    assert(!VersionGuard::matchesHero(m, hero));
    assert(m.writes == 0);
    std::cout << "PASS loaded hero pointer chain, count and move identity checks\n";

    Memory txMemory;
    txMemory.seed<std::uint32_t>(0x100, 0x12345678);
    txMemory.seed<std::uint32_t>(0x200, 0xabcdef01);
    const auto original = txMemory.bytes;
    PatchTransaction tx(txMemory);
    tx.stageValue<std::uint32_t>(0x100, 42);
    tx.stageValue<std::uint32_t>(0x100, 42); // Shared DCB branches are edited once.
    tx.stageValue<std::uint32_t>(0x200, 99);
    assert(tx.size() == 2);
    tx.commit();
    assert(tx.active() && load<std::uint32_t>(txMemory, 0x100) == 42);
    tx.rollback();
    tx.rollback();
    assert(!tx.active() && txMemory.bytes == original);
    txMemory.failWrite = txMemory.writes + 2;
    mustThrow([&] { tx.commit(); });
    assert(!tx.active() && txMemory.bytes == original);
    txMemory.failWrite = 0;
    tx.commit();
    txMemory.failWrite = txMemory.writes + 1;
    mustThrow([&] { tx.rollback(); });
    assert(tx.active());
    txMemory.failWrite = 0;
    tx.rollback();
    assert(txMemory.bytes == original);
    txMemory.seed<std::uint32_t>(0x200, 21);
    const auto writes = txMemory.writes;
    mustThrow([&] { tx.commit(); });
    assert(txMemory.writes == writes);
    std::cout << "PASS commit, deduplication, idempotent rollback, partial write restoration,\n"
                 "     failed restoration retains snapshot, stale preimage writes zero bytes\n";

    Memory preparedMemory;
    preparedMemory.seed<std::uint64_t>(0x300, 0);
    PatchTransaction plan(preparedMemory);
    plan.stageValue<std::uint64_t>(0x300, 0x12345678);
    const auto prepared = plan.snapshot().front();
    preparedMemory.seed<std::uint64_t>(0x300, 0xabcdef); // Game occupies the slot after prepare.
    PatchTransaction staged(preparedMemory);
    staged.stage(prepared); staged.stage(prepared);
    assert(staged.size() == 1 && staged.snapshot().front().original == prepared.original);
    assert(PatchTransaction::inspect(preparedMemory, staged.snapshot()) == PatchState::Conflict);
    mustThrow([&] { staged.commit(); });
    assert(!staged.active() && preparedMemory.writes == 0);
    assert(load<std::uint64_t>(preparedMemory, 0x300) == 0xabcdef);
    bool overlapRejected = false;
    auto overlapping = prepared; ++overlapping.address;
    try { staged.stage(overlapping); } catch (const std::logic_error&) { overlapRejected = true; }
    assert(overlapRejected);
    std::cout << "PASS prepared edits preserve authoritative original bytes and reject overlap/stolen slot with zero writes\n";
}
