#pragma once

#include <cstdint>
#include <string>

namespace heimdall {

enum class ConnectionState : std::uint8_t {
    WaitingForGame,
    PrivilegeDenied,
    VersionMismatch,
    WaitingForHero,
    AttachedStandby,
    Armed,
};

enum class ParryMode : std::uint8_t {
    AutoPerfectParry,
    AlwaysPerfectOnBlock,
};

struct UserConfig {
    ParryMode mode = ParryMode::AutoPerfectParry;
    bool omniDirectional = true;
    bool soundFeedback = true;
    std::uint32_t hotkeyVk = 0x78; // VK_F9
    std::uint32_t hotkeyMods = 0;
};

struct UiStateSnapshot {
    bool operator==(const UiStateSnapshot&) const = default;
    ConnectionState conn = ConnectionState::WaitingForGame;
    ParryMode mode = ParryMode::AutoPerfectParry;
    bool enabled = false;
    bool pendingEnable = false;
    bool omniDirectional = true;
    bool soundFeedback = true;
    std::uint32_t processId = 0;
    std::uint32_t hotkeyVk = 0x78;
    std::uint32_t hotkeyMods = 0;
    std::wstring statusHeadline;
    std::wstring detailLine;
    bool hasBackupSnapshot = false;
};

} // namespace heimdall
