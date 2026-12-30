#pragma once
#include "memory.hpp"
#include <windows.h>

namespace heimdall {

struct ProcessIdentity {
    std::uint32_t pid;
    std::uint64_t created;
    bool operator==(const ProcessIdentity&) const = default;
};

class ProcessMemory final : public IMemoryAccessor {
public:
    explicit ProcessMemory(DWORD pid);
    ~ProcessMemory() override;
    ProcessMemory(const ProcessMemory&) = delete;
    ProcessMemory& operator=(const ProcessMemory&) = delete;
    void enableWriting();
    bool read(Address address, void* data, std::size_t size) const override;
    bool write(Address address, const void* data, std::size_t size) override;
    [[nodiscard]] ProcessIdentity identity() const { return identity_; }
    [[nodiscard]] bool alive() const;
    [[nodiscard]] HANDLE handle() const { return handle_; }
    Address allocate(std::size_t size);
private:
    HANDLE handle_;
    ProcessIdentity identity_;
    bool writable_ = false;
};

} // namespace heimdall
