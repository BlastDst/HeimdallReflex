#include "process_freeze.hpp"
#include "win32_error.hpp"
#include <stdexcept>
#include <string>
#include <utility>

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
    resume_ = reinterpret_cast<Resume>(GetProcAddress(ntdll, "NtResumeProcess"));
    if (!suspend || !resume_) throw std::runtime_error("ntdll does not export NtSuspendProcess/NtResumeProcess");
    const auto status = suspend(process);
    if (status < 0) throw std::runtime_error("NtSuspendProcess: " + std::to_string(status));
    suspendedProcess_ = process;
}

ProcessFreeze::~ProcessFreeze() noexcept {
    if (state_) CloseHandle(state_);
    if (suspendedProcess_) resume_(suspendedProcess_);
}

void ProcessFreeze::release() {
    if (state_) {
        if (!CloseHandle(std::exchange(state_, nullptr))) throw win32Error("Close process state object");
    }
    if (suspendedProcess_) {
        const auto status = resume_(suspendedProcess_);
        if (status < 0) throw std::runtime_error("NtResumeProcess: " + std::to_string(status));
        suspendedProcess_ = nullptr;
    }
}

} // namespace heimdall
