#include "material_plan.h"

#include <algorithm>
#include <map>
#include <tuple>

namespace bulk_refine {
namespace {

bool Usable(const InventorySlot& slot, std::uint16_t item) {
    return slot.item_id == item && slot.subtype == 0 && slot.lock_flag == 0 &&
        !slot.reserved && !slot.customized && !slot.equipped && slot.quantity > 0;
}

std::int64_t Available(std::uint16_t item, std::span<const InventorySlot> slots) {
    std::int64_t total = 0;
    for (const auto& slot : slots) {
        total += Usable(slot, item) ? slot.quantity : 0;
    }
    return total;
}

using Stock = std::map<std::tuple<std::uint16_t, std::uint16_t, std::uint8_t, bool>, std::int64_t>;

// Everything held except the refined item, counted by kind. Stacks can move or
// merge while materials are removed, so slots and instance IDs are not compared.
Stock Count(const Holdings& holdings, std::uint64_t excluded) {
    Stock stock;
    for (const auto* list : {&holdings.slots, &holdings.equipped}) {
        for (const auto& slot : *list) {
            if (slot.instance_id != excluded) {
                stock[{slot.item_id, slot.subtype, slot.lock_flag, slot.customized}] += slot.quantity;
            }
        }
    }
    return stock;
}

} // namespace

std::optional<std::vector<StackUse>> AllocateStacks(const LevelRecipe& recipe, std::span<const InventorySlot> slots) {
    std::vector<StackUse> uses;
    for (const auto& cost : recipe.costs) {
        auto needed = cost.quantity;
        for (const auto& slot : slots) {
            if (needed == 0) {
                break;
            }
            if (Usable(slot, cost.item)) {
                const auto taken = std::min(needed, slot.quantity);
                uses.push_back({slot, taken});
                needed -= taken;
            }
        }
        if (needed != 0) {
            return std::nullopt;
        }
    }
    return uses.empty() || uses.size() > max_stacks ? std::nullopt : std::optional(std::move(uses));
}

std::size_t AffordableLevels(std::span<const LevelRecipe> recipes, std::span<const InventorySlot> slots) {
    std::vector<InventorySlot> left(slots.begin(), slots.end());
    std::size_t levels = 0;
    for (const auto& recipe : recipes) {
        const auto uses = AllocateStacks(recipe, left);
        if (!uses) {
            break;
        }
        for (const auto& use : *uses) {
            const auto stack = std::ranges::find_if(left, [&use](const InventorySlot& slot) {
                return slot.bucket == use.slot.bucket && slot.slot == use.slot.slot;
            });
            stack->quantity -= use.quantity;
        }
        ++levels;
    }
    return levels;
}

std::vector<MaterialTotal> TotalMaterials(std::span<const LevelRecipe> recipes, std::size_t levels,
                                          std::span<const InventorySlot> slots) {
    std::vector<MaterialTotal> totals;
    for (const auto& recipe : recipes.first(std::min(levels, recipes.size()))) {
        for (const auto& cost : recipe.costs) {
            const auto known = std::ranges::find(totals, cost.item, &MaterialTotal::item);
            if (known != totals.end()) {
                known->uses += cost.quantity;
            } else {
                totals.push_back({cost.item, cost.quantity, Available(cost.item, slots)});
            }
        }
    }
    return totals;
}

std::optional<InventorySlot> ConfirmRefinement(const Holdings& before, const Holdings& after,
                                               const InventorySlot& target, const LevelRecipe& recipe) {
    const auto& old_list = target.equipped ? before.equipped : before.slots;
    const auto& new_list = target.equipped ? after.equipped : after.slots;
    std::optional<InventorySlot> refined;
    for (const auto& slot : new_list) {
        const bool known = slot.instance_id != target.instance_id &&
            std::ranges::find(old_list, slot.instance_id, &InventorySlot::instance_id) != old_list.end();
        if (known || slot.item_id != target.item_id || slot.subtype != target.subtype + 1 || slot.quantity != 1 ||
            slot.lock_flag != target.lock_flag || slot.customized != target.customized ||
            (target.equipped && slot.slot != target.slot)) {
            continue;
        }
        if (refined) {
            return std::nullopt;
        }
        refined = slot;
    }
    if (!refined) {
        return std::nullopt;
    }
    auto expected = Count(before, target.instance_id);
    for (const auto& cost : recipe.costs) {
        const auto stock = expected.find(
            Stock::key_type{cost.item, std::uint16_t{0}, std::uint8_t{0}, false});
        if (stock == expected.end() || stock->second < cost.quantity) {
            return std::nullopt;
        }
        stock->second -= cost.quantity;
        if (stock->second == 0) {
            expected.erase(stock);
        }
    }
    return Count(after, refined->instance_id) == expected ? refined : std::nullopt;
}

} // namespace bulk_refine
