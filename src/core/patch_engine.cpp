#include "patch_engine.hpp"
#include "gowr_offsets.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <set>

namespace heimdall {
namespace {
template<class T> T get(std::span<const std::byte> bytes, std::size_t offset) {
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}
template<class T> void put(std::vector<std::byte>& bytes, std::size_t offset, T value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}
class Arena {
public:
    explicit Arena(Address base) : base_(base) {}
    Address append(std::span<const std::byte> bytes) {
        data.resize((data.size() + 7) & ~std::size_t(7));
        const auto result = base_ + data.size();
        data.insert(data.end(), bytes.begin(), bytes.end());
        if (data.size() > PatchEngine::arenaSize) throw std::runtime_error("Patch arena is too small");
        return result;
    }
    std::vector<std::byte> data;
private:
    Address base_;
};


struct PointerList {
    Address pointer;
    std::vector<Address> items;
};

PointerList pointerList(const IMemoryAccessor& memory, Address header, std::uint32_t maximum) {
    const auto bytes = readBytes(memory, header, sizeof(Address) + sizeof(std::uint32_t));
    const auto list = get<Address>(bytes, 0);
    const auto count = get<std::uint32_t>(bytes, 8);
    if (count > maximum) throw memoryError("Unexpected DCB list length", header);
    std::vector<Address> result(count);
    if (count && !memory.read(list, result.data(), count * sizeof(Address))) throw MemoryReadError("Read DCB list", list);
    return {list, std::move(result)};
}

template<class T> void stageExpected(PatchTransaction& transaction, Address field, T original, T replacement) {
    const auto before = std::as_bytes(std::span(&original, 1));
    const auto after = std::as_bytes(std::span(&replacement, 1));
    transaction.stage({field, {before.begin(), before.end()}, {after.begin(), after.end()}});
}

void stageParryGroup(Arena& arena, PatchTransaction& transaction, Address field, PointerList& list,
                     Address& entry, const std::vector<Address>& canonicalCopies) {
    // Preserve the original entry and publish only the existing list pointer.
    std::vector<Address> children{entry};
    children.insert(children.end(), canonicalCopies.begin(), canonicalCopies.end());
    std::vector<std::byte> header(16);
    put(header, 0, arena.append(std::as_bytes(std::span(children))));
    put(header, 8, static_cast<std::uint32_t>(children.size()));
    std::vector<std::byte> group(0x50);
    put(group, 0x18, gowr::fullMoveWindow);
    group[0x1c] = std::byte(14);
    put(group, 0x20, arena.append(header));
    entry = arena.append(group);
    stageExpected(transaction, field, list.pointer, arena.append(std::as_bytes(std::span(list.items))));
}

std::vector<std::byte> blockAction(std::uint64_t hitFlags, std::uint64_t side) {
    std::vector<std::byte> action(gowr::actionBlockSize);
    action[0] = std::byte(0x21); // kTBlock
    put(action, 4, gowr::fullMoveWindow);
    put(action, 0x10, hitFlags);
    put(action, 0x18, gowr::excludedHitFlags);
    put(action, 0x20, gowr::blockPartMask);
    put(action, 0x28, side);
    return action;
}

std::vector<std::byte> expression(const IMemoryAccessor& memory, Address source, bool omni, bool dauntlessGate) {
    const auto constants = load<std::uint32_t>(memory, source);
    const auto instructions = load<std::uint32_t>(memory, source + 4);
    if (constants > 64 || instructions > 256) throw memoryError("Unexpected parry expression", source);
    const auto original = readBytes(memory, source, 8 + constants * 8 + instructions * 2);
    std::vector<std::uint64_t> values(constants);
    std::vector<std::uint16_t> ops(instructions);
    std::memcpy(values.data(), original.data() + 8, values.size() * 8);
    std::memcpy(ops.data(), original.data() + 8 + values.size() * 8, ops.size() * 2);
    // Preserve the native predicate, including difficulty and equipment tests.
    for (auto& value : values) {
        if (value == 0x400000000) value = gowr::excludedHitFlags;
        if (omni && value == gowr::front) value = 1;
    }
    if (omni) {
        for (std::size_t i = 0; i + 2 < ops.size(); ++i) {
            if (ops[i] == 0x4061 && ops[i + 1] == 0x2003 && ops[i + 2] == 0x6045) {
                ops[i] = 0x2002; ops[i + 1] = 0; ops[i + 2] = 0;
            }
        }
    }
    // Dauntless local branches inherit their shield from their current move.
    // Shared copies must state that equipment requirement explicitly.
    if (dauntlessGate) {
        values.insert(values.end(), {0x5d8, 2});
        ops.insert(ops.end(), {0x2002, 0x8014, 0x2002, 0x6078, 0x6061});
    }
    std::vector<std::byte> result(8 + values.size() * 8 + ops.size() * 2);
    put(result, 0, static_cast<std::uint32_t>(values.size()));
    put(result, 4, static_cast<std::uint32_t>(ops.size()));
    std::memcpy(result.data() + 8, values.data(), values.size() * 8);
    std::memcpy(result.data() + 8 + values.size() * 8, ops.data(), ops.size() * 2);
    return result;
}
}

std::optional<std::uint64_t> PatchEngine::playerHandle(const IMemoryAccessor& memory, const HeroState& hero) {
    const auto object = load<Address>(memory, hero.creature + 8);
    const auto flags = load<std::uint32_t>(memory, object + 0x1e8);
    if (!(flags & (1u << 25)) || (load<std::uint32_t>(memory, object + 0x1ec) & (1u << 18)))
        return std::nullopt;
    return (static_cast<std::uint64_t>(load<std::uint16_t>(memory, object + 0x1de)) << 18) |
           (load<std::uint16_t>(memory, object + 0x1dc) << 1) | 1 |
           ((flags & (1u << 27)) ? 0x20000u : 0);
}

PreparedPatch PatchEngine::prepare(IMemoryAccessor& memory, Address imageBase, const HeroState& hero,
                                  ParryMode mode, bool omni, Address arenaBase) {
    Arena arena(arenaBase);
    PatchTransaction transaction(memory);
    const auto move = [&](std::uint32_t index) { return load<Address>(memory, hero.moves + index * 8); };
    const auto dauntlessMelee = move(2431), dauntlessProjectile = move(2433);
    const std::array targets{move(1008), move(1009), move(1042), dauntlessMelee, dauntlessProjectile, move(2456)};
    std::set<Address> branches;
    for (const auto index : {999u, 1000u, 1011u, 2422u, 2423u, 2449u, 2457u, 2461u, 2462u,
                             2464u, 2502u, 2526u, 2527u, 2528u, 2537u, 2541u, 2542u, 2543u}) {
        const auto source = move(index);
        if (!source) continue;
        for (const auto branch : pointerList(memory, source, 256).items) {
            if (load<std::uint16_t>(memory, branch + 0x42) == 0x42 &&
                std::ranges::find(targets, load<Address>(memory, branch)) != targets.end()) branches.insert(branch);
        }
    }
    if (branches.empty()) throw std::runtime_error("Hero has no perfect-parry branches");
    std::vector<Address> canonicalCopies;
    std::set<std::pair<Address, Address>> canonicalKeys;
    std::map<std::vector<std::byte>, Address> predicates;
    const auto predicateAddress = [&](Address source, bool dauntlessGate) {
        const auto [item, inserted] = predicates.try_emplace(expression(memory, source, omni, dauntlessGate), 0);
        if (inserted) item->second = arena.append(item->first);
        return item->second;
    };
    std::vector<PatchEdit> activations;
    std::optional<std::uint64_t> handle;
    std::vector<std::pair<Address, std::uint32_t>> listCounts;
    for (const auto branch : branches) {
        const auto target = load<Address>(memory, branch);
        const auto nativeExpression = load<Address>(memory, branch + 8);
        if (!nativeExpression) throw memoryError("Parry branch has no predicate", branch);
        const auto predicate = predicateAddress(nativeExpression, false);
        stageExpected(transaction, branch + 8, nativeExpression, predicate);
        transaction.stageValue(branch + 0x18, gowr::fullMoveWindow);
        const auto sharedPredicate = target == dauntlessMelee || target == dauntlessProjectile
            ? predicateAddress(nativeExpression, true) : predicate;
        if (canonicalKeys.emplace(target, sharedPredicate).second) {
            auto copy = readBytes(memory, branch, 0x50);
            put(copy, 8, sharedPredicate);
            put(copy, 0x18, gowr::fullMoveWindow);
            // Keep native projectile precedence and relative shield priorities.
            put(copy, 0x2c, static_cast<std::int16_t>(get<std::int16_t>(copy, 0x2c) + 20000));
            canonicalCopies.push_back(arena.append(copy));
        }
    }
    // Active layers take precedence over globals, including in automatic mode.
    const auto reactionTarget = move(1022);
    Address reactionsHeader = 0;
    for (const auto group : pointerList(memory, move(1002), 256).items) {
        if (load<std::uint8_t>(memory, group + 0x1c) != 14) continue;
        const auto header = load<Address>(memory, group + 0x20);
        auto reactions = pointerList(memory, header, 256);
        const auto entry = std::ranges::find_if(reactions.items, [&](Address branch) {
            return load<std::uint16_t>(memory, branch + 0x42) == 0x42 && load<Address>(memory, branch) == reactionTarget;
        });
        if (entry == reactions.items.end()) continue;
        reactionsHeader = header;
        listCounts.emplace_back(header + 8, static_cast<std::uint32_t>(reactions.items.size()));
        stageParryGroup(arena, transaction, header, reactions, *entry, canonicalCopies);
        break;
    }
    if (!reactionsHeader) throw std::runtime_error("Native BLOCKLIST_BLOCK_REACTIONS group not found");

    if (mode == ParryMode::AlwaysPerfectOnBlock && omni) {
        // Keep all original front-only blocks. Add one strictly parryable omni
        // action to the native shield-raise action lists; it is only active
        // while those native held-block actions are alive (LB/L1).
        const auto blockAddress = arena.append(blockAction(0, 0));
        // Initially inert. Rollback zeroes this mask even if an active native
        // layer has already retained the action pointer. Its allocation lives
        // until the game exits, so no cached action can become dangling.
        const std::uint64_t before = 0, after = gowr::blockHitFlags;
        const auto bytes = [](const auto& value) {
            const auto span = std::as_bytes(std::span(&value, 1));
            return std::vector<std::byte>(span.begin(), span.end());
        };
        activations.push_back({blockAddress + 0x10, bytes(before), bytes(after)});
        const auto templates = pointerList(memory, move(2449) + 0x20, 256);
        if (templates.items.empty() || load<std::uint8_t>(memory, templates.items.front()) != 1)
            throw std::runtime_error("Native guard action container changed");
        const auto nativeContainer = readBytes(memory, templates.items.front(), 0x48);
        for (const auto index : {998u, 1002u, 1010u, 2421u, 2424u, 2448u, 2450u, 2460u, 2463u}) {
            const auto field = move(index) + 0x20;
            auto actions = pointerList(memory, field, 256);
            if (actions.items.empty()) throw std::runtime_error("Native guard raise has no actions");
            listCounts.emplace_back(field + 8, static_cast<std::uint32_t>(actions.items.size()));
            const std::array children{actions.items.front(), blockAddress};
            const auto childrenAddress = arena.append(std::as_bytes(std::span(children)));
            auto container = nativeContainer;
            put(container, 8, childrenAddress);
            put(container, 0x10, std::uint32_t(2));
            put(container, 0x30, Address(0)); // wrapper is unconditional
            actions.items.front() = arena.append(container);
            const auto actionList = arena.append(std::as_bytes(std::span(actions.items)));
            stageExpected(transaction, field, actions.pointer, actionList);
        }
    }
    if (mode == ParryMode::AutoPerfectParry) {
        auto globals = pointerList(memory, hero.dcb + gowr::globalBranches, gowr::globalBranchCount);
        if (globals.items.size() != gowr::globalBranchCount) throw std::runtime_error("Global branch count changed");
        listCounts.emplace_back(hero.dcb + gowr::globalBranches + 8, gowr::globalBranchCount);
        constexpr std::size_t groupIndex = 626;
        if (load<std::uint16_t>(memory, globals.items[groupIndex] + 0x42) != 0x42)
            throw std::runtime_error("Original global hit branch changed");
        stageParryGroup(arena, transaction, hero.dcb + gowr::globalBranches, globals, globals.items[groupIndex], canonicalCopies);

        const auto actionAddress = arena.append(blockAction(gowr::blockHitFlags, omni ? 0 : gowr::front));
        std::vector<std::byte> owner(0x30);
        put(owner, 0x28, actionAddress);
        const auto ownerAddress = arena.append(owner);
        // cac160 calls 5e3290: the handle fields belong to object->+8.
        handle = playerHandle(memory, hero);
        if (!handle) throw std::runtime_error("Player does not use the supported native creature handle");
        Address slot = 0;
        for (std::uint32_t i = 0; i < gowr::globalBlockSlotCount; ++i) {
            const auto entry = imageBase + gowr::globalBlockSlots + i * 16;
            if (!load<std::uint64_t>(memory, entry) && !load<Address>(memory, entry + 8)) { slot = entry; break; }
        }
        if (!slot) throw std::runtime_error("All 32 global block slots are occupied");
        // Publish owner first, handle last; rollback reverses that order.
        const auto bytes = [](std::uint64_t value) {
            const auto raw = std::as_bytes(std::span(&value, 1));
            return std::vector<std::byte>(raw.begin(), raw.end());
        };
        transaction.stage({slot + 8, bytes(0), bytes(ownerAddress)});
        transaction.stage({slot, bytes(0), bytes(*handle)});
    }
    const auto edits = transaction.snapshot();
    std::vector<PatchEdit> result(edits.begin(), edits.end());
    result.insert(result.end(), activations.begin(), activations.end());
    return {arenaBase, std::move(arena.data), std::move(result), handle, std::move(listCounts)};
}

bool PatchEngine::matchesContext(const IMemoryAccessor& memory, Address imageBase,
                                const HeroState& hero, const PreparedPatch& plan) {
    if (VersionGuard::findHero(memory, imageBase) != hero || !VersionGuard::matchesHero(memory, hero) ||
        (plan.playerHandle && playerHandle(memory, hero) != plan.playerHandle)) return false;
    for (const auto& [field, count] : plan.listCounts)
        if (load<std::uint32_t>(memory, field) != count) return false;
    return true;
}

} // namespace heimdall
