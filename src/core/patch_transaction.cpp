#include "patch_transaction.hpp"
#include <algorithm>

namespace heimdall {

void PatchTransaction::stage(Address address, std::span<const std::byte> replacement) {
    if (active()) throw std::logic_error("Cannot stage a committed transaction");
    for (const auto& edit : edits_) {
        if (address == edit.address && std::equal(replacement.begin(), replacement.end(),
                                                edit.replacement.begin(), edit.replacement.end())) return;
        if (address < edit.address + edit.original.size() && edit.address < address + replacement.size())
            throw std::logic_error("Overlapping patch fields");
    }
    edits_.push_back({address, readBytes(memory_, address, replacement.size()),
                      {replacement.begin(), replacement.end()}});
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
