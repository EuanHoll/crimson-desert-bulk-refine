#pragma once

#include "material_plan.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <cstdint>
#include <optional>
#include <vector>

namespace bulk_refine {

// True when the game code that reads recipes, items and equipped gear uses the
// supported layout. Only this check failing leaves Bulk Refine unaffected.
bool RecipeTableAvailable(HANDLE process, std::uintptr_t game_base);

// Every materials recipe for an item, from `level` up to its last level. Costs
// come from the game's own recipe table, so later levels are known in advance.
std::optional<std::vector<LevelRecipe>> ReadMaterialRecipes(HANDLE process, std::uintptr_t game_base,
                                                            std::uint16_t item, std::uint16_t level);

// The inventories the smithy may take this recipe's materials from, in order.
std::optional<std::vector<std::uint16_t>> ReadMaterialBuckets(HANDLE process, std::uintptr_t game_base,
                                                             std::uint16_t recipe);

// The inventory the game takes this item from when it refines an unworn copy.
// Nothing for the few items whose inventory depends on more than the item.
std::optional<std::uint16_t> ReadHomeBucket(HANDLE process, std::uintptr_t game_base, std::uint16_t item);

// The item's stable key. Item IDs are renumbered by game updates; keys are not.
std::optional<std::uint32_t> ReadItemKey(HANDLE process, std::uintptr_t game_base, std::uint16_t item);

} // namespace bulk_refine
