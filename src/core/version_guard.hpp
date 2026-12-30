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

struct ImageInspection {
    Address base = 0;
    std::uint32_t timestamp = 0;
    std::uint32_t imageSize = 0;
    Address optionalImageBase = 0;
    int failedAnchorIndex = -1;
    const char* reason = "ok";
    bool matched = false;
    bool readFailed = false;
    bool headersRead = false;
};

struct HeroInspection {
    Address dcb = 0;
    std::uint32_t moveCount = 0;
    std::uint32_t globalBranchCount = 0;
    int failedMoveIndex = -1;
    std::uint64_t actualMoveName = 0;
    const char* reason = "ok";
    bool matched = false;
    bool readFailed = false;
};

class VersionGuard {
public:
    static ImageInspection inspectImage(const IMemoryAccessor& memory, Address base);
    static HeroInspection inspectHero(const IMemoryAccessor& memory, const HeroState& hero);
    static bool matchesImage(const IMemoryAccessor& memory, Address base);
    static std::optional<HeroState> findHero(const IMemoryAccessor& memory, Address base, bool* readFailed = nullptr);
    static bool matchesHero(const IMemoryAccessor& memory, const HeroState& hero);
};

} // namespace heimdall
