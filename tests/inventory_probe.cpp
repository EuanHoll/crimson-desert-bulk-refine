#include "game_inventory.h"

#include <cstdlib>
#include <cwchar>
#include <iostream>
#include <string_view>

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
    if ((argc != 2 && argc != 3) || pid == 0 || *end != L'\0') {
        return EXIT_FAILURE;
    }
    const HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!process) {
        std::cerr << "OpenProcess failed: " << GetLastError() << '\n';
        return EXIT_FAILURE;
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
