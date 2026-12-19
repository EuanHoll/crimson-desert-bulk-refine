#pragma once

#include "game_inventory.h"
#include "refinement_plan.h"

#include <functional>
#include <optional>

namespace bulk_refine {

struct SmithyItem {
    std::uint64_t instance_id;
    std::uint16_t item_id;
    std::uint16_t level;
    std::int64_t quantity;

    bool operator==(const SmithyItem&) const = default;
};

struct SmithyOffer {
    std::uint64_t stage;
    SmithyItem target;
    SmithyItem donor;

    bool operator==(const SmithyOffer&) const = default;
};

// Every planned merge for one equipment type.
struct BatchEntry {
    std::uint16_t item_id;
    std::vector<EquipmentCopy> before;
    RefinementPlan plan;
};

// Returns the donor the live smithy offers for this target through Same
// Equipment, or nothing when it offers no such recipe.
using DonorProbe = std::function<std::optional<std::uint64_t>(std::uint16_t item, const EquipmentCopy& target)>;
// Whether the live smithy lists Same Equipment for this copy at its level. The
// smithy lists it even without a second copy, but not at levels it will not
// merge (for example +4 equipment that needs materials to reach +5). Nothing
// means the copy could not be checked.
using RecipeProbe = std::function<std::optional<bool>(std::uint16_t item, const EquipmentCopy& copy)>;

// The group's copies sorted by ID, or in the game's bag order.
std::optional<std::vector<EquipmentCopy>> ReadGroup(const InventorySnapshot& inventory,
                                                   std::uint16_t item_id, bool bag_order = false);
bool IsSingleDuplicateIngredient(const SmithyItem& target, std::uint16_t ingredient,
                                 std::uint16_t level, std::uint64_t quantity,
                                 std::uint64_t alternate_quantity);
// Plans each equipment type, then checks the first pair at each level against
// the live smithy offer. A level whose offer disagrees is left out. A level the
// plan only reaches by merging is checked with any copy already at that level,
// and left out when the smithy does not list Same Equipment there.
std::vector<BatchEntry> PlanSmithyBatch(const InventorySnapshot& inventory, const DonorProbe& probe,
                                        const RecipeProbe& listed = {});

} // namespace bulk_refine
