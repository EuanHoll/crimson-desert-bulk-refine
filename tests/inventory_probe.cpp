#include "material_plan.h"
#include "recipe_table.h"

#include <cstdlib>
#include <cwchar>
#include <iostream>
#include <string_view>

namespace {

// Plans a materials refinement for one held item. Read-only.
int PrintUpgrade(HANDLE process, std::uint64_t instance) {
    using namespace bulk_refine;
    const auto base = CheckImage(process).base;
    if (!RecipeTableAvailable(process, base)) {
        std::cerr << "The recipe code does not match.\n";
        return EXIT_FAILURE;
    }
    // The bag, shop gear and key items: every home inventory for refinable gear.
    const std::uint16_t character[]{character_bucket, 3, 4};
    Holdings holdings{};
    if (InspectHoldings(process, character, holdings) != Inspection::ready) {
        std::cerr << "Inspection did not find stable holdings.\n";
        return EXIT_FAILURE;
    }
    for (const auto* list : {&holdings.equipped, &holdings.slots}) {
        for (const auto& slot : *list) {
            if (slot.instance_id != instance) {
                continue;
            }
            const auto recipes = ReadMaterialRecipes(process, base, slot.item_id, slot.subtype);
            const auto buckets = recipes && !recipes->empty()
                ? ReadMaterialBuckets(process, base, recipes->front().recipe) : std::nullopt;
            Holdings materials{};
            if (!buckets || InspectHoldings(process, *buckets, materials) != Inspection::ready) {
                std::cerr << "No materials recipes were found.\n";
                return EXIT_FAILURE;
            }
            std::cout << (slot.equipped ? "Equipped" : "Unworn") << " item " << slot.item_id << " (key "
                      << ReadItemKey(process, base, slot.item_id).value_or(0) << ") slot " << slot.bucket << "/" << slot.slot
                      << ", home inventory " << int{ReadHomeBucket(process, base, slot.item_id).value_or(0xffff)} << ", +"
                      << slot.subtype << ", customized " << slot.customized << ", can reach +"
                      << slot.subtype + AffordableLevels(*recipes, materials.slots) << "\nInventories:";
            for (const auto bucket : *buckets) {
                std::cout << ' ' << bucket;
            }
            for (const auto& recipe : *recipes) {
                std::cout << "\n+" << recipe.level + 1 << " (recipe " << recipe.recipe << "):";
                for (const auto& cost : recipe.costs) {
                    std::cout << ' ' << cost.quantity << "x" << cost.item;
                }
            }
            std::cout << '\n';
            return EXIT_SUCCESS;
        }
    }
    std::cerr << "The item was not found.\n";
    return EXIT_FAILURE;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 3 && std::wstring_view(argv[1]) == L"--module") {
        const HMODULE module = LoadLibraryW(argv[2]);
        if (!module) {
            std::cerr << "ASI load failed: " << GetLastError() << '\n';
            return EXIT_FAILURE;
        }
        using Inspect = DWORD (WINAPI*)(DWORD*);
        const auto inspect = reinterpret_cast<Inspect>(GetProcAddress(module, "BulkRefineInspectInventory"));
        DWORD occupied_slots = 1;
        const bool ok = inspect && inspect(&occupied_slots) == ERROR_REVISION_MISMATCH &&
            occupied_slots == 0;
        FreeLibrary(module);
        return ok ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    bulk_refine::InventorySnapshot snapshot{};
    if (argc == 1) {
        return bulk_refine::InspectInventory(GetCurrentProcess(), snapshot) ==
                bulk_refine::Inspection::unsupported_build &&
                snapshot.slots.empty() ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    wchar_t* end = nullptr;
    const DWORD pid = std::wcstoul(argv[1], &end, 10);
    const bool plan = argc == 4 && std::wstring_view(argv[2]) == L"--upgrade";
    if ((argc != 2 && argc != 3 && !plan) || pid == 0 || *end != L'\0') {
        return EXIT_FAILURE;
    }
    const HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!process) {
        std::cerr << "OpenProcess failed: " << GetLastError() << '\n';
        return EXIT_FAILURE;
    }
    if (plan) {
        const int result = PrintUpgrade(process, std::wcstoull(argv[3], nullptr, 10));
        CloseHandle(process);
        return result;
    }
    const auto status = bulk_refine::InspectInventory(process, snapshot);
    CloseHandle(process);
    if (status != bulk_refine::Inspection::ready) {
        std::cerr << "Inspection did not find a stable inventory: " << static_cast<int>(status) << '\n';
        return EXIT_FAILURE;
    }
    if (argc == 3) {
        // List every copy of one item type in bag order.
        const auto item = static_cast<std::uint16_t>(std::wcstoul(argv[2], nullptr, 10));
        for (const auto& slot : snapshot.slots) {
            if (slot.item_id == item) {
                std::cout << slot.instance_id << " +" << slot.subtype << " qty " << slot.quantity
                          << " lock " << int{slot.lock_flag} << " customized " << slot.customized << '\n';
            }
        }
        return EXIT_SUCCESS;
    }
    std::size_t locked = 0;
    for (const auto& slot : snapshot.slots) {
        locked += slot.lock_flag != 0;
    }
    std::cout << "Character inventory: " << snapshot.slots.size() << " occupied slots, "
              << locked << " locked slots\n";
}
