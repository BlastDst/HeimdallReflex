#pragma once

#include "memory.hpp"

namespace heimdall {

struct PatchEdit {
    Address address;
    std::vector<std::byte> original;
    std::vector<std::byte> replacement;
};

enum class PatchState { Original, Applied, Partial, Conflict };
struct PatchInspection {
    PatchState state;
    std::size_t touched;
};

// The caller must stop game execution across commit/rollback. A sequence of
// WriteProcessMemory calls is not an atomic publication protocol.
class PatchTransaction {
public:
    explicit PatchTransaction(IMemoryAccessor& memory) : memory_(memory) {}
    PatchTransaction(IMemoryAccessor& memory, std::vector<PatchEdit> saved);
    // Adopt the prefix already checked while the target is frozen; do not reread.
    PatchTransaction(IMemoryAccessor& memory, std::vector<PatchEdit> saved, std::size_t applied)
        : memory_(memory), edits_(std::move(saved)), applied_(applied) {}
    PatchTransaction(const PatchTransaction&) = delete;
    PatchTransaction& operator=(const PatchTransaction&) = delete;

    void stage(Address address, std::span<const std::byte> replacement);
    void stage(PatchEdit prepared);
    template<class T> void stageValue(Address address, const T& replacement) {
        stage(address, std::as_bytes(std::span(&replacement, 1)));
    }
    void commit();
    void rollback();
    [[nodiscard]] bool active() const { return applied_ != 0; }
    [[nodiscard]] std::size_t applied() const { return applied_; }
    [[nodiscard]] std::size_t size() const { return edits_.size(); }
    [[nodiscard]] std::span<const PatchEdit> snapshot() const { return edits_; }
    static PatchState inspect(const IMemoryAccessor& memory, std::span<const PatchEdit> edits);
    static PatchInspection inspectPrefix(const IMemoryAccessor& memory, std::span<const PatchEdit> edits);

private:
    IMemoryAccessor& memory_;
    std::vector<PatchEdit> edits_;
    std::size_t applied_ = 0;
};

} // namespace heimdall
