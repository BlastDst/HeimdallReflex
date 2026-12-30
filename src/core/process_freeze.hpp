#pragma once
#include <windows.h>

namespace heimdall {

// Windows 11 process state object. Closing its last handle undoes the freeze,
// including when the owning tool is terminated without running destructors.
class ProcessFreeze {
public:
    explicit ProcessFreeze(HANDLE process);
    ~ProcessFreeze();
    ProcessFreeze(const ProcessFreeze&) = delete;
    ProcessFreeze& operator=(const ProcessFreeze&) = delete;
private:
    HANDLE state_ = nullptr;
};

} // namespace heimdall
