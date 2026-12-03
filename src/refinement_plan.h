#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace bulk_refine {

constexpr unsigned max_refinement = 10;

struct EquipmentCopy {
    std::uint64_t id;
    unsigned level;
    bool eligible;

    bool operator==(const EquipmentCopy&) const = default;
};

// True at level L when the game's Same Equipment recipe upgrades a +L copy by
// consuming exactly one other +L copy. Levels the preview could not verify
// stay true and are verified live before each step is submitted.
using SameLevelRecipes = std::array<bool, max_refinement>;

struct RefinementStep {
    EquipmentCopy target;
    EquipmentCopy donor;
};

// One refined copy the batch produces and the original copies that go into it.
struct MergeResult {
    EquipmentCopy copy;
    std::vector<EquipmentCopy> inputs;
};

struct RefinementPlan {
    std::vector<RefinementStep> steps;
    std::vector<MergeResult> results;
    std::size_t completed_steps = 0;
};

// Plans every Same Equipment merge for one group of exact duplicates, given in
// the game's bag order. The smithy pairs a target with the first other matching
// copy in bag order, so pairs follow that order. A copy created during the batch
// carries straight into the next level, where at most one other eligible copy
// waits. Protected copies are never paired, and a level holding one is skipped
// whenever the game could pick the protected copy as the donor.
// A created copy is named by its target's ID at the higher level until the
// receipt for that step binds its live ID.
RefinementPlan PlanMerges(std::span<const EquipmentCopy> bag_order, const SameLevelRecipes& recipes);

// Both snapshots must cover the same verified group of exact duplicates.
// An accepted receipt advances the plan and binds the upgraded copy's live ID.
bool ConfirmStep(RefinementPlan& plan, std::span<const EquipmentCopy> before,
                 std::span<const EquipmentCopy> after);

} // namespace bulk_refine
