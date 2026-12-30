#pragma once
#include "patch_transaction.hpp"
#include "types.hpp"
#include "version_guard.hpp"

namespace heimdall {

struct PreparedPatch {
    Address arena;
    std::vector<std::byte> data;
    std::vector<PatchEdit> edits;
    std::optional<std::uint64_t> playerHandle;
};

class PatchEngine {
public:
    static constexpr std::size_t arenaSize = 65536;
    static PreparedPatch prepare(IMemoryAccessor& memory, Address imageBase,
        const HeroState& hero, ParryMode mode, bool omni, Address arena);
    static bool matchesContext(const IMemoryAccessor& memory, Address imageBase,
        const HeroState& hero, const PreparedPatch& plan);
};

} // namespace heimdall
