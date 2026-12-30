#include "patch_transaction.hpp"
#include <algorithm>

namespace heimdall {

PatchState PatchTransaction::inspect(const IMemoryAccessor& memory, std::span<const PatchEdit> edits) {
    bool original = true, replacement = !edits.empty();
    for (const auto& edit : edits) {
        const auto bytes = readBytes(memory, edit.address, edit.original.size());
        original &= bytes == edit.original;
        replacement &= bytes == edit.replacement;
        // A killed WriteProcessMemory can leave a prefix copied. Only bytes
        // belonging to this saved transaction may be restored.
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            if (bytes[i] != edit.original[i] && bytes[i] != edit.replacement[i]) return PatchState::Conflict;
        }
    }
    if (original) return PatchState::Original;
    if (replacement) return PatchState::Applied;
    return PatchState::Partial;
}

PatchTransaction::PatchTransaction(IMemoryAccessor& memory, std::vector<PatchEdit> saved)
    : memory_(memory), edits_(std::move(saved)) {
    const auto state = inspect(memory_, edits_);
    if (state == PatchState::Conflict) throw std::runtime_error("Recovery bytes conflict with saved transaction");
    applied_ = state == PatchState::Original ? 0 : edits_.size();
}

void PatchTransaction::stage(Address address, std::span<const std::byte> replacement) {
    if (active()) throw std::logic_error("Cannot stage a committed transaction");
    for (const auto& edit : edits_) {
        if (address == edit.address && std::equal(replacement.begin(), replacement.end(),
                                                edit.replacement.begin(), edit.replacement.end())) return;
        if (address < edit.address + edit.original.size() && edit.address < address + replacement.size())
            throw std::logic_error("Overlapping patch fields");
    }
    auto original = readBytes(memory_, address, replacement.size());
    if (std::equal(original.begin(), original.end(), replacement.begin(), replacement.end())) return;
    edits_.push_back({address, std::move(original), {replacement.begin(), replacement.end()}});
}

void PatchTransaction::commit() {
    if (active()) throw std::logic_error("Transaction already committed");
    for (const auto& edit : edits_) {
        if (readBytes(memory_, edit.address, edit.original.size()) != edit.original)
            throw memoryError("Patch preimage changed", edit.address);
    }
    for (const auto& edit : edits_) {
        // Include a failed write in rollback: Windows can report a partial copy.
        ++applied_;
        if (!memory_.write(edit.address, edit.replacement.data(), edit.replacement.size())) {
            rollback();
            throw memoryError("Patch write failed; original bytes restored", edit.address);
        }
    }
}

void PatchTransaction::rollback() {
    while (applied_) {
        const auto& edit = edits_[applied_ - 1];
        if (!memory_.write(edit.address, edit.original.data(), edit.original.size()))
            throw memoryError("Restore failed; snapshot retained", edit.address);
        --applied_;
    }
}

} // namespace heimdall
