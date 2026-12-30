#include "version_guard.hpp"
#include "gowr_offsets.hpp"

namespace heimdall {
namespace {
template<class T> bool readValue(const IMemoryAccessor& memory, Address address, T& value) {
    return memory.read(address, &value, sizeof(value));
}
}

ImageInspection VersionGuard::inspectImage(const IMemoryAccessor& memory, Address base) {
    ImageInspection result; result.base = base;
    const auto fail = [&](const char* reason, bool readFailed = false) {
        result.reason = reason; result.readFailed = readFailed; return result;
    };
    if (!base || (base & 0xffff)) return fail("base_alignment");
    std::uint16_t dos = 0;
    std::uint32_t offset = 0;
    if (!readValue(memory, base, dos) || !readValue(memory, base + 0x3c, offset))
        return fail("read_headers", true);
    if (dos != 0x5a4d) return fail("dos_signature");
    if (offset < 0x40 || offset > 0x1000) return fail("pe_offset");
    const auto pe = base + offset;
    std::uint32_t signature = 0;
    std::uint16_t machine = 0, magic = 0;
    if (!readValue(memory, pe, signature) || !readValue(memory, pe + 4, machine) ||
        !readValue(memory, pe + 8, result.timestamp) || !readValue(memory, pe + 24, magic) ||
        !readValue(memory, pe + 48, result.optionalImageBase) ||
        !readValue(memory, pe + 80, result.imageSize)) return fail("read_headers", true);
    result.headersRead = true;
    if (signature != 0x4550) return fail("pe_signature");
    if (machine != 0x8664) return fail("machine");
    if (result.timestamp != gowr::timestamp) return fail("timestamp");
    if (magic != 0x20b) return fail("optional_magic");
    if (result.optionalImageBase != gowr::imageBase && result.optionalImageBase != base)
        return fail("optional_image_base");
    if (result.imageSize != gowr::imageSize) return fail("image_size");
    for (std::size_t i = 0; i < gowr::anchors.size(); ++i) {
        const auto& anchor = gowr::anchors[i];
        std::array<std::uint8_t, 16> bytes;
        if (!memory.read(base + anchor.rva, bytes.data(), bytes.size())) {
            result.failedAnchorIndex = static_cast<int>(i); return fail("read_anchor", true);
        }
        if (bytes != anchor.bytes) {
            result.failedAnchorIndex = static_cast<int>(i); return fail("anchor");
        }
    }
    result.matched = true;
    return result;
}

bool VersionGuard::matchesImage(const IMemoryAccessor& memory, Address base) {
    return inspectImage(memory, base).matched;
}

std::optional<HeroState> VersionGuard::findHero(const IMemoryAccessor& memory, Address base, bool* readFailed) {
    if (readFailed) *readFailed = false;
    const auto pointer = [&](Address address, Address& value) {
        if (!readValue(memory, address, value)) {
            if (readFailed) *readFailed = true;
            return false;
        }
        return value != 0;
    };
    HeroState hero{};
    Address system = 0;
    if (!pointer(base + gowr::player, hero.gameObject) ||
        !pointer(hero.gameObject + gowr::creature, hero.creature) ||
        !pointer(hero.creature + gowr::moveSystem, system) ||
        !pointer(system, hero.moveSystem) ||
        !pointer(hero.moveSystem + gowr::dcbData, hero.dcb) ||
        !pointer(hero.dcb + gowr::moveList, hero.moves)) return std::nullopt;
    return hero;
}

HeroInspection VersionGuard::inspectHero(const IMemoryAccessor& memory, const HeroState& hero) {
    HeroInspection result; result.dcb = hero.dcb;
    const auto fail = [&](const char* reason, bool readFailed = false) {
        result.reason = reason; result.readFailed = readFailed; return result;
    };
    if (!readValue(memory, hero.dcb + gowr::moveList + 8, result.moveCount) ||
        !readValue(memory, hero.dcb + gowr::globalBranches + 8, result.globalBranchCount))
        return fail("read_counts", true);
    if (result.moveCount != gowr::moveCount) return fail("move_count");
    if (result.globalBranchCount != gowr::globalBranchCount) return fail("global_branch_count");
    for (const auto& known : gowr::knownMoves) {
        Address move = 0;
        std::uint64_t name = 0;
        result.failedMoveIndex = known.index;
        if (!readValue(memory, hero.moves + known.index * 8, move)) return fail("read_move", true);
        if (!move) return fail("move_pointer");
        if (!readValue(memory, move + 0x68, name)) return fail("read_move_name", true);
        if (name != known.name) { result.actualMoveName = name; return fail("move_name"); }
    }
    result.failedMoveIndex = -1;
    result.actualMoveName = 0;
    result.matched = true;
    return result;
}

bool VersionGuard::matchesHero(const IMemoryAccessor& memory, const HeroState& hero) {
    return inspectHero(memory, hero).matched;
}

} // namespace heimdall
