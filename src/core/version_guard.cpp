#include "version_guard.hpp"
#include "gowr_offsets.hpp"

namespace heimdall {

bool VersionGuard::matchesImage(const IMemoryAccessor& memory, Address base) {
    if (base != gowr::imageBase || load<std::uint16_t>(memory, base) != 0x5a4d) return false;
    const auto offset = load<std::uint32_t>(memory, base + 0x3c);
    if (offset < 0x40 || offset > 0x1000) return false;
    const auto pe = base + offset;
    if (load<std::uint32_t>(memory, pe) != 0x4550 ||
        load<std::uint16_t>(memory, pe + 4) != 0x8664 ||
        load<std::uint32_t>(memory, pe + 8) != gowr::timestamp ||
        load<std::uint16_t>(memory, pe + 24) != 0x20b ||
        load<Address>(memory, pe + 24 + 24) != base ||
        load<std::uint32_t>(memory, pe + 24 + 56) != gowr::imageSize) return false;
    for (const auto& anchor : gowr::anchors) {
        std::array<std::uint8_t, 16> bytes;
        if (!memory.read(base + anchor.rva, bytes.data(), bytes.size()))
            throw memoryError("Anchor read failed", base + anchor.rva);
        if (bytes != anchor.bytes) return false;
    }
    return true;
}

std::optional<HeroState> VersionGuard::findHero(const IMemoryAccessor& memory, Address base) {
    HeroState hero{};
    hero.gameObject = load<Address>(memory, base + gowr::player);
    if (!hero.gameObject) return std::nullopt;
    hero.creature = load<Address>(memory, hero.gameObject + gowr::creature);
    if (!hero.creature) return std::nullopt;
    const auto system = load<Address>(memory, hero.creature + gowr::moveSystem);
    if (!system) return std::nullopt;
    hero.moveSystem = load<Address>(memory, system);
    if (!hero.moveSystem) return std::nullopt;
    hero.dcb = load<Address>(memory, hero.moveSystem + gowr::dcbData);
    if (!hero.dcb) return std::nullopt;
    hero.moves = load<Address>(memory, hero.dcb + gowr::moveList);
    if (!hero.moves) return std::nullopt;
    return hero;
}

bool VersionGuard::matchesHero(const IMemoryAccessor& memory, const HeroState& hero) {
    if (load<std::uint32_t>(memory, hero.dcb + gowr::moveList + 8) != gowr::moveCount ||
        load<std::uint32_t>(memory, hero.dcb + gowr::globalBranches + 8) != gowr::globalBranchCount)
        return false;
    for (const auto& known : gowr::knownMoves) {
        const auto move = load<Address>(memory, hero.moves + known.index * 8);
        if (!move || load<std::uint64_t>(memory, move + 0x68) != known.name) return false;
    }
    return true;
}

} // namespace heimdall
