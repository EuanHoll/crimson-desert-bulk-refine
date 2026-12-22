#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <cstdint>
#include <span>
#include <vector>

namespace bulk_refine {

// The character's bag. Key items and shop gear have inventories of their own.
constexpr std::uint16_t character_bucket = 1;

struct InventorySlot {
    std::uint64_t instance_id;
    std::int64_t quantity;
    std::uint16_t bucket;
    std::uint16_t slot;
    std::uint16_t item_id;
    std::uint16_t subtype;
    std::uint8_t lock_flag;
    bool customized = false;
    bool equipped = false;
    // The game keeps this item out of recipes that use its inventory's contents.
    bool reserved = false;

    bool operator==(const InventorySlot&) const = default;
};

struct InventorySnapshot {
    std::uintptr_t character;
    std::uintptr_t bag;
    std::vector<InventorySlot> slots;

    bool operator==(const InventorySnapshot&) const = default;
};

// Everything a materials refinement can touch: the inventories the game may take
// materials from, in the requested order, and worn gear. A worn item has no
// inventory (bucket 0xffff) and its slot is the equipment slot.
struct Holdings {
    std::uintptr_t character;
    std::uintptr_t bag;
    std::vector<InventorySlot> slots;
    std::vector<InventorySlot> equipped;

    bool operator==(const Holdings&) const = default;
};

enum class Inspection {
    ready,
    unsupported_build,
    inventory_unavailable,
};

struct ImageCheck {
    DWORD version_ms{};
    DWORD version_ls{};
    std::uintptr_t base{};
    bool holder_matches{};
    bool actor_matches{};

    bool supported() const { return base && holder_matches && actor_matches; }
};

// The process handle needs query and VM read access. An exact version match
// allows read-only code checks. Both inventory signatures must also match.
ImageCheck CheckImage(HANDLE process);
Inspection InspectInventory(HANDLE process, InventorySnapshot& snapshot);
Inspection InspectHoldings(HANDLE process, std::span<const std::uint16_t> buckets, Holdings& holdings);

} // namespace bulk_refine
