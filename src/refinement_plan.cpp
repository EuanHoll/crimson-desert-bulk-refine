#include "refinement_plan.h"

#include <algorithm>
#include <optional>
#include <unordered_set>
#include <utility>

namespace bulk_refine {
namespace {

bool ValidCopies(std::span<const EquipmentCopy> copies) {
    std::unordered_set<std::uint64_t> ids;
    for (const auto& copy : copies) {
        if (copy.id == 0 || copy.level > max_refinement || !ids.insert(copy.id).second) {
            return false;
        }
    }
    return true;
}

std::optional<std::uint64_t> UpgradedCopy(std::span<const EquipmentCopy> before,
                                          std::span<const EquipmentCopy> after,
                                          const RefinementStep& step) {
    if (step.target.id == step.donor.id || step.target.level >= max_refinement ||
        step.target.level != step.donor.level ||
        !step.target.eligible || !step.donor.eligible || before.empty() ||
        after.size() != before.size() - 1 || !ValidCopies(before) || !ValidCopies(after) ||
        std::ranges::find(before, step.target) == before.end() ||
        std::ranges::find(before, step.donor) == before.end()) {
        return std::nullopt;
    }

    std::optional<std::uint64_t> upgraded;
    for (const auto& copy : after) {
        if (copy.id == step.donor.id) {
            return std::nullopt;
        }
        const auto original = std::ranges::find(before, copy.id, &EquipmentCopy::id);
        if (original != before.end() && copy.id != step.target.id) {
            if (copy != *original) {
                return std::nullopt;
            }
            continue;
        }
        if (upgraded || !copy.eligible || copy.level != step.target.level + 1) {
            return std::nullopt;
        }
        upgraded = copy.id;
    }
    return upgraded;
}

struct Held {
    EquipmentCopy copy;
    std::vector<EquipmentCopy> inputs;
};

} // namespace

RefinementPlan PlanMerges(std::span<const EquipmentCopy> bag_order, const SameLevelRecipes& recipes) {
    if (!ValidCopies(bag_order)) {
        return {};
    }
    // Position in bag order of the first protected copy at each level.
    std::array<std::size_t, max_refinement + 1> first_protected;
    first_protected.fill(bag_order.size());
    for (std::size_t index = bag_order.size(); index-- > 0;) {
        if (!bag_order[index].eligible) {
            first_protected[bag_order[index].level] = index;
        }
    }
    const auto contested = [&](unsigned level) { return first_protected[level] != bag_order.size(); };

    RefinementPlan plan;
    std::array<std::optional<Held>, max_refinement + 1> held;
    std::vector<Held> stranded;
    // Carry a created copy upward while another eligible copy waits at its level.
    const auto settle = [&](Held copy) {
        for (;;) {
            const auto level = copy.copy.level;
            auto& slot = held[level];
            if (!slot) {
                slot = std::move(copy);
                return;
            }
            if (level >= max_refinement || !recipes[level] || contested(level)) {
                stranded.push_back(std::move(copy));
                return;
            }
            Held occupant = std::move(*slot);
            slot.reset();
            plan.steps.push_back({occupant.copy, copy.copy});
            occupant.inputs.insert(occupant.inputs.end(), copy.inputs.begin(), copy.inputs.end());
            copy = {{occupant.copy.id, level + 1, true}, std::move(occupant.inputs)};
        }
    };

    // Higher levels first, so a copy carried upward never meets an
    // unprocessed original at its new level.
    for (unsigned level = max_refinement; level-- > 0;) {
        std::vector<std::size_t> positions;
        for (std::size_t index = 0; index < bag_order.size(); ++index) {
            if (bag_order[index].eligible && bag_order[index].level == level) {
                positions.push_back(index);
            }
        }
        std::size_t next = 0;
        while (next + 1 < positions.size() && recipes[level] &&
               first_protected[level] > positions[next + 1]) {
            const auto& target = bag_order[positions[next]];
            const auto& donor = bag_order[positions[next + 1]];
            plan.steps.push_back({target, donor});
            settle({{target.id, level + 1, true}, {target, donor}});
            next += 2;
        }
        if (next < positions.size() && !held[level]) {
            const auto& leftover = bag_order[positions[next]];
            held[level] = Held{leftover, {leftover}};
        }
    }

    for (auto& copy : held) {
        if (copy && copy->inputs.size() > 1) {
            stranded.push_back(std::move(*copy));
        }
    }
    std::ranges::stable_sort(stranded, std::greater{}, [](const Held& copy) { return copy.copy.level; });
    for (auto& copy : stranded) {
        std::ranges::stable_sort(copy.inputs, std::greater{}, &EquipmentCopy::level);
        plan.results.push_back({copy.copy, std::move(copy.inputs)});
    }
    return plan;
}

bool ConfirmStep(RefinementPlan& plan, std::span<const EquipmentCopy> before,
                 std::span<const EquipmentCopy> after) {
    if (plan.completed_steps >= plan.steps.size()) {
        return false;
    }
    const auto& step = plan.steps[plan.completed_steps];
    const auto upgraded = UpgradedCopy(before, after, step);
    if (!upgraded) {
        return false;
    }

    const auto previous = step.target.id;
    ++plan.completed_steps;
    for (auto& pending : std::span(plan.steps).subspan(plan.completed_steps)) {
        if (pending.target.id == previous) {
            pending.target.id = *upgraded;
        }
        if (pending.donor.id == previous) {
            pending.donor.id = *upgraded;
        }
    }
    return true;
}

} // namespace bulk_refine
