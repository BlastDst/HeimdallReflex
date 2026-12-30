#pragma once

#include "memory.hpp"
#include <optional>

namespace heimdall {

struct HeroState {
    Address gameObject;
    Address creature;
    Address moveSystem;
    Address dcb;
    Address moves;
    bool operator==(const HeroState&) const = default;
};

class VersionGuard {
public:
    static bool matchesImage(const IMemoryAccessor& memory, Address base);
    static std::optional<HeroState> findHero(const IMemoryAccessor& memory, Address base);
    static bool matchesHero(const IMemoryAccessor& memory, const HeroState& hero);
};

} // namespace heimdall
