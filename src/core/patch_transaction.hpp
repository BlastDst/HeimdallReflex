#pragma once

#include "memory.hpp"

namespace heimdall {

// The caller must stop game execution across commit/rollback. A sequence of
// WriteProcessMemory calls is not an atomic publication protocol.
class PatchTransaction {
public:
    explicit PatchTransaction(IMemoryAccessor& memory) : memory_(memory) {}
    PatchTransaction(const PatchTransaction&) = delete;
    PatchTransaction& operator=(const PatchTransaction&) = delete;

    void stage(Address address, std::span<const std::byte> replacement);
    template<class T> void stageValue(Address address, const T& replacement) {
        stage(address, std::as_bytes(std::span(&replacement, 1)));
    }
    void commit();
    void rollback();
    [[nodiscard]] bool active() const { return applied_ != 0; }
    [[nodiscard]] std::size_t size() const { return edits_.size(); }

private:
    struct Edit { Address address; std::vector<std::byte> original, replacement; };
    IMemoryAccessor& memory_;
    std::vector<Edit> edits_;
    std::size_t applied_ = 0;
};

} // namespace heimdall
