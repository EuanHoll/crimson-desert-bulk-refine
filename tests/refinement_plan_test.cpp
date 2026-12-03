#include "refinement_plan.h"

#include <cstdlib>
#include <iostream>

using namespace bulk_refine;

namespace {

SameLevelRecipes AllLevels() {
    SameLevelRecipes recipes;
    recipes.fill(true);
    return recipes;
}

bool Fail(const char* message) {
    std::cerr << message << '\n';
    return false;
}

bool Step(const RefinementStep& step, std::uint64_t target, std::uint64_t donor, unsigned level) {
    return step.target.id == target && step.donor.id == donor &&
        step.target.level == level && step.donor.level == level;
}

bool ChainsCreatedCopies() {
    // Bag order: four +0 copies, then a +1 copy.
    const std::array copies{
        EquipmentCopy{1, 0, true}, EquipmentCopy{2, 0, true}, EquipmentCopy{3, 0, true},
        EquipmentCopy{4, 0, true}, EquipmentCopy{5, 1, true},
    };
    auto plan = PlanMerges(copies, AllLevels());
    if (plan.steps.size() != 3 || !Step(plan.steps[0], 1, 2, 0) || !Step(plan.steps[1], 5, 1, 1) ||
        !Step(plan.steps[2], 3, 4, 0)) {
        return Fail("The +1 made from two +0 copies was not carried into the waiting +1 copy.");
    }
    if (plan.results.size() != 2 || plan.results[0].copy.level != 2 || plan.results[0].inputs.size() != 3 ||
        plan.results[1].copy.level != 1 || plan.results[1].inputs.size() != 2 ||
        plan.results[0].inputs[0].id != 5) {
        return Fail("The preview results do not show which copies make each refined item.");
    }

    // Each receipt replaces the target with a new instance ID.
    const std::array after_first{
        EquipmentCopy{3, 0, true}, EquipmentCopy{4, 0, true}, EquipmentCopy{5, 1, true}, EquipmentCopy{9, 1, true},
    };
    if (!ConfirmStep(plan, copies, after_first) || plan.steps[1].donor.id != 9) {
        return Fail("The created copy's live ID was not bound to the next step.");
    }
    const std::array wrong_level{EquipmentCopy{3, 0, true}, EquipmentCopy{4, 0, true}, EquipmentCopy{10, 3, true}};
    if (ConfirmStep(plan, after_first, wrong_level) || plan.completed_steps != 1) {
        return Fail("A receipt with the wrong level advanced the plan.");
    }
    const std::array after_second{EquipmentCopy{3, 0, true}, EquipmentCopy{4, 0, true}, EquipmentCopy{10, 2, true}};
    const std::array after_third{EquipmentCopy{10, 2, true}, EquipmentCopy{11, 1, true}};
    if (!ConfirmStep(plan, after_first, after_second) || !ConfirmStep(plan, after_second, after_third) ||
        plan.completed_steps != 3 || ConfirmStep(plan, after_second, after_third)) {
        return Fail("The chained batch did not complete exactly once.");
    }
    return true;
}

bool ProtectsCopies() {
    // The smithy would offer the locked copy as the donor.
    const std::array locked_first{EquipmentCopy{7, 0, false}, EquipmentCopy{1, 0, true}, EquipmentCopy{2, 0, true}};
    if (!PlanMerges(locked_first, AllLevels()).steps.empty()) {
        return Fail("A pair was planned where the smithy would pick a protected copy.");
    }
    const std::array locked_later{
        EquipmentCopy{1, 0, true}, EquipmentCopy{2, 0, true}, EquipmentCopy{7, 0, false},
        EquipmentCopy{3, 0, true}, EquipmentCopy{4, 0, true},
    };
    const auto partial = PlanMerges(locked_later, AllLevels());
    if (partial.steps.size() != 1 || !Step(partial.steps[0], 1, 2, 0)) {
        return Fail("Only the pair ahead of the protected copy is safe.");
    }
    const std::array protected_above{
        EquipmentCopy{1, 0, true}, EquipmentCopy{2, 0, true}, EquipmentCopy{3, 1, true}, EquipmentCopy{8, 1, false},
    };
    const auto stopped = PlanMerges(protected_above, AllLevels());
    if (stopped.steps.size() != 1 || stopped.results.size() != 1 || stopped.results[0].copy.level != 1) {
        return Fail("A created copy was carried into a level with a protected copy.");
    }
    return true;
}

bool RespectsRecipes() {
    const std::array copies{EquipmentCopy{1, 0, true}, EquipmentCopy{2, 0, true}, EquipmentCopy{3, 1, true}};
    auto recipes = AllLevels();
    recipes[1] = false;
    const auto plan = PlanMerges(copies, recipes);
    if (plan.steps.size() != 1 || plan.results.size() != 1 || plan.results[0].copy.level != 1) {
        return Fail("A level without a verified Same Equipment recipe was used.");
    }
    const std::array top{EquipmentCopy{1, 9, true}, EquipmentCopy{2, 9, true},
                         EquipmentCopy{3, 10, true}, EquipmentCopy{4, 10, true}};
    const auto capped = PlanMerges(top, AllLevels());
    if (capped.steps.size() != 1 || capped.results.size() != 1 || capped.results[0].copy.level != 10) {
        return Fail("Copies at the maximum level were refined.");
    }
    const std::array duplicate_ids{EquipmentCopy{1, 0, true}, EquipmentCopy{1, 0, true}};
    if (!PlanMerges(duplicate_ids, AllLevels()).steps.empty()) {
        return Fail("An unverifiable group was planned.");
    }
    return true;
}

bool AcceptsObservedReceipts() {
    // Live Sydmon Sword trace: two +2 copies returned a +3 with a new ID.
    const std::array live_pair{EquipmentCopy{1001429, 2, true}, EquipmentCopy{1001396, 2, true}};
    auto live_plan = PlanMerges(live_pair, AllLevels());
    const std::array live_result{EquipmentCopy{1001441, 3, true}};
    if (!ConfirmStep(live_plan, live_pair, live_result)) {
        return Fail("The observed Sydmon Sword replacement was rejected.");
    }
    auto retained_plan = PlanMerges(live_pair, AllLevels());
    const std::array retained_result{EquipmentCopy{live_pair[0].id, 3, true}};
    if (!ConfirmStep(retained_plan, live_pair, retained_result)) {
        return Fail("A valid in-place upgrade was rejected.");
    }
    return true;
}

} // namespace

int main() {
    return ChainsCreatedCopies() && ProtectsCopies() && RespectsRecipes() && AcceptsObservedReceipts()
        ? EXIT_SUCCESS : EXIT_FAILURE;
}
