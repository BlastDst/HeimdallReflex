#include "process_memory.hpp"
#include "win32_error.hpp"

namespace heimdall {
namespace {
std::uint64_t creationTime(HANDLE handle) {
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(handle, &created, &exited, &kernel, &user)) throw win32Error("GetProcessTimes");
    return (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}
}

ProcessMemory::ProcessMemory(DWORD pid)
    : handle_(OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid)),
      identity_{pid, 0} {
    if (!handle_) throw win32Error("OpenProcess(read)");
    // Close the owned handle if the constructor cannot complete.
    try { identity_.created = creationTime(handle_); }
    catch (...) { CloseHandle(handle_); throw; }
}

ProcessMemory::~ProcessMemory() { CloseHandle(handle_); }

void ProcessMemory::enableWriting() {
    if (writable_) return;
    const auto writable = OpenProcess(PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION |
        PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_INFORMATION | PROCESS_SUSPEND_RESUME | SYNCHRONIZE,
        FALSE, identity_.pid);
    if (!writable) throw win32Error("OpenProcess(write)");
    std::uint64_t created;
    try { created = creationTime(writable); }
    catch (...) { CloseHandle(writable); throw; }
    if (created != identity_.created) {
        CloseHandle(writable);
        throw std::runtime_error("Process restarted before acquiring write access");
    }
    CloseHandle(handle_);
    handle_ = writable;
    writable_ = true;
}

bool ProcessMemory::alive() const { return WaitForSingleObject(handle_, 0) == WAIT_TIMEOUT; }

Address ProcessMemory::allocate(std::size_t size) {
    if (!writable_) throw std::logic_error("Write access has not been acquired");
    const auto address = VirtualAllocEx(handle_, nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!address) throw win32Error("VirtualAllocEx");
    return reinterpret_cast<Address>(address);
}

bool ProcessMemory::read(Address address, void* data, std::size_t size) const {
    SIZE_T copied;
    return ReadProcessMemory(handle_, reinterpret_cast<const void*>(address), data, size, &copied) && copied == size;
}

bool ProcessMemory::write(Address address, const void* data, std::size_t size) {
    if (!writable_) throw std::logic_error("Write access has not been acquired");
    SIZE_T copied;
    return WriteProcessMemory(handle_, reinterpret_cast<void*>(address), data, size, &copied) && copied == size;
}

} // namespace heimdall
