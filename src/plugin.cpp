#include "game_inventory.h"
#include "smithy.h"

#include <cwchar>

BOOL WINAPI DllMain(HMODULE module, DWORD reason, void*) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        wchar_t executable[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
        if (length > 0 && length < MAX_PATH) {
            if (const auto filename = std::wcsrchr(executable, L'\\');
                filename && _wcsicmp(filename + 1, L"CrimsonDesert.exe") == 0) {
                bulk_refine::InstallSmithyAction(module);
            }
        }
    }
    return TRUE;
}

// Explicit diagnostic entry point for native hosts. The loader does no work
// while holding the Windows loader lock.
extern "C" __declspec(dllexport) DWORD WINAPI BulkRefineInspectInventory(DWORD* occupied_slots) noexcept {
    if (!occupied_slots) {
        return ERROR_INVALID_PARAMETER;
    }

    *occupied_slots = 0;
    try {
        bulk_refine::InventorySnapshot snapshot{};
        switch (bulk_refine::InspectInventory(GetCurrentProcess(), snapshot)) {
        case bulk_refine::Inspection::ready:
            *occupied_slots = static_cast<DWORD>(snapshot.slots.size());
            return ERROR_SUCCESS;
        case bulk_refine::Inspection::unsupported_build:
            return ERROR_REVISION_MISMATCH;
        case bulk_refine::Inspection::inventory_unavailable:
            return ERROR_NOT_READY;
        }
    } catch (...) {
        return ERROR_UNHANDLED_EXCEPTION;
    }
    return ERROR_INVALID_DATA;
}
