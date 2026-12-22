#include "material_plan.h"
#include "recipe_table.h"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>

namespace {

using namespace bulk_refine;

constexpr std::uint16_t sword = 6681;
constexpr std::uint16_t iron = 1328;
constexpr std::uint16_t copper = 1329;
constexpr std::uint16_t scale = 1330;

bool Check(bool ok, const char* message) {
    if (!ok) {
        std::cerr << message << '\n';
    }
    return ok;
}

InventorySlot Stack(std::uint64_t id, std::uint16_t slot, std::uint16_t item, std::int64_t quantity) {
    return {id, quantity, character_bucket, slot, item, 0, 0};
}

InventorySlot Worn(std::uint16_t level) {
    InventorySlot worn{77, 1, 0xffff, 0, sword, level, 0};
    worn.equipped = true;
    return worn;
}

const std::vector<LevelRecipe> recipes{
    {100, 3, {{iron, 5}, {copper, 4}}},
    {101, 4, {{iron, 10}, {copper, 6}}},
    {102, 5, {{iron, 20}, {scale, 1}}},
};

bool TestAllocation() {
    auto locked = Stack(1, 0, iron, 50);
    locked.lock_flag = 1;
    auto reserved = Stack(2, 1, iron, 50);
    reserved.reserved = true;
    const std::vector slots{locked, reserved, Stack(3, 2, iron, 3), Stack(4, 3, copper, 10), Stack(5, 4, iron, 12)};
    const auto uses = AllocateStacks(recipes[0], slots);
    if (!Check(uses && uses->size() == 3 && (*uses)[0].slot.instance_id == 3 && (*uses)[0].quantity == 3 &&
                   (*uses)[1].slot.instance_id == 5 && (*uses)[1].quantity == 2 &&
                   (*uses)[2].slot.instance_id == 4 && (*uses)[2].quantity == 4,
               "Materials were not taken from usable stacks in inventory order.") ||
        !Check(AffordableLevels(recipes, slots) == 2, "The affordable level is wrong.") ||
        !Check(!AllocateStacks(recipes[2], slots), "A missing material was allocated.")) {
        return false;
    }
    const auto totals = TotalMaterials(recipes, 2, slots);
    if (!Check(totals.size() == 2 && totals[0].item == iron && totals[0].uses == 15 && totals[0].have == 15 &&
                   totals[1].uses == 10 && totals[1].have == 10, "The material totals are wrong.")) {
        return false;
    }
    std::vector<InventorySlot> crumbs;
    for (std::uint16_t slot = 0; slot < 60; ++slot) {
        crumbs.push_back(Stack(100 + slot, slot, iron, 1));
    }
    return Check(!AllocateStacks({1, 0, {{iron, 50}}}, crumbs) && AllocateStacks({1, 0, {{iron, 49}}}, crumbs),
                 "The request's item limit was not respected.");
}

bool TestReceipt() {
    const auto other = [] {
        auto copy = Worn(3);
        copy.instance_id = 90;
        copy.slot = 9;
        copy.bucket = character_bucket;
        copy.equipped = false;
        return copy;
    }();
    const Holdings before{1, 2, {Stack(3, 2, iron, 30), Stack(4, 3, copper, 4), other}, {Worn(3)}};
    const auto target = before.equipped[0];
    // The copper stack is used up and the iron moves to another slot.
    const Holdings after{1, 2, {Stack(8, 5, iron, 25), other}, {Worn(4)}};
    const auto refined = ConfirmRefinement(before, after, target, recipes[0]);
    if (!Check(refined && refined->subtype == 4, "A correct receipt was not accepted.") ||
        !Check(!ConfirmRefinement(before, before, target, recipes[0]), "An unchanged inventory was accepted.")) {
        return false;
    }
    auto renamed = after;
    renamed.equipped[0].instance_id = 78;
    const auto rebound = ConfirmRefinement(before, renamed, target, recipes[0]);
    if (!Check(rebound && rebound->instance_id == 78, "A new instance ID was not bound.")) {
        return false;
    }
    auto wrong = after;
    wrong.slots[0].quantity = 24;
    if (!Check(!ConfirmRefinement(before, wrong, target, recipes[0]), "An extra cost was accepted.")) {
        return false;
    }
    wrong = after;
    wrong.slots.pop_back();
    if (!Check(!ConfirmRefinement(before, wrong, target, recipes[0]), "A lost spare copy was accepted.")) {
        return false;
    }
    wrong = after;
    wrong.equipped[0] = Worn(5);
    return Check(!ConfirmRefinement(before, wrong, target, recipes[0]), "A wrong level was accepted.");
}

// Info managers at their real offsets, in otherwise empty memory.
struct FakeGame {
    struct Entry {
        std::array<std::uintptr_t, 6> values;
    };
    struct Manager {
        std::uintptr_t vtable;
        std::array<std::uintptr_t, 2> unused;
        std::uintptr_t entries;
        std::uint32_t count;
    };
    struct Ingredient {
        std::uint16_t item;
        std::uint64_t quantity;
        std::uint64_t alternate = 0;
        std::uint16_t level = 0;
    };
    static constexpr std::size_t image_size = 0x70b0000;

    std::unique_ptr<void, decltype([](void* memory) { VirtualFree(memory, 0, MEM_RELEASE); })> image{
        VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)};
    std::vector<std::vector<Ingredient>> ingredients;
    std::vector<std::array<std::uint8_t, 0x58>> records;
    std::vector<Entry> entries;
    Manager manager{};
    std::array<std::array<std::uint8_t, 0x250>, 2> items{};
    std::array<Entry, 2> item_entries{};
    Manager item_manager{};

    std::uintptr_t base() const { return reinterpret_cast<std::uintptr_t>(image.get()); }

    void Add(std::vector<Ingredient> list, bool special) {
        ingredients.push_back(std::move(list));
        auto& record = records.emplace_back();
        record[0x13] = special;
        record[0x15] = 3;
        const auto items = reinterpret_cast<std::uintptr_t>(ingredients.back().data());
        const auto count = static_cast<std::uint32_t>(ingredients.back().size());
        std::memcpy(record.data() + 0x38, &items, sizeof items);
        std::memcpy(record.data() + 0x40, &count, sizeof count);
    }

    void Publish() {
        entries.assign(records.size(), {});
        for (std::size_t index = 0; index < records.size(); ++index) {
            entries[index].values[4] = reinterpret_cast<std::uintptr_t>(records[index].data());
        }
        manager = {base() + 0x5f948f0, {}, reinterpret_cast<std::uintptr_t>(entries.data()),
                   static_cast<std::uint32_t>(entries.size())};
        const auto address = reinterpret_cast<std::uintptr_t>(&manager);
        std::memcpy(reinterpret_cast<void*>(base() + 0x70afc98), &address, sizeof address);
    }

    // Item 0 is a key item with key 1001295. Item 1 has no fixed inventory.
    void PublishItems() {
        const std::uint32_t key = 1001295;
        const std::uint16_t home = 4;
        std::memcpy(items[0].data(), &key, sizeof key);
        for (std::size_t index = 0; index < items.size(); ++index) {
            std::memcpy(items[index].data() + 0x248, &home, sizeof home);
            items[index][0x1b8] = index == 1;
            item_entries[index].values[4] = reinterpret_cast<std::uintptr_t>(items[index].data());
        }
        item_manager = {base() + 0x5f927a8, {}, reinterpret_cast<std::uintptr_t>(item_entries.data()), 2};
        const auto address = reinterpret_cast<std::uintptr_t>(&item_manager);
        std::memcpy(reinterpret_cast<void*>(base() + 0x70ab170), &address, sizeof address);
    }
};
static_assert(sizeof(FakeGame::Ingredient) == 0x20);

bool TestRecipeTable() {
    FakeGame game;
    if (!Check(game.image != nullptr, "Could not reserve the test image.")) {
        return false;
    }
    const auto process = GetCurrentProcess();
    game.Add({{sword, 1, 0, 1}, {iron, 10}, {copper, 6}}, false);
    game.Add({{sword, 1, 0, 0}, {iron, 5}, {copper, 4}}, false);
    game.Add({{sword, 1, 0, 0}, {scale, 1}}, true);
    game.Add({{sword + 1, 1, 0, 0}, {iron, 9}}, false);
    game.Publish();
    const auto found = ReadMaterialRecipes(process, game.base(), sword, 0);
    const auto later = ReadMaterialRecipes(process, game.base(), sword, 1);
    const auto none = ReadMaterialRecipes(process, game.base(), sword, 2);
    if (!Check(found && found->size() == 2 && (*found)[0].recipe == 1 && (*found)[1].recipe == 0 &&
                   (*found)[1].costs == std::vector<MaterialCost>{{iron, 10}, {copper, 6}},
               "The item's recipes were not read in level order.") ||
        !Check(later && later->size() == 1 && none && none->empty(), "Earlier levels were not skipped.") ||
        !Check(!RecipeTableAvailable(process, game.base()) && !RecipeTableAvailable(process, 0),
               "Unknown recipe code passed the check.")) {
        return false;
    }
    game.PublishItems();
    if (!Check(ReadItemKey(process, game.base(), 0) == 1001295u && !ReadItemKey(process, game.base(), 2) &&
                   ReadHomeBucket(process, game.base(), 0) == std::uint16_t{4} &&
                   !ReadHomeBucket(process, game.base(), 1), "The item records were misread.")) {
        return false;
    }
    // A second recipe for a level, or a gap between levels, is not understood.
    game.Add({{sword, 1, 0, 1}, {scale, 2}}, false);
    game.Publish();
    if (!Check(!ReadMaterialRecipes(process, game.base(), sword, 0), "An ambiguous level was accepted.")) {
        return false;
    }
    game.records.pop_back();
    game.ingredients.pop_back();
    game.Add({{sword, 1, 0, 3}, {scale, 2}}, false);
    game.Publish();
    if (!Check(!ReadMaterialRecipes(process, game.base(), sword, 0), "A gap between levels was accepted.")) {
        return false;
    }
    game.manager.vtable = 0;
    return Check(!ReadMaterialRecipes(process, game.base(), sword, 0), "An unknown table was read.");
}

} // namespace

int main() {
    return TestAllocation() && TestReceipt() && TestRecipeTable() ? EXIT_SUCCESS : EXIT_FAILURE;
}
