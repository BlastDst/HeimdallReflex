#include "patch_transaction.hpp"
#include <algorithm>

namespace heimdall {

PatchInspection PatchTransaction::inspectPrefix(const IMemoryAccessor& memory, std::span<const PatchEdit> edits) {
    bool ended = false;
    std::size_t touched = 0;
    for (std::size_t index = 0; index < edits.size(); ++index) {
        const auto& edit = edits[index];
        const auto bytes = readBytes(memory, edit.address, edit.original.size());
        if (bytes == edit.original) { ended = true; continue; }
        if (ended) return {PatchState::Conflict, 0};
        // Forward commit and reverse rollback can only leave one touched
        // prefix, with at most one partially copied field at its boundary.
        if (bytes != edit.replacement) {
            bool contiguous = false;
            for (std::size_t cut = 1; cut < bytes.size(); ++cut) {
                const auto matches = [&](const auto& prefix, const auto& suffix) {
                    return std::equal(bytes.begin(), bytes.begin() + cut, prefix.begin()) &&
                           std::equal(bytes.begin() + cut, bytes.end(), suffix.begin() + cut);
                };
                if (matches(edit.replacement, edit.original) || matches(edit.original, edit.replacement)) {
                    contiguous = true; break;
                }
            }
            if (!contiguous) return {PatchState::Conflict, 0};
        }
        touched = index + 1;
        if (bytes != edit.replacement) ended = true;
    }
    if (!touched) return {PatchState::Original, 0};
    if (!ended) return {PatchState::Applied, touched};
    return {PatchState::Partial, touched};
}

PatchState PatchTransaction::inspect(const IMemoryAccessor& memory, std::span<const PatchEdit> edits) {
    return inspectPrefix(memory, edits).state;
}

PatchTransaction::PatchTransaction(IMemoryAccessor& memory, std::vector<PatchEdit> saved)
    : memory_(memory), edits_(std::move(saved)) {
    const auto [state, touched] = inspectPrefix(memory_, edits_);
    if (state == PatchState::Conflict) throw std::runtime_error("Recovery bytes conflict with saved transaction");
    applied_ = touched;
}

void PatchTransaction::stage(Address address, std::span<const std::byte> replacement) {
    stage({address, readBytes(memory_, address, replacement.size()), {replacement.begin(), replacement.end()}});
}

void PatchTransaction::stage(PatchEdit prepared) {
    if (active()) throw std::logic_error("Cannot stage a committed transaction");
    for (const auto& edit : edits_) {
        if (prepared.address == edit.address && prepared.original == edit.original &&
            prepared.replacement == edit.replacement) return;
        if (prepared.address < edit.address + edit.original.size() &&
            edit.address < prepared.address + prepared.replacement.size())
            throw std::logic_error("Overlapping patch fields");
    }
    if (prepared.original == prepared.replacement) return;
    edits_.push_back(std::move(prepared));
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
