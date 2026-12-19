#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <cstdint>
#include <vector>

namespace bulk_refine {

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

    bool operator==(const InventorySlot&) const = default;
};

struct InventorySnapshot {
    std::uintptr_t character;
    std::uintptr_t bag;
    std::vector<InventorySlot> slots;

    bool operator==(const InventorySnapshot&) const = default;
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

} // namespace bulk_refine
