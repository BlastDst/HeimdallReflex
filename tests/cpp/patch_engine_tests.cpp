#include "../../src/core/patch_engine.hpp"
#include "../../src/core/gowr_offsets.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <fstream>
#include <iostream>

using namespace heimdall;

namespace {
class FixtureMemory : public IMemoryAccessor {
public:
    static constexpr Address dcbBase = 0x50000000, creatureBase = 0x20002000, arenaBase = 0x60000000;
    std::vector<std::byte> dcb, arena;
    std::array<std::byte, 0x1200> creature{};
    std::array<std::byte, 512> table{};
    bool read(Address address, void* out, std::size_t size) const override {
        for (const auto& region : {std::pair{dcbBase, std::span<const std::byte>(dcb)},
             {creatureBase, creature}, {arenaBase, arena}, {gowr::imageBase + gowr::globalBlockSlots, table}}) {
            if (address >= region.first && address - region.first <= region.second.size() &&
                size <= region.second.size() - (address - region.first)) {
                std::memcpy(out, region.second.data() + address - region.first, size); return true;
            }
        }
        return false;
    }
    bool write(Address address, const void* in, std::size_t size) override {
        for (auto region : {std::pair{dcbBase, std::span<std::byte>(dcb)},
             {creatureBase, creature}, {arenaBase, arena}, {gowr::imageBase + gowr::globalBlockSlots, table}}) {
            if (address >= region.first && address - region.first <= region.second.size() &&
                size <= region.second.size() - (address - region.first)) {
                std::memcpy(region.second.data() + address - region.first, in, size); return true;
            }
        }
        return false;
    }
};
template<class T> void output(std::ofstream& stream, T value) {
    stream.write(reinterpret_cast<const char*>(&value), sizeof(value));
}
}

int main(int argc, char** argv) {
    try {
        FixtureMemory memory;
        if (argc == 1) {
            bool rejected = false;
            try { PatchEngine::prepare(memory, gowr::imageBase, {}, ParryMode::AutoPerfectParry, true, FixtureMemory::arenaBase); }
            catch (const std::runtime_error&) { rejected = true; }
            assert(rejected);
            std::cout << "PASS missing DCB rejected before writes; native DCB cases run in run-offline.ps1\n";
            return 0;
        }
        assert(argc == 5);
        std::ifstream input(argv[1], std::ios::binary | std::ios::ate);
        assert(input);
        memory.dcb.resize(static_cast<std::size_t>(input.tellg()));
        input.seekg(0); input.read(reinterpret_cast<char*>(memory.dcb.data()), memory.dcb.size());
        const auto set = [&](Address address, auto value) { assert(memory.write(address, &value, sizeof(value))); };
        constexpr auto handleObject = FixtureMemory::creatureBase + 0x1000;
        set(FixtureMemory::creatureBase + 8, handleObject);
        set(handleObject + 0x1e8, std::uint32_t(1u << 25));
        set(handleObject + 0x1dc, std::uint16_t(0x1234));
        set(handleObject + 0x1de, std::uint16_t(7));
        HeroState hero{0, FixtureMemory::creatureBase, 0, FixtureMemory::dcbBase + 0x570,
                       load<Address>(memory, FixtureMemory::dcbBase + 0x760)};
        const auto originalDcb = memory.dcb;
        const auto plan = PatchEngine::prepare(memory, gowr::imageBase, hero,
            static_cast<ParryMode>(std::stoi(argv[3])), std::stoi(argv[4]) != 0, FixtureMemory::arenaBase);
        assert(memory.dcb == originalDcb);
        memory.arena = plan.data;
        PatchTransaction transaction(memory);
        for (const auto& edit : plan.edits) transaction.stage(edit.address, edit.replacement);
        transaction.commit();
        assert(PatchTransaction::inspect(memory, plan.edits) == PatchState::Applied);
        transaction.rollback(); transaction.rollback();
        assert(memory.dcb == originalDcb);
        assert(memory.arena == plan.data);
        assert(std::ranges::all_of(memory.table, [](auto byte) { return byte == std::byte(0); }));
        std::ofstream result(argv[2], std::ios::binary | std::ios::trunc);
        output(result, static_cast<std::uint32_t>(plan.data.size()));
        result.write(reinterpret_cast<const char*>(plan.data.data()), plan.data.size());
        output(result, static_cast<std::uint32_t>(plan.edits.size()));
        for (const auto& edit : plan.edits) {
            output(result, edit.address); output(result, static_cast<std::uint32_t>(edit.original.size()));
            result.write(reinterpret_cast<const char*>(edit.original.data()), edit.original.size());
            result.write(reinterpret_cast<const char*>(edit.replacement.data()), edit.replacement.size());
        }
        if (!result) throw std::runtime_error("Write fixture plan failed");
        std::cout << "PASS production PatchEngine: mode " << argv[3] << ", omni " << argv[4]
                  << ", " << plan.edits.size() << " edits, " << plan.data.size()
                  << " remote bytes, rollback diff = 0\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
