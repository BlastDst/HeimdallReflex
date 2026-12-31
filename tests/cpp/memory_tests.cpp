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

Memory baseline(Address b = gowr::imageBase) {
    Memory m;
    m.seed<std::uint16_t>(b, 0x5a4d);
    m.seed<std::uint32_t>(b + 0x3c, 0x100);
    m.seed<std::uint32_t>(b + 0x100, 0x4550);
    m.seed<std::uint16_t>(b + 0x104, 0x8664);
    m.seed(b + 0x108, gowr::timestamp);
    m.seed<std::uint16_t>(b + 0x118, 0x20b);
    m.seed(b + 0x130, gowr::imageBase);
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

    constexpr Address relocated = 0x00007ff7a3210000;
    auto aslr = baseline(relocated);
    const auto image = VersionGuard::inspectImage(aslr, relocated);
    assert(image.matched && image.base == relocated && image.optionalImageBase == gowr::imageBase &&
           image.timestamp == gowr::timestamp && image.imageSize == gowr::imageSize);
    assert(VersionGuard::matchesImage(aslr, relocated));
    aslr.seed(relocated + 0x130, relocated);
    assert(VersionGuard::matchesImage(aslr, relocated));
    assert(!VersionGuard::inspectImage(aslr, 0).matched);
    assert(std::string(VersionGuard::inspectImage(aslr, relocated + 1).reason) == "base_alignment");
    const auto rejectsImage = [&](Address field, auto value, const char* reason) {
        auto altered = baseline(relocated); altered.seed(field, value);
        const auto result = VersionGuard::inspectImage(altered, relocated);
        assert(!result.matched && !result.readFailed && std::string(result.reason) == reason);
        assert(!VersionGuard::matchesImage(altered, relocated) && altered.writes == 0);
    };
    rejectsImage(relocated, std::uint16_t{0}, "dos_signature");
    rejectsImage(relocated + 0x3c, std::uint32_t{0}, "pe_offset");
    rejectsImage(relocated + 0x100, std::uint32_t{0}, "pe_signature");
    rejectsImage(relocated + 0x104, std::uint16_t{0x14c}, "machine");
    rejectsImage(relocated + 0x108, gowr::timestamp + 1, "timestamp");
    rejectsImage(relocated + 0x118, std::uint16_t{0x10b}, "optional_magic");
    rejectsImage(relocated + 0x130, Address{0x180000000}, "optional_image_base");
    rejectsImage(relocated + 0x150, gowr::imageSize + 1, "image_size");
    for (std::size_t i = 0; i < gowr::anchors.size(); ++i) {
        const auto& anchor = gowr::anchors[i];
        for (std::size_t byte = 0; byte < anchor.bytes.size(); ++byte) {
            auto altered = baseline(relocated);
            altered.seed<std::uint8_t>(relocated + anchor.rva + byte, anchor.bytes[byte] ^ 1);
            const auto rejected = VersionGuard::inspectImage(altered, relocated);
            assert(!rejected.matched && !rejected.readFailed && rejected.failedAnchorIndex == static_cast<int>(i));
            assert(!VersionGuard::matchesImage(altered, relocated) && altered.writes == 0);
        }
        auto altered = baseline(relocated);
        altered.bytes.erase(relocated + anchor.rva);
        const auto unreadable = VersionGuard::inspectImage(altered, relocated);
        assert(!unreadable.matched && unreadable.readFailed && unreadable.failedAnchorIndex == static_cast<int>(i));
        assert(!VersionGuard::matchesImage(altered, relocated) && altered.writes == 0);
    }
    for (const auto field : {relocated, relocated + 0x3c, relocated + 0x100, relocated + 0x150}) {
        auto unreadable = baseline(relocated); unreadable.bytes.erase(field);
        assert(VersionGuard::inspectImage(unreadable, relocated).readFailed);
        assert(!VersionGuard::matchesImage(unreadable, relocated) && unreadable.writes == 0);
    }
    std::cout << "PASS ASLR preferred/runtime optional base, strict PE/anchor diagnostics, unreadable memory returns failure\n";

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
    const auto inspectedHero = VersionGuard::inspectHero(m, hero);
    assert(inspectedHero.matched && inspectedHero.dcb == hero.dcb && inspectedHero.moveCount == gowr::moveCount);
    auto otherHero = m; otherHero.seed<std::uint32_t>(hero.dcb + gowr::moveList + 8, 2100);
    const auto other = VersionGuard::inspectHero(otherHero, hero);
    assert(!other.matched && !other.readFailed && other.moveCount == 2100 &&
           other.globalBranchCount == gowr::globalBranchCount && std::string(other.reason) == "move_count");
    for (const auto field : {hero.dcb + gowr::moveList + 8, hero.moves + gowr::knownMoves[0].index * 8,
                            Address{0x70000 + 0x68}}) {
        auto unreadable = m; unreadable.bytes.erase(field);
        assert(VersionGuard::inspectHero(unreadable, hero).readFailed && !VersionGuard::matchesHero(unreadable, hero));
    }
    for (const auto field : {gowr::imageBase + gowr::player, hero.gameObject + gowr::creature,
                            hero.creature + gowr::moveSystem, Address{0x60000},
                            hero.moveSystem + gowr::dcbData, hero.dcb + gowr::moveList}) {
        auto unloaded = m; unloaded.bytes.erase(field);
        bool readFailed = false;
        assert(!VersionGuard::findHero(unloaded, gowr::imageBase, &readFailed) && readFailed);
        unloaded.seed<Address>(field, 0);
        assert(!VersionGuard::findHero(unloaded, gowr::imageBase, &readFailed) && !readFailed);
    }
    for (int failure = 0; failure < 3; ++failure) {
        auto altered = m;
        const auto field = hero.moves + gowr::knownMoves[1].index * 8;
        if (failure == 0) altered.seed<Address>(field, 0);
        else if (failure == 1) altered.bytes.erase(field);
        else altered.seed<std::uint64_t>(0x70100 + 0x68, 0x12345678);
        const auto result = VersionGuard::inspectHero(altered, hero);
        assert(!result.matched && result.failedMoveIndex == 1042 && result.readFailed == (failure == 1));
        assert(result.actualMoveName == (failure == 2 ? 0x12345678u : 0u));
    }
    std::cout << "PASS all 96 anchor bytes checked; hero lookup distinguishes unreadable/null at every link;\n"
                 "     second known move never inherits the first move's diagnostic name\n";
    m.seed<std::uint64_t>(0x70000 + 0x68, 0);
    assert(!VersionGuard::matchesHero(m, hero));
    const auto badMove = VersionGuard::inspectHero(m, hero);
    assert(badMove.failedMoveIndex == gowr::knownMoves[0].index && badMove.actualMoveName == 0);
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
    const auto reverseMixed = (before[0] & 0xffffu) | (after[0] & 0xffff0000u);
    checkRecovery({reverseMixed, before[1], before[2]}, PatchState::Partial, 1);
    checkRecovery({(after[0] & 0x00ff00ffu) | (before[0] & 0xff00ff00u), before[1], before[2]},
                  PatchState::Conflict, 0);
    {
        Memory memory; memory.seed<std::uint64_t>(0x800, 0);
        PatchTransaction plan(memory); plan.stageValue<std::uint64_t>(0x800, 0x1c2469);
        const auto span = plan.snapshot(); const std::vector<PatchEdit> edits(span.begin(), span.end());
        memory.seed<std::uint64_t>(0x800, 0x1c0069);
        assert(PatchTransaction::inspectPrefix(memory, edits).state == PatchState::Conflict);
        mustThrow([&] { PatchTransaction recovered(memory, edits); });
        assert(memory.writes == 0 && load<std::uint64_t>(memory, 0x800) == 0x1c0069);
    }
    std::cout << "PASS recovery rejects last-only, gaps, multiple mixed fields and alien bytes without writes;\n"
                 "     valid complete/mixed prefixes restore only touched fields in reverse order\n";
}
