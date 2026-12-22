#include "game_inventory.h"

#include <Psapi.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <string>
#include <utility>

namespace bulk_refine {
namespace {

constexpr std::uintptr_t actor_manager_rva = 0x70aa5b0;
constexpr std::uintptr_t actor_lookup_rva = 0x3c0eab;
constexpr std::uintptr_t holder_lookup_rva = 0x2456f10;
constexpr std::uintptr_t inventory_info_manager_rva = 0x70ab150;
// pa::InventoryInfoManager.
constexpr std::uintptr_t inventory_info_vtable_rva = 0x5e8e088;
constexpr std::size_t slot_size = 0xc8;
// Worn gear uses the same item layout, followed by its equipment slot.
constexpr std::uintptr_t equipment_vtable_rva = 0x5ba8648;
constexpr std::size_t equipped_item_size = 0xd0;
constexpr std::uint32_t max_equipped = 128;
constexpr std::size_t max_buckets = 128;
constexpr std::size_t max_slots_per_bucket = 4096;
constexpr std::uint16_t empty_item_id = 0xffff;

// Bag layout also documented by Seth's Private Storage Master (MIT).
// Steam 1.0.0.4090 (2.07.03, build 27471360). Both reads check the bag owner and must
// return the same slot snapshot.
constexpr std::array<std::uint8_t, 16> holder_lookup_prologue{
    0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b,
    0x41, 0x68, 0x48, 0x8b, 0xd9, 0x48, 0x8b, 0x0d,
};
constexpr std::array<std::uint8_t, 16> actor_lookup_instructions{
    0x48, 0x8b, 0x0d, 0xfe, 0x96, 0xce, 0x06, 0x48,
    0x8b, 0x49, 0x58, 0xe8, 0x75, 0x17, 0x8b, 0x00,
};

template <typename T>
bool Read(HANDLE process, std::uintptr_t address, T& value) {
    SIZE_T read = 0;
    return address != 0 &&
        ReadProcessMemory(process, reinterpret_cast<const void*>(address), &value, sizeof value, &read) &&
        read == sizeof value;
}

} // namespace

ImageCheck CheckImage(HANDLE process) {
    std::wstring path(32768, L'\0');
    DWORD length = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process, 0, path.data(), &length)) {
        return {};
    }
    path.resize(length);
    if (_wcsicmp(path.c_str() + path.find_last_of(L"\\/") + 1, L"CrimsonDesert.exe") != 0) {
        return {};
    }

    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    std::vector<std::byte> version(size);
    void* value = nullptr;
    UINT value_size = 0;
    if (size == 0 || !GetFileVersionInfoW(path.c_str(), 0, size, version.data()) ||
        !VerQueryValueW(version.data(), L"\\", &value, &value_size) || value_size < sizeof(VS_FIXEDFILEINFO)) {
        return {};
    }
    const auto* info = static_cast<const VS_FIXEDFILEINFO*>(value);
    if (info->dwSignature != VS_FFI_SIGNATURE) {
        return {};
    }
    ImageCheck check{info->dwFileVersionMS, info->dwFileVersionLS};
#ifdef BULK_REFINE_XBOX_DEBUG
    constexpr WORD revision = 4015;
#else
    constexpr WORD revision = 4090;
#endif
    if (check.version_ms != MAKELONG(0, 1) || check.version_ls != MAKELONG(revision, 0)) {
        return check;
    }

    HMODULE image = nullptr;
    DWORD required = 0;
    if (!EnumProcessModules(process, &image, sizeof image, &required) || required < sizeof image) {
        return check;
    }
    check.base = reinterpret_cast<std::uintptr_t>(image);
    std::array<std::uint8_t, holder_lookup_prologue.size()> holder_bytes{};
    std::array<std::uint8_t, actor_lookup_instructions.size()> actor_bytes{};
    check.holder_matches = Read(process, check.base + holder_lookup_rva, holder_bytes) &&
        holder_bytes == holder_lookup_prologue;
    check.actor_matches = Read(process, check.base + actor_lookup_rva, actor_bytes) &&
        actor_bytes == actor_lookup_instructions;
    return check;
}

namespace {

template <typename T>
T Field(const std::array<std::byte, slot_size>& bytes, std::size_t offset) {
    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof value);
    return value;
}

bool Customized(HANDLE process, const std::array<std::byte, slot_size>& bytes) {
    const auto socket_data = Field<std::uintptr_t>(bytes, 0x60);
    const auto socket_count = Field<std::uint32_t>(bytes, 0x68);
    const auto socket_capacity = Field<std::uint32_t>(bytes, 0x6c);
    const auto dye_count = Field<std::uint32_t>(bytes, 0x80);
    if (dye_count || socket_count > socket_capacity || socket_capacity > 5 ||
        (socket_count != 0 && socket_data == 0)) {
        return true;
    }
    for (std::uint32_t index = 0; index < socket_count; ++index) {
        std::uint16_t gear = 0;
        if (!Read(process, socket_data + 6 * index, gear) || gear != 0xffff) {
            return true;
        }
    }
    return false;
}

bool ConfirmCharacterBucket(HANDLE process, std::uintptr_t base) {
    std::uintptr_t manager = 0;
    std::uintptr_t vtable = 0;
    std::uintptr_t entries = 0;
    std::uintptr_t entry = 0;
    std::uintptr_t name_data = 0;
    std::array<char, 10> name{};
    // Since 2.06 each inventory key holds a 0x30-byte pair whose first half
    // points at the key's name record, and the record starts with the name pointer.
    return Read(process, base + inventory_info_manager_rva, manager) &&
        Read(process, manager, vtable) && vtable == base + inventory_info_vtable_rva &&
        Read(process, manager + 0x18, entries) && entries != 0 &&
        Read(process, entries + 0x30 * character_bucket + 8, entry) &&
        Read(process, entry, name_data) &&
        Read(process, name_data, name) && std::memcmp(name.data(), "Character", name.size()) == 0;
}

InventorySlot Slot(HANDLE process, const std::array<std::byte, slot_size>& bytes, std::uint16_t bucket,
                   std::uint16_t slot) {
    return {
        Field<std::uint64_t>(bytes, 0x00),
        Field<std::int64_t>(bytes, 0x10),
        bucket,
        slot,
        Field<std::uint16_t>(bytes, 0x08),
        Field<std::uint16_t>(bytes, 0x0a),
        Field<std::uint8_t>(bytes, 0xa1),
        Customized(process, bytes),
    };
}

struct ActorItems {
    std::uintptr_t actor;
    std::uintptr_t component;
    std::uintptr_t inventory;
    std::uintptr_t buckets;
    std::uint32_t bucket_count;
};

bool FindActorItems(HANDLE process, std::uintptr_t base, ActorItems& items) {
    std::uintptr_t actor_state = 0;
    std::uintptr_t manager = 0;
    std::uintptr_t user = 0;
    std::uintptr_t owner = 0;
    return Read(process, base + actor_manager_rva, actor_state) &&
        Read(process, actor_state + 0x30, manager) &&
        Read(process, manager + 0x58, user) &&
        Read(process, user + 0xd8, items.actor) &&
        Read(process, items.actor + 0x68, items.component) &&
        Read(process, items.component + 0xb8, items.inventory) &&
        Read(process, items.inventory + 8, owner) && owner == items.actor &&
        Read(process, items.inventory + 0x18, items.buckets) &&
        Read(process, items.inventory + 0x20, items.bucket_count) &&
        items.bucket_count != 0 && items.bucket_count <= max_buckets;
}

// Items the inventory lists as unavailable to recipes: 12 bytes each, ID first.
bool ReadReserved(HANDLE process, std::uintptr_t bucket, std::vector<std::uint16_t>& reserved) {
    std::uintptr_t items = 0;
    std::uint32_t count = 0;
    if (!Read(process, bucket + 0x20, items) || !Read(process, bucket + 0x28, count) ||
        count > max_slots_per_bucket || (count != 0 && items == 0)) {
        return false;
    }
    for (std::uint32_t index = 0; index < count; ++index) {
        std::uint16_t item = 0;
        if (!Read(process, items + 12 * index, item)) {
            return false;
        }
        reserved.push_back(item);
    }
    return true;
}

// Appends one inventory's occupied slots. `found` stays false when the
// character has no such inventory.
bool ReadBucket(HANDLE process, const ActorItems& items, std::uint16_t wanted, bool with_reserved,
                std::vector<InventorySlot>& result, bool& found) {
    found = false;
    for (std::uint32_t index = 0; index < items.bucket_count; ++index) {
        std::uintptr_t bucket = 0;
        std::uint16_t bucket_id = 0;
        if (!Read(process, items.buckets + index * sizeof bucket, bucket) ||
            !Read(process, bucket + 0x10, bucket_id)) {
            return false;
        }
        if (bucket_id != wanted) {
            continue;
        }
        std::uintptr_t slots = 0;
        std::uint16_t slot_count = 0;
        std::vector<std::uint16_t> reserved;
        if (found || !Read(process, bucket, slots) ||
            !Read(process, bucket + 0x08, slot_count) ||
            slot_count > max_slots_per_bucket || (slot_count != 0 && slots == 0) ||
            (with_reserved && !ReadReserved(process, bucket, reserved))) {
            return false;
        }
        found = true;
        result.reserve(result.size() + slot_count);
        for (std::uint16_t index_in_bucket = 0; index_in_bucket < slot_count; ++index_in_bucket) {
            std::array<std::byte, slot_size> bytes{};
            if (!Read(process, slots + slot_size * index_in_bucket, bytes)) {
                return false;
            }
            if (Field<std::uint16_t>(bytes, 0x08) == empty_item_id || Field<std::int64_t>(bytes, 0x10) <= 0) {
                continue;
            }
            auto slot = Slot(process, bytes, bucket_id, index_in_bucket);
            slot.reserved = std::ranges::find(reserved, slot.item_id) != reserved.end();
            result.push_back(slot);
        }
    }
    return true;
}

bool ReadSnapshot(HANDLE process, std::uintptr_t base, InventorySnapshot& snapshot) {
    ActorItems items{};
    bool found = false;
    if (!FindActorItems(process, base, items) ||
        !ReadBucket(process, items, character_bucket, false, snapshot.slots, found)) {
        return false;
    }
    snapshot.character = items.actor;
    snapshot.bag = items.inventory;
    return found;
}

bool ReadEquipped(HANDLE process, std::uintptr_t base, const ActorItems& items,
                  std::vector<InventorySlot>& equipped) {
    std::uintptr_t component = 0;
    std::uintptr_t vtable = 0;
    std::uintptr_t owner = 0;
    std::uintptr_t table = 0;
    std::uintptr_t entries = 0;
    std::uint32_t count = 0;
    if (!Read(process, items.component + 0x38, component) || !Read(process, component, vtable) ||
        vtable != base + equipment_vtable_rva || !Read(process, component + 8, owner) || owner != items.actor ||
        !Read(process, component + 0xa0, table) || !Read(process, table + 8, entries) ||
        !Read(process, table + 0x10, count) || count > max_equipped || (count != 0 && entries == 0)) {
        return false;
    }
    for (std::uint32_t index = 0; index < count; ++index) {
        std::array<std::byte, slot_size> bytes{};
        std::uint16_t slot = 0;
        const auto entry = entries + equipped_item_size * index;
        if (!Read(process, entry, bytes) || !Read(process, entry + slot_size, slot)) {
            return false;
        }
        if (Field<std::uint16_t>(bytes, 0x08) != empty_item_id && Field<std::int64_t>(bytes, 0x10) > 0) {
            equipped.push_back(Slot(process, bytes, 0xffff, slot));
            equipped.back().equipped = true;
        }
    }
    return true;
}

bool ReadHoldings(HANDLE process, std::uintptr_t base, std::span<const std::uint16_t> buckets, Holdings& holdings) {
    ActorItems items{};
    if (!FindActorItems(process, base, items)) {
        return false;
    }
    bool character_found = false;
    for (const auto bucket : buckets) {
        bool found = false;
        if (!ReadBucket(process, items, bucket, true, holdings.slots, found)) {
            return false;
        }
        character_found |= found && bucket == character_bucket;
    }
    holdings.character = items.actor;
    holdings.bag = items.inventory;
    return character_found && ReadEquipped(process, base, items, holdings.equipped);
}

} // namespace

Inspection InspectInventory(HANDLE process, InventorySnapshot& snapshot) {
    snapshot = {};
    const auto check = CheckImage(process);
    if (!check.supported()) {
        return Inspection::unsupported_build;
    }
    const auto base = check.base;
    InventorySnapshot first{};
    InventorySnapshot second{};
    if (!ConfirmCharacterBucket(process, base) || !ReadSnapshot(process, base, first) ||
        !ReadSnapshot(process, base, second) || first != second) {
        return Inspection::inventory_unavailable;
    }
    snapshot = std::move(first);
    return Inspection::ready;
}

Inspection InspectHoldings(HANDLE process, std::span<const std::uint16_t> buckets, Holdings& holdings) {
    holdings = {};
    const auto check = CheckImage(process);
    if (!check.supported()) {
        return Inspection::unsupported_build;
    }
    Holdings first{};
    Holdings second{};
    if (!ConfirmCharacterBucket(process, check.base) || !ReadHoldings(process, check.base, buckets, first) ||
        !ReadHoldings(process, check.base, buckets, second) || first != second) {
        return Inspection::inventory_unavailable;
    }
    holdings = std::move(first);
    return Inspection::ready;
}

} // namespace bulk_refine
