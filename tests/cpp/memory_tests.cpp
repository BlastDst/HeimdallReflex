#include "../../src/core/version_guard.hpp"
#include "../../src/core/gowr_offsets.hpp"
#include "../../src/core/patch_transaction.hpp"
#include <algorithm>
#include <array>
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
    std::vector<Address> writeAddresses;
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
        writeAddresses.push_back(address);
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

    constexpr std::array<Address, 3> fields{0x400, 0x500, 0x600};
    constexpr std::array<std::uint32_t, 3> before{0x11223344, 0x55667788, 0x99aabbcc};
    constexpr std::array<std::uint32_t, 3> after{0xa1b2c3d4, 0xe5f60718, 0x293a4b5c};
    const auto mixed = [&](std::size_t index) { return (before[index] & 0xffff0000u) | (after[index] & 0xffffu); };
    const auto checkRecovery = [&](std::array<std::uint32_t, 3> current, PatchState expected, std::size_t touched) {
        Memory memory;
        PatchTransaction prepared(memory);
        for (std::size_t i = 0; i < fields.size(); ++i) {
            memory.seed(fields[i], before[i]);
            prepared.stageValue(fields[i], after[i]);
        }
        const auto span = prepared.snapshot();
        const std::vector<PatchEdit> edits(span.begin(), span.end());
        const auto originals = memory.bytes;
        for (std::size_t i = 0; i < fields.size(); ++i) memory.seed(fields[i], current[i]);
        const auto snapshot = memory.bytes;
        assert(PatchTransaction::inspect(memory, edits) == expected && memory.writes == 0);
        if (expected == PatchState::Conflict) {
            mustThrow([&] { PatchTransaction recovered(memory, edits); });
            assert(memory.bytes == snapshot && memory.writes == 0);
        } else {
            PatchTransaction recovered(memory, edits);
            recovered.rollback();
            recovered.rollback();
            assert(!recovered.active() && memory.bytes == originals && memory.writes == touched);
            for (std::size_t i = 0; i < touched; ++i)
                assert(memory.writeAddresses[i] == fields[touched - i - 1]);
        }
    };
    checkRecovery(before, PatchState::Original, 0);
    checkRecovery(after, PatchState::Applied, 3);
    checkRecovery({before[0], before[1], after[2]}, PatchState::Conflict, 0);
    checkRecovery({before[0], after[1], before[2]}, PatchState::Conflict, 0);
    checkRecovery({after[0], before[1], after[2]}, PatchState::Conflict, 0);
    checkRecovery({mixed(0), mixed(1), before[2]}, PatchState::Conflict, 0);
    checkRecovery({after[0], mixed(1), after[2]}, PatchState::Conflict, 0);
    checkRecovery({0, before[1], before[2]}, PatchState::Conflict, 0);
    checkRecovery({after[0], before[1], before[2]}, PatchState::Partial, 1);
    checkRecovery({after[0], after[1], before[2]}, PatchState::Partial, 2);
    checkRecovery({mixed(0), before[1], before[2]}, PatchState::Partial, 1);
    checkRecovery({after[0], mixed(1), before[2]}, PatchState::Partial, 2);
    checkRecovery({after[0], after[1], mixed(2)}, PatchState::Partial, 3);
    std::cout << "PASS recovery rejects last-only, gaps, multiple mixed fields and alien bytes without writes;\n"
                 "     valid complete/mixed prefixes restore only touched fields in reverse order\n";
}
