#include "process_freeze.hpp"
#include <stdexcept>
#include <string>

namespace heimdall {

ProcessFreeze::ProcessFreeze(HANDLE process) {
    using Create = LONG (NTAPI*)(HANDLE*, ACCESS_MASK, void*, HANDLE, ULONG);
    using Change = LONG (NTAPI*)(HANDLE, HANDLE, ULONG, void*, SIZE_T, ULONG);
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto create = reinterpret_cast<Create>(GetProcAddress(ntdll, "NtCreateProcessStateChange"));
    const auto change = reinterpret_cast<Change>(GetProcAddress(ntdll, "NtChangeProcessState"));
    if (!create || !change) throw std::runtime_error("Process state objects require Windows 11");
    auto status = create(&state_, 1, nullptr, process, 0);
    if (status < 0) throw std::runtime_error("NtCreateProcessStateChange: " + std::to_string(status));
    status = change(state_, process, 0, nullptr, 0, 0);
    if (status < 0) {
        CloseHandle(state_);
        state_ = nullptr;
        throw std::runtime_error("NtChangeProcessState: " + std::to_string(status));
    }
}

ProcessFreeze::~ProcessFreeze() { CloseHandle(state_); }

} // namespace heimdall
