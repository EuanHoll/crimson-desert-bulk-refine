#include "smithy_offer.h"

#include <algorithm>
#include <ranges>
#include <unordered_set>
#include <utility>

namespace bulk_refine {

bool IsSingleDuplicateIngredient(const SmithyItem& target, std::uint16_t ingredient,
                                 std::uint16_t level, std::uint64_t quantity,
                                 std::uint64_t alternate_quantity) {
    return target.item_id != 0xffff && ingredient == target.item_id && level == target.level &&
        quantity == 1 && alternate_quantity == 0;
}

std::optional<std::vector<EquipmentCopy>> ReadGroup(const InventorySnapshot& inventory,
                                                   std::uint16_t item_id, bool bag_order) {
    std::vector<EquipmentCopy> group;
    for (const auto& slot : inventory.slots) {
        if (slot.item_id != item_id) {
            continue;
        }
        if (slot.quantity != 1 || slot.instance_id == 0 || slot.subtype > max_refinement) {
            return std::nullopt;
        }
        group.push_back({slot.instance_id, slot.subtype,
                         slot.lock_flag == 0 && !slot.customized && !slot.equipped});
    }
    std::unordered_set<std::uint64_t> ids;
    for (const auto& copy : group) {
        if (!ids.insert(copy.id).second) {
            return std::nullopt;
        }
    }
    if (!bag_order) {
        std::ranges::sort(group, {}, &EquipmentCopy::id);
    }
    return group;
}

std::vector<BatchEntry> PlanSmithyBatch(const InventorySnapshot& inventory, const DonorProbe& probe,
                                        const RecipeProbe& listed) {
    std::vector<std::uint16_t> items;
    for (const auto& slot : inventory.slots) {
        if (slot.quantity == 1 && std::ranges::find(items, slot.item_id) == items.end()) {
            items.push_back(slot.item_id);
        }
    }
    std::vector<BatchEntry> entries;
    for (const auto item : items) {
        const auto ordered = ReadGroup(inventory, item, true);
        if (!ordered || std::ranges::count_if(*ordered, &EquipmentCopy::eligible) < 2) {
            continue;
        }
        SameLevelRecipes recipes;
        recipes.fill(true);
        auto plan = PlanMerges(*ordered, recipes);
        bool changed = false;
        std::array<bool, max_refinement> probed{};
        for (const auto& step : plan.steps) {
            const auto level = step.target.level;
            const bool original_pair = std::ranges::find(*ordered, step.target) != ordered->end() &&
                std::ranges::find(*ordered, step.donor) != ordered->end();
            if (!original_pair || probed[level]) {
                continue;
            }
            probed[level] = true;
            if (probe(item, step.target) != step.donor.id) {
                recipes[level] = false;
                changed = true;
            }
        }
        // Levels reached only by merging have no original pair to probe. Any
        // copy already at that level shows whether the smithy merges it at all.
        // Leaving a level out only shortens chains, so no new level appears.
        if (listed) {
            for (const auto& step : plan.steps) {
                const auto level = step.target.level;
                if (probed[level] || !recipes[level]) {
                    continue;
                }
                probed[level] = true;
                auto copies = *ordered | std::views::filter([level](const EquipmentCopy& copy) {
                    return copy.level == level;
                });
                std::vector<EquipmentCopy> candidates(copies.begin(), copies.end());
                std::ranges::stable_partition(candidates, &EquipmentCopy::eligible);
                for (const auto& copy : candidates) {
                    if (const auto shown = listed(item, copy)) {
                        if (!*shown) {
                            recipes[level] = false;
                            changed = true;
                        }
                        break;
                    }
                }
            }
        }
        if (changed) {
            plan = PlanMerges(*ordered, recipes);
        }
        if (!plan.steps.empty()) {
            auto before = *ordered;
            std::ranges::sort(before, {}, &EquipmentCopy::id);
            entries.push_back({item, std::move(before), std::move(plan)});
        }
    }
    return entries;
}

} // namespace bulk_refine
