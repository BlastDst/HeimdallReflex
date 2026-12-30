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
    if (create && change) {
        auto status = create(&state_, 1, nullptr, process, 0);
        if (status < 0) throw std::runtime_error("NtCreateProcessStateChange: " + std::to_string(status));
        status = change(state_, process, 0, nullptr, 0, 0);
        if (status < 0) {
            CloseHandle(state_);
            state_ = nullptr;
            throw std::runtime_error("NtChangeProcessState: " + std::to_string(status));
        }
        return;
    }
    using Suspend = LONG (NTAPI*)(HANDLE);
    const auto suspend = reinterpret_cast<Suspend>(GetProcAddress(ntdll, "NtSuspendProcess"));
    if (!suspend) throw std::runtime_error("ntdll does not export NtSuspendProcess");
    const auto status = suspend(process);
    if (status < 0) throw std::runtime_error("NtSuspendProcess: " + std::to_string(status));
    suspendedProcess_ = process;
}

ProcessFreeze::~ProcessFreeze() noexcept {
    if (state_) {
        CloseHandle(state_);
        return;
    }
    if (suspendedProcess_) {
        using Resume = LONG (NTAPI*)(HANDLE);
        const auto resume = reinterpret_cast<Resume>(
            GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtResumeProcess"));
        if (resume) resume(suspendedProcess_);
    }
}

} // namespace heimdall
