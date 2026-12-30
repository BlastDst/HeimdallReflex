#pragma once
#include <windows.h>

namespace heimdall {

// Prefers the Windows 11 process state object (closing its last handle undoes
// the freeze even if the owner is killed) and falls back to NtSuspendProcess /
// NtResumeProcess on Windows 10. On Windows 10, killing the owner without
// running destructors leaves the target suspended until resumed externally.
class ProcessFreeze {
public:
    explicit ProcessFreeze(HANDLE process);
    ~ProcessFreeze() noexcept;
    void release();
    ProcessFreeze(const ProcessFreeze&) = delete;
    ProcessFreeze& operator=(const ProcessFreeze&) = delete;
    [[nodiscard]] bool usesStateObject() const { return state_ != nullptr; }
private:
    using Resume = LONG (NTAPI*)(HANDLE);
    Resume resume_ = nullptr;
    HANDLE state_ = nullptr;
    HANDLE suspendedProcess_ = nullptr;
};

} // namespace heimdall
