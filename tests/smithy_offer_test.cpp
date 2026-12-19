#include "smithy_offer.h"

#include <cstdlib>
#include <iostream>
#include <map>
#include <vector>

using namespace bulk_refine;

namespace {

bool Fail(const char* message) {
    std::cerr << message << '\n';
    return false;
}

// Mimics the smithy: the donor is the first other unlocked copy at the same
// level in bag order.
DonorProbe Smithy(const InventorySnapshot& inventory) {
    return [&inventory](std::uint16_t item, const EquipmentCopy& target) -> std::optional<std::uint64_t> {
        for (const auto& slot : inventory.slots) {
            if (slot.item_id == item && slot.subtype == target.level && slot.instance_id != target.id &&
                slot.lock_flag == 0) {
                return slot.instance_id;
            }
        }
        return std::nullopt;
    };
}

} // namespace

int main() {
    const SmithyItem gilliam_axe{1001528, 6494, 1, 1};
    if (!IsSingleDuplicateIngredient(gilliam_axe, 6494, 1, 1, 0) ||
        IsSingleDuplicateIngredient(gilliam_axe, 1323, 1, 1, 0) ||
        IsSingleDuplicateIngredient(gilliam_axe, 6494, 0, 1, 0) ||
        IsSingleDuplicateIngredient(gilliam_axe, 6494, 1, 2, 0) ||
        IsSingleDuplicateIngredient(gilliam_axe, 6494, 1, 1, 1)) {
        return Fail("Same Equipment recipe check failed."), EXIT_FAILURE;
    }

    // Slot fields: instance, quantity, bucket, slot, item, level, lock.
    InventorySnapshot inventory{1, 2, {
        {20, 1, 1, 40, 6698, 0, 0},
        {10, 1, 1, 41, 6698, 0, 0},
        {30, 1, 1, 42, 7000, 5, 0},
        {11, 1, 1, 43, 6698, 1, 0},
        {50, 1, 1, 44, 9000, 3, 0},
        {51, 1, 1, 45, 9000, 3, 0},
        {60, 5, 1, 46, 1200, 0, 0},
    }};
    inventory.slots[5].customized = true;

    const auto ordered = ReadGroup(inventory, 6698, true);
    const auto sorted = ReadGroup(inventory, 6698);
    if (!ordered || !sorted || ordered->front().id != 20 || sorted->front().id != 10) {
        return Fail("Bag order and ID order groups differ from the inventory."), EXIT_FAILURE;
    }

    auto batch = PlanSmithyBatch(inventory, Smithy(inventory));
    if (batch.size() != 1 || batch[0].item_id != 6698 || batch[0].plan.steps.size() != 2 ||
        batch[0].plan.steps[0].target.id != 20 || batch[0].plan.steps[0].donor.id != 10 ||
        batch[0].plan.steps[1].target.id != 11 || batch[0].plan.results.size() != 1 ||
        batch[0].plan.results[0].copy.level != 2 || batch[0].plan.results[0].inputs.size() != 3) {
        return Fail("Two +0 copies and a +1 copy should make one +2 in a single batch."), EXIT_FAILURE;
    }

    // The live smithy offers a different donor than bag order predicts.
    const DonorProbe disagree = [](std::uint16_t, const EquipmentCopy&) { return std::optional<std::uint64_t>{99}; };
    if (!PlanSmithyBatch(inventory, disagree).empty()) {
        return Fail("A level whose live offer disagreed was still planned."), EXIT_FAILURE;
    }

    inventory.slots[1].equipped = true;
    if (!PlanSmithyBatch(inventory, Smithy(inventory)).empty()) {
        return Fail("An equipped copy was planned as a donor."), EXIT_FAILURE;
    }
    inventory.slots[1].equipped = false;
    inventory.slots[0].lock_flag = 1;
    if (!PlanSmithyBatch(inventory, Smithy(inventory)).empty()) {
        return Fail("A locked copy was planned."), EXIT_FAILURE;
    }
    inventory.slots[0].lock_flag = 0;

    // Two +3 copies and a +4 the smithy will not merge (it needs materials for
    // +5). The +4 made from the +3 pair must not be planned into a +5.
    InventorySnapshot capped{1, 2, {
        {70, 1, 1, 50, 6763, 3, 0},
        {71, 1, 1, 51, 6763, 3, 0},
        {72, 1, 1, 52, 6763, 4, 0},
    }};
    const RecipeProbe below_four = [](std::uint16_t, const EquipmentCopy& copy) {
        return std::optional<bool>{copy.level < 4};
    };
    const auto unchecked = PlanSmithyBatch(capped, Smithy(capped));
    const auto checked = PlanSmithyBatch(capped, Smithy(capped), below_four);
    const RecipeProbe unreadable = [](std::uint16_t, const EquipmentCopy&) { return std::optional<bool>{}; };
    if (unchecked.size() != 1 || unchecked[0].plan.steps.size() != 2) {
        return Fail("Without a recipe check, the +4 copies should chain into a +5."), EXIT_FAILURE;
    }
    if (checked.size() != 1 || checked[0].plan.steps.size() != 1 ||
        checked[0].plan.steps[0].target.id != 70 || checked[0].plan.steps[0].donor.id != 71 ||
        checked[0].plan.results.size() != 1 || checked[0].plan.results[0].copy.level != 4 ||
        checked[0].plan.results[0].inputs.size() != 2) {
        return Fail("A +4 the smithy does not merge was still planned into a +5."), EXIT_FAILURE;
    }
    if (PlanSmithyBatch(capped, Smithy(capped), unreadable)[0].plan.steps.size() != 2) {
        return Fail("An unreadable recipe check removed a level."), EXIT_FAILURE;
    }

    inventory.slots.push_back(inventory.slots.front());
    if (ReadGroup(inventory, 6698) || !PlanSmithyBatch(inventory, Smithy(inventory)).empty()) {
        return Fail("A group with a repeated instance ID was trusted."), EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
