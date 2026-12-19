#include "game_inventory.h"

#include <Psapi.h>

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
constexpr std::uint16_t character_bucket = 1;
constexpr std::size_t slot_size = 0xc8;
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

bool ReadSnapshot(HANDLE process, std::uintptr_t base, InventorySnapshot& snapshot) {
    std::uintptr_t actor_state = 0;
    std::uintptr_t manager = 0;
    std::uintptr_t user = 0;
    std::uintptr_t actor = 0;
    std::uintptr_t component = 0;
    std::uintptr_t inventory = 0;
    std::uintptr_t owner = 0;
    std::uintptr_t buckets = 0;
    std::uint32_t bucket_count = 0;
    if (!Read(process, base + actor_manager_rva, actor_state) ||
        !Read(process, actor_state + 0x30, manager) ||
        !Read(process, manager + 0x58, user) ||
        !Read(process, user + 0xd8, actor) ||
        !Read(process, actor + 0x68, component) ||
        !Read(process, component + 0xb8, inventory) ||
        !Read(process, inventory + 8, owner) || owner != actor ||
        !Read(process, inventory + 0x18, buckets) ||
        !Read(process, inventory + 0x20, bucket_count) ||
        bucket_count == 0 || bucket_count > max_buckets) {
        return false;
    }

    snapshot.character = actor;
    snapshot.bag = inventory;
    bool found = false;
    for (std::uint32_t index = 0; index < bucket_count; ++index) {
        std::uintptr_t bucket = 0;
        std::uint16_t bucket_id = 0;
        if (!Read(process, buckets + index * sizeof bucket, bucket) ||
            !Read(process, bucket + 0x10, bucket_id)) {
            return false;
        }
        if (bucket_id != character_bucket) {
            continue;
        }
        std::uintptr_t slots = 0;
        std::uint16_t slot_count = 0;
        if (found || !Read(process, bucket, slots) ||
            !Read(process, bucket + 0x08, slot_count) ||
            slot_count > max_slots_per_bucket || (slot_count != 0 && slots == 0)) {
            return false;
        }
        found = true;
        snapshot.slots.reserve(slot_count);
        for (std::uint16_t index_in_bucket = 0; index_in_bucket < slot_count; ++index_in_bucket) {
            std::array<std::byte, slot_size> bytes{};
            if (!Read(process, slots + slot_size * index_in_bucket, bytes)) {
                return false;
            }
            const auto item = Field<std::uint16_t>(bytes, 0x08);
            const auto quantity = Field<std::int64_t>(bytes, 0x10);
            if (item == empty_item_id || quantity <= 0) {
                continue;
            }
            snapshot.slots.push_back({
                Field<std::uint64_t>(bytes, 0x00),
                quantity,
                bucket_id,
                index_in_bucket,
                item,
                Field<std::uint16_t>(bytes, 0x0a),
                Field<std::uint8_t>(bytes, 0xa1),
                Customized(process, bytes),
            });
        }
    }
    return found;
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

} // namespace bulk_refine
