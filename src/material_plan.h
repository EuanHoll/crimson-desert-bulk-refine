#pragma once

#include "game_inventory.h"
#include "refinement_plan.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace bulk_refine {

struct MaterialCost {
    std::uint16_t item;
    std::int64_t quantity;

    bool operator==(const MaterialCost&) const = default;
};

// The materials that take an item from `level` to the next one.
struct LevelRecipe {
    std::uint16_t recipe;
    std::uint16_t level;
    std::vector<MaterialCost> costs;
};

// Part of one inventory stack that a refinement consumes.
struct StackUse {
    InventorySlot slot;
    std::int64_t quantity;
};

struct MaterialTotal {
    std::uint16_t item;
    std::int64_t uses;
    std::int64_t have;
};

// The game's request holds 50 items, one of which is the item being refined.
constexpr std::size_t max_stacks = 49;

// Chooses the stacks for one level, following inventory order. Locked stacks
// are never used. Nothing means the materials are not there.
std::optional<std::vector<StackUse>> AllocateStacks(const LevelRecipe& recipe, std::span<const InventorySlot> slots);

// How many of these levels, in order, the inventory pays for.
std::size_t AffordableLevels(std::span<const LevelRecipe> recipes, std::span<const InventorySlot> slots);

// What the first `levels` recipes use in total, next to what is available.
std::vector<MaterialTotal> TotalMaterials(std::span<const LevelRecipe> recipes, std::size_t levels,
                                          std::span<const InventorySlot> slots);

// Finds the refined item once the game has applied exactly this refinement:
// the item is one level higher and otherwise unchanged, its materials are gone,
// and nothing else is different. Nothing while the result is still pending.
std::optional<InventorySlot> ConfirmRefinement(const Holdings& before, const Holdings& after,
                                               const InventorySlot& target, const LevelRecipe& recipe);

} // namespace bulk_refine
