#pragma once

#include "game_inventory.h"
#include "material_plan.h"

#include <cstdint>
#include <span>

namespace bulk_refine {

// True when the game's item-exchange request code matches the supported build.
bool ExchangeRequestAvailable(std::uintptr_t game_base);

// Sends the game's own Same Equipment exchange request for one merge: the
// request the refinement scene sends when it reaches its result, without the
// prompt or the scene. `recipe` is the exchange index the smithy shows for the
// target (the u16 at the start of its recipe entry). The target and donor must
// come from a fresh inventory snapshot of `character`. Must run on the smithy
// thread. Returns false, sending nothing, when the game state does not match.
bool SendSameEquipmentExchange(std::uintptr_t game_base, std::uintptr_t character, std::uint16_t recipe,
                               const InventorySlot& target, const InventorySlot& donor);

// Sends the same request for one materials refinement. The target may be
// worn. Otherwise it must be in its home inventory, where the game looks for it.
// Each stack and quantity must come from a fresh reading of the holdings.
bool SendMaterialExchange(std::uintptr_t game_base, std::uintptr_t character, std::uint16_t recipe,
                          const InventorySlot& target, std::span<const StackUse> materials);

} // namespace bulk_refine
