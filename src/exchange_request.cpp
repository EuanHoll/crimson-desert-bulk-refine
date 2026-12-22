#include "exchange_request.h"

#include <array>
#include <cstddef>
#include <cstring>
#include <vector>

namespace bulk_refine {
namespace {

// pa::ClientSelfContentsMiscActorComponent, at [actor+0x68]+0x168. The smithy
// stages an exchange in it and the refinement scene sends it from there.
constexpr std::uintptr_t exchange_component_vtable = 0x5b715a8;
constexpr std::uintptr_t component_holder_offset = 0x68;
constexpr std::uintptr_t exchange_component_offset = 0x168;
// Builds the TrocTrItemExchangeByMultiChangeInfoReq from a staged exchange and
// sends it. It reads only the owner at +8 and the staged fields below, and
// writes a flag at +0x405.
constexpr std::uintptr_t build_request_rva = 0x5c0060;
constexpr std::uintptr_t fill_request_rva = 0x5bfd30;
constexpr std::uintptr_t send_request_rva = 0xd934c0;
constexpr std::array<std::uint8_t, 16> build_request_prologue{
    0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8d, 0xac, 0x24, 0x30};
constexpr std::array<std::uint8_t, 8> fill_request_prologue{0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c};
constexpr std::array<std::uint8_t, 8> send_request_prologue{0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74};

// In 1.0.0.4014 the staged fields moved forward eight bytes. The owner,
// donor and target item layouts are unchanged.
constexpr std::size_t owner_offset = 0x8;
constexpr std::size_t recipe_offset = 0x3a0;
constexpr std::size_t donors_offset = 0x3a8;
constexpr std::size_t materials_offset = 0x3b8;
constexpr std::size_t target_offset = 0x3d8;
constexpr std::size_t target_override_offset = 0x3e0;
constexpr std::size_t times_offset = 0x400;
constexpr std::size_t mode_offset = 0x404;
constexpr std::size_t staged_size = 0x408;
static_assert(mode_offset + 1 < staged_size); // The builder clears the next byte.
// Mode 1 refines the staged target with the staged donors.
constexpr std::uint8_t refine_mode = 1;

// One consumed item, as the smithy stages it when the player confirms.
struct StagedDonor {
    std::uint64_t instance_id;
    std::uint16_t item_id;
    std::uint16_t display_item_id;
    std::uint16_t level;
    std::uint16_t bucket;
    std::uint16_t slot;
    std::uint16_t unused = 0xffff;
    std::uint32_t padding = 0;
    std::int64_t quantity;
    std::uint64_t reserved = 0;
};
static_assert(sizeof(StagedDonor) == 0x28);

// The fields the request reads from the staged target item.
struct StagedTarget {
    std::uint64_t instance_id;
    std::uint16_t item_id;
    std::uint16_t level;
    std::uint32_t unused = 0xffffffff;
    std::int64_t quantity;
    std::array<std::uint8_t, 0xb0> rest{};
    std::uint16_t bucket;
    std::uint16_t slot;
    std::uint32_t padding = 0;
};
static_assert(offsetof(StagedTarget, bucket) == 0xc8 && offsetof(StagedTarget, slot) == 0xca);

struct NativeList {
    std::uintptr_t items;
    std::uint32_t count;
    std::uint32_t capacity;
};

template <typename T>
bool Read(std::uintptr_t address, T& value) {
    SIZE_T bytes = 0;
    return address && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), &value,
                                        sizeof value, &bytes) && bytes == sizeof value;
}

template <std::size_t N>
bool Matches(std::uintptr_t address, const std::array<std::uint8_t, N>& expected) {
    std::array<std::uint8_t, N> bytes{};
    return Read(address, bytes) && bytes == expected;
}

template <typename T>
void Put(std::array<std::uint8_t, staged_size>& staged, std::size_t offset, const T& value) {
    std::memcpy(staged.data() + offset, &value, sizeof value);
}

// Function prologues survived the layout change. Also verify the actual
// displacements used by the builder and its helper before staging any items.
bool UsesField(std::uintptr_t displacement, std::size_t offset) {
    std::uint32_t value = 0;
    return Read(displacement, value) && value == offset;
}

} // namespace

bool ExchangeRequestAvailable(std::uintptr_t game_base) {
    const auto build = game_base + build_request_rva;
    const auto fill = game_base + fill_request_rva;
    return game_base && Matches(build, build_request_prologue) &&
        Matches(fill, fill_request_prologue) &&
        Matches(game_base + send_request_rva, send_request_prologue) &&
        UsesField(fill + 0x245, recipe_offset) &&
        UsesField(fill + 0x1b3, donors_offset) &&
        UsesField(fill + 0x073, materials_offset) &&
        UsesField(fill + 0x0f1, target_offset) &&
        UsesField(fill + 0x106, target_override_offset) &&
        UsesField(build + 0x16a, times_offset) &&
        UsesField(build + 0x14c, mode_offset) &&
        UsesField(build + 0x0e1, mode_offset + 1);
}

namespace {

// Stages a private copy of the exchange, so the game's own component is never
// changed, and sends it with the game's request builder.
bool SendExchange(std::uintptr_t game_base, std::uintptr_t character, std::uint16_t recipe,
                  const InventorySlot& target, std::span<const StagedDonor> donors) {
    std::uintptr_t holder = 0;
    std::uintptr_t component = 0;
    std::uintptr_t vtable = 0;
    std::uintptr_t owner = 0;
    if (!ExchangeRequestAvailable(game_base) || recipe == 0xffff || target.quantity != 1 ||
        donors.empty() || donors.size() > max_stacks ||
        !Read(character + component_holder_offset, holder) ||
        !Read(holder + exchange_component_offset, component) ||
        !Read(component, vtable) || vtable != game_base + exchange_component_vtable ||
        !Read(component + owner_offset, owner) || owner != character) {
        return false;
    }

    StagedTarget staged_target{target.instance_id, target.item_id, target.subtype};
    staged_target.quantity = target.quantity;
    staged_target.bucket = target.bucket;
    staged_target.slot = target.slot;
    // A worn target is named by its equipment slot instead of an inventory slot.
    const std::uint64_t target_override = target.equipped
        ? (UINT64_MAX & ~std::uint64_t{0xffff}) | target.slot : UINT64_MAX;
    const auto count = static_cast<std::uint32_t>(donors.size());

    alignas(16) std::array<std::uint8_t, staged_size> staged{};
    Put(staged, 0, vtable);
    Put(staged, owner_offset, owner);
    Put(staged, recipe_offset, recipe);
    Put(staged, donors_offset, NativeList{reinterpret_cast<std::uintptr_t>(donors.data()), count, count});
    Put(staged, materials_offset, NativeList{0, 0, 0});
    Put(staged, target_offset, reinterpret_cast<std::uintptr_t>(&staged_target));
    Put(staged, target_override_offset, target_override);
    Put(staged, times_offset, std::uint32_t{1});
    Put(staged, mode_offset, refine_mode);

    using BuildRequest = void (*)(void*);
    reinterpret_cast<BuildRequest>(game_base + build_request_rva)(staged.data());
    return true;
}

StagedDonor Donor(const InventorySlot& slot, std::int64_t quantity) {
    StagedDonor donor{slot.instance_id, slot.item_id, slot.item_id, slot.subtype, slot.bucket, slot.slot};
    donor.quantity = quantity;
    return donor;
}

} // namespace

bool SendSameEquipmentExchange(std::uintptr_t game_base, std::uintptr_t character, std::uint16_t recipe,
                               const InventorySlot& target, const InventorySlot& donor) {
    if (target.instance_id == donor.instance_id || target.item_id != donor.item_id ||
        target.subtype != donor.subtype || donor.quantity != 1 || target.bucket != donor.bucket ||
        target.equipped || donor.equipped) {
        return false;
    }
    const std::array donors{Donor(donor, donor.quantity)};
    return SendExchange(game_base, character, recipe, target, donors);
}

bool SendMaterialExchange(std::uintptr_t game_base, std::uintptr_t character, std::uint16_t recipe,
                          const InventorySlot& target, std::span<const StackUse> materials) {
    if (target.equipped != (target.bucket == 0xffff)) {
        return false;
    }
    std::vector<StagedDonor> donors;
    donors.reserve(materials.size());
    for (const auto& [slot, quantity] : materials) {
        if (slot.equipped || slot.lock_flag != 0 || slot.reserved || slot.customized || slot.subtype != 0 ||
            slot.item_id == target.item_id || slot.instance_id == target.instance_id ||
            quantity <= 0 || quantity > slot.quantity) {
            return false;
        }
        donors.push_back(Donor(slot, quantity));
    }
    return SendExchange(game_base, character, recipe, target, donors);
}

} // namespace bulk_refine
