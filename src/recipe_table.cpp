#include "recipe_table.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>

namespace bulk_refine {
namespace {

// Steam 1.0.0.4090 (2.07.03, build 27471360). Each table is an info manager:
// its records are 0x30 bytes apart, with the record pointer at +0x20.
struct Table {
    std::uintptr_t manager_rva;
    std::uintptr_t vtable_rva;
};
constexpr Table recipe_table{0x70afc98, 0x5f948f0};
constexpr Table item_table{0x70ab170, 0x5f927a8};
constexpr Table craft_tool_table{0x70afc60, 0x5da01e0};
constexpr Table craft_group_table{0x70afc78, 0x5da0158};
constexpr std::size_t entry_size = 0x30;
constexpr std::size_t entry_record = 0x20;

// A refinement recipe. The first ingredient is the item at its current level.
constexpr std::size_t recipe_special = 0x13; // Tokens and Same Equipment.
constexpr std::size_t recipe_kind = 0x15;
constexpr std::size_t recipe_tool = 0x22;
constexpr std::size_t recipe_ingredients = 0x38;
constexpr std::size_t recipe_alternatives = 0x50;
constexpr std::size_t recipe_size = 0x58;
constexpr std::size_t item_special_inventory = 0x1b8;
constexpr std::size_t item_home_inventory = 0x248;
constexpr std::uint8_t refine_kind = 3;
constexpr std::uint32_t max_ingredients = 16;

struct Ingredient {
    std::uint16_t item;
    std::array<std::uint8_t, 6> unused;
    std::uint64_t quantity;
    std::uint64_t alternate_quantity;
    std::uint16_t level;
    std::array<std::uint8_t, 6> padding;
};
static_assert(sizeof(Ingredient) == 0x20 && offsetof(Ingredient, level) == 0x18);

struct NativeList {
    std::uintptr_t items;
    std::uint32_t count;
    std::uint32_t capacity;
};

template <typename T>
bool Read(HANDLE process, std::uintptr_t address, T& value) {
    SIZE_T read = 0;
    return address != 0 &&
        ReadProcessMemory(process, reinterpret_cast<const void*>(address), &value, sizeof value, &read) &&
        read == sizeof value;
}

template <typename T>
bool ReadMany(HANDLE process, std::uintptr_t address, std::vector<T>& values) {
    SIZE_T read = 0;
    const auto bytes = values.size() * sizeof(T);
    return values.empty() || (address != 0 &&
        ReadProcessMemory(process, reinterpret_cast<const void*>(address), values.data(), bytes, &read) &&
        read == bytes);
}

template <std::size_t N>
bool Matches(HANDLE process, std::uintptr_t address, const std::array<std::uint8_t, N>& expected) {
    std::array<std::uint8_t, N> bytes{};
    return Read(process, address, bytes) && bytes == expected;
}

// `mov rcx, [rip + x]` at this address loads the given manager.
bool LoadsManager(HANDLE process, std::uintptr_t base, std::uintptr_t rva, std::uintptr_t manager_rva) {
    std::int32_t offset = 0;
    return Matches(process, base + rva, std::array<std::uint8_t, 3>{0x48, 0x8b, 0x0d}) &&
        Read(process, base + rva + 3, offset) && rva + 7 + offset == manager_rva;
}

bool OpenTable(HANDLE process, std::uintptr_t base, const Table& table, std::uintptr_t& entries,
               std::uint32_t& count) {
    std::uintptr_t manager = 0;
    std::uintptr_t vtable = 0;
    return Read(process, base + table.manager_rva, manager) && Read(process, manager, vtable) &&
        vtable == base + table.vtable_rva && Read(process, manager + 0x18, entries) && entries != 0 &&
        Read(process, manager + 0x20, count) && count <= 0xffff;
}

std::uintptr_t Record(HANDLE process, std::uintptr_t base, const Table& table, std::uint32_t index) {
    std::uintptr_t entries = 0;
    std::uintptr_t record = 0;
    std::uint32_t count = 0;
    return OpenTable(process, base, table, entries, count) && index < count &&
        Read(process, entries + entry_size * index + entry_record, record) ? record : 0;
}

template <typename T>
T Field(const std::array<std::uint8_t, recipe_size>& bytes, std::size_t offset) {
    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof value);
    return value;
}

} // namespace

bool RecipeTableAvailable(HANDLE process, std::uintptr_t base) {
    using Bytes3 = std::array<std::uint8_t, 3>;
    using Bytes4 = std::array<std::uint8_t, 4>;
    using Bytes7 = std::array<std::uint8_t, 7>;
    return base &&
        LoadsManager(process, base, 0x5bff7d, recipe_table.manager_rva) &&
        LoadsManager(process, base, 0x5bfeee, item_table.manager_rva) &&
        LoadsManager(process, base, 0x130eab7, craft_tool_table.manager_rva) &&
        LoadsManager(process, base, 0x130ead5, craft_group_table.manager_rva) &&
        // Ingredient list, special flag, craft tool, craft group and its inventories.
        Matches(process, base + 0x5bf15d, Bytes7{0x48, 0x8b, 0x41, 0x38, 0x8b, 0x51, 0x40}) &&
        Matches(process, base + 0x130a4d7, Bytes4{0x80, 0x79, 0x13, 0x00}) &&
        Matches(process, base + 0x130eab0, Bytes4{0x0f, 0xb7, 0x41, 0x22}) &&
        Matches(process, base + 0x130ead1, Bytes4{0x0f, 0xb7, 0x51, 0x0a}) &&
        Matches(process, base + 0x130eb54, Bytes7{0x48, 0x8b, 0x7b, 0x20, 0x8b, 0x43, 0x28}) &&
        // The home inventory of an item that is not worn.
        Matches(process, base + 0x2465e98, std::array<std::uint8_t, 8>{0x49, 0x83, 0xb8, 0xb8, 0x01, 0x00, 0x00, 0x00}) &&
        Matches(process, base + 0x2465eda, Bytes7{0x48, 0x8d, 0x81, 0x48, 0x02, 0x00, 0x00}) &&
        // Equipped gear: component, item list, entry size.
        Matches(process, base + 0x8ee2465, Bytes4{0x48, 0x8b, 0x71, 0x38}) &&
        Matches(process, base + 0x8ee2494, Bytes7{0x48, 0x8b, 0x8e, 0xa0, 0x00, 0x00, 0x00}) &&
        Matches(process, base + 0x8ee249b, Bytes7{0x48, 0x8b, 0x41, 0x08, 0x8b, 0x49, 0x10}) &&
        Matches(process, base + 0x8ee24a2, Bytes7{0x48, 0x69, 0xd1, 0xd0, 0x00, 0x00, 0x00}) &&
        Matches(process, base + 0x8ee2579, Bytes3{0x0f, 0xb7, 0x98});
}

std::optional<std::vector<LevelRecipe>> ReadMaterialRecipes(HANDLE process, std::uintptr_t base,
                                                            std::uint16_t item, std::uint16_t level) {
    std::uintptr_t entries = 0;
    std::uint32_t count = 0;
    if (!OpenTable(process, base, recipe_table, entries, count)) {
        return std::nullopt;
    }
    std::vector<std::array<std::uintptr_t, entry_size / sizeof(std::uintptr_t)>> table(count);
    if (!ReadMany(process, entries, table)) {
        return std::nullopt;
    }
    std::vector<LevelRecipe> found;
    for (std::uint32_t index = 0; index < count; ++index) {
        std::array<std::uint8_t, recipe_size> record{};
        Ingredient target{};
        const auto address = table[index][entry_record / sizeof(std::uintptr_t)];
        if (!Read(process, address, record) || record[recipe_kind] != refine_kind || record[recipe_special] != 0) {
            continue;
        }
        const auto list = Field<NativeList>(record, recipe_ingredients);
        if (list.count < 2 || list.count > max_ingredients || !Read(process, list.items, target) ||
            target.item != item || target.level < level) {
            continue;
        }
        std::vector<Ingredient> ingredients(list.count);
        if (!ReadMany(process, list.items, ingredients) || Field<std::uint32_t>(record, recipe_alternatives) != 0 ||
            target.quantity != 1 || target.alternate_quantity != 0) {
            return std::nullopt;
        }
        LevelRecipe recipe{static_cast<std::uint16_t>(index), target.level, {}};
        for (const auto& ingredient : std::span(ingredients).subspan(1)) {
            // Only plain stackable materials are understood.
            if (ingredient.item == 0xffff || ingredient.item == item || ingredient.level != 0 ||
                ingredient.quantity == 0 || ingredient.quantity > 100'000 || ingredient.alternate_quantity != 0) {
                return std::nullopt;
            }
            recipe.costs.push_back({ingredient.item, static_cast<std::int64_t>(ingredient.quantity)});
        }
        found.push_back(std::move(recipe));
    }
    std::ranges::sort(found, {}, &LevelRecipe::level);
    // Levels must follow on from the current one with a single recipe each.
    for (std::size_t index = 0; index < found.size(); ++index) {
        if (found[index].level != level + index || found[index].level >= max_refinement) {
            return std::nullopt;
        }
    }
    return found;
}

std::optional<std::vector<std::uint16_t>> ReadMaterialBuckets(HANDLE process, std::uintptr_t base,
                                                             std::uint16_t recipe) {
    std::uint16_t tool = 0xffff;
    std::uint16_t group = 0xffff;
    NativeList list{};
    const auto record = Record(process, base, recipe_table, recipe);
    if (!record || !Read(process, record + recipe_tool, tool)) {
        return std::nullopt;
    }
    const auto tool_record = Record(process, base, craft_tool_table, tool);
    if (!tool_record || !Read(process, tool_record + 0xa, group)) {
        return std::nullopt;
    }
    const auto group_record = Record(process, base, craft_group_table, group);
    if (!group_record || !Read(process, group_record + 0x20, list) || list.count == 0 || list.count > 32) {
        return std::nullopt;
    }
    std::vector<std::uint16_t> buckets(list.count);
    return ReadMany(process, list.items, buckets) ? std::optional(std::move(buckets)) : std::nullopt;
}

std::optional<std::uint16_t> ReadHomeBucket(HANDLE process, std::uintptr_t base, std::uint16_t item) {
    std::uintptr_t special = 0;
    std::uint16_t bucket = 0xffff;
    const auto record = Record(process, base, item_table, item);
    return record && Read(process, record + item_special_inventory, special) && special == 0 &&
        Read(process, record + item_home_inventory, bucket) && bucket != 0xffff ? std::optional(bucket) : std::nullopt;
}

std::optional<std::uint32_t> ReadItemKey(HANDLE process, std::uintptr_t base, std::uint16_t item) {
    std::uint32_t key = 0;
    const auto record = Record(process, base, item_table, item);
    return record && Read(process, record, key) ? std::optional(key) : std::nullopt;
}

} // namespace bulk_refine
