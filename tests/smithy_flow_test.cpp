// Exercise the smithy controller and overlay panels on an invisible owner window.
// Pass --render <folder> to also save the preview, button, progress and notice
// panels as bitmaps for a visual check.
#include "../src/smithy.cpp"

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>

namespace bulk_refine {
namespace {

std::wstring render_folder;

template <std::size_t size, typename T>
void Put(std::array<std::byte, size>& bytes, std::size_t offset, T value) {
    std::memcpy(bytes.data() + offset, &value, sizeof value);
}

bool Fail(const char* message) {
    std::cerr << message << '\n';
    return false;
}

// Map the installed executable as data at its image offsets. Never run its
// entry point, resolve imports, install hooks or send an exchange.
bool CheckSmithyCode(const wchar_t* path) {
    const HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return Fail("Could not open the game executable.");
    }
    const HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY | SEC_IMAGE_NO_EXECUTE, 0, 0, nullptr);
    CloseHandle(file);
    if (!mapping) {
        return Fail("Could not create an image mapping.");
    }
    const auto image = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(mapping);
    if (!image) {
        return Fail("Could not map the game executable.");
    }
    game_base = reinterpret_cast<std::uintptr_t>(image);
    const bool matches = SmithyCodeMatches();
    game_base = 0;
    UnmapViewOfFile(image);
    return matches || Fail("The smithy or exchange code does not match.");
}

void Render(HWND panel, const wchar_t* name) {
    if (render_folder.empty() || !panel) {
        return;
    }
    RECT client{};
    GetClientRect(panel, &client);
    const HDC screen = GetDC(nullptr);
    const HDC memory = CreateCompatibleDC(screen);
    BITMAPINFO info{{sizeof(BITMAPINFOHEADER), client.right, -client.bottom, 1, 32, BI_RGB}};
    void* pixels = nullptr;
    const HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    const auto old = SelectObject(memory, bitmap);
    SendMessageW(panel, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(memory), PRF_CLIENT);
    GdiFlush();
    const DWORD bytes = static_cast<DWORD>(client.right * client.bottom * 4);
    BITMAPFILEHEADER file{0x4d42, sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + bytes, 0, 0,
                          sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)};
    std::ofstream out(render_folder + L"\\" + name + L".bmp", std::ios::binary);
    out.write(reinterpret_cast<const char*>(&file), sizeof file);
    out.write(reinterpret_cast<const char*>(&info.bmiHeader), sizeof info.bmiHeader);
    out.write(static_cast<const char*>(pixels), bytes);
    SelectObject(memory, old);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
}

bool CheckRecipeAndDialog() {
    std::array<std::byte, 0x18> recipe{};
    std::array<std::byte, 0x20> ingredient{};
    Put(recipe, 8, NativeItemList{reinterpret_cast<std::uintptr_t>(ingredient.data()), 1, 1});
    Put(ingredient, 0, std::uint16_t{6494});
    Put(ingredient, 8, std::uint64_t{1});
    Put(ingredient, 0x18, std::uint16_t{1});
    const NativeItemList recipes{reinterpret_cast<std::uintptr_t>(recipe.data()), 1, 1};
    const SmithyItem target{1001528, 6494, 1, 1};
    if (!IsSameEquipmentRecipe(recipes, 0, target)) {
        return Fail("Same Equipment recipe was not recognized.");
    }
    Put(ingredient, 0, std::uint16_t{1323});
    if (IsSameEquipmentRecipe(recipes, 0, target)) {
        return Fail("A different ingredient passed as Same Equipment.");
    }

    std::array<std::byte, 0x230> smithy{};
    std::array<std::byte, 0x30> dialog{};
    const auto root = reinterpret_cast<std::uintptr_t>(smithy.data());
    Put(smithy, dialog_offset, reinterpret_cast<std::uintptr_t>(dialog.data()));
    Put(dialog, 0, game_base + vtables_begin + 0x100);
    Put(dialog, 0x28, root);
    Put(dialog, 8, root);
    if (!NativeDialogOpen(root)) {
        return Fail("An open native dialog was missed.");
    }
    Put(dialog, 8, std::uintptr_t{0});
    return NativeDialogOpen(root) ? Fail("A dismissed native dialog was treated as open.") : true;
}

// Only the bytes checked by ExchangeRequestAvailable, in non-executable
// memory. The old layout had the same function prefixes as 1.0.0.4014.
bool CheckExchangeLayout() {
    std::vector<std::uint8_t> image(0xd92cc0 + 8);
    const auto base = reinterpret_cast<std::uintptr_t>(image.data());
    const auto put = [&](std::size_t rva, const auto& value) {
        std::memcpy(image.data() + rva, &value, sizeof value);
    };
    put(0x5bfdf0, std::array<std::uint8_t, 16>{
        0x40,0x55,0x53,0x56,0x57,0x41,0x54,0x41,0x56,0x41,0x57,0x48,0x8d,0xac,0x24,0x30});
    put(0x5bfac0, std::array<std::uint8_t, 8>{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c});
    put(0xd92cc0, std::array<std::uint8_t, 8>{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74});
    constexpr std::pair<std::size_t, std::uint32_t> fields[]{
        {0x5bfd05, 0x3a0}, {0x5bfc73, 0x3a8}, {0x5bfb33, 0x3b8}, {0x5bfbb1, 0x3d8},
        {0x5bfbc6, 0x3e0}, {0x5bff5a, 0x400}, {0x5bff3c, 0x404}, {0x5bfed1, 0x405},
    };
    for (const auto& [rva, offset] : fields) {
        put(rva, offset);
    }
    if (!ExchangeRequestAvailable(base)) {
        return Fail("The supported exchange layout was rejected.");
    }
    for (const auto& [rva, offset] : fields) {
        put(rva, offset - 8);
        if (ExchangeRequestAvailable(base)) {
            return Fail("A stale exchange field passed the layout check.");
        }
        put(rva, offset);
    }
    return true;
}

// Without the supported game code in this process, no exchange request is sent.
bool CheckExchangeRefusesUnsupportedBuild() {
    const InventorySlot target{1001601, 1, 1, 10, 6494, 0, 0};
    const InventorySlot donor{1001602, 1, 1, 11, 6494, 0, 0};
    const auto here = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if (ExchangeRequestAvailable(0) || ExchangeRequestAvailable(here) ||
        SendSameEquipmentExchange(here, here, 18742, target, donor)) {
        return Fail("An exchange request was allowed without the supported game code.");
    }
    return true;
}

Batch SampleBatch(std::uintptr_t root) {
    // Two +0 copies, a +1 copy and a pair of +2 copies of other equipment.
    InventorySnapshot inventory{1, 2, {
        {1001601, 1, 1, 10, 6494, 0, 0}, {1001602, 1, 1, 11, 6494, 0, 0}, {1001528, 1, 1, 12, 6494, 1, 0},
        {1001429, 1, 1, 13, 6698, 2, 0}, {1001396, 1, 1, 14, 6698, 2, 0},
    }};
    const DonorProbe probe = [&inventory](std::uint16_t item, const EquipmentCopy& target) -> std::optional<std::uint64_t> {
        for (const auto& slot : inventory.slots) {
            if (slot.item_id == item && slot.subtype == target.level && slot.instance_id != target.id) {
                return slot.instance_id;
            }
        }
        return std::nullopt;
    };
    return {1, 2, root, 42, PlanSmithyBatch(inventory, probe)};
}

bool CheckPreviewLifecycle() {
    plugin_module = GetModuleHandleW(nullptr);
    timer_window = CreateWindowExW(0, L"STATIC", L"Smithy test", WS_OVERLAPPED,
                                    0, 0, 1920, 1080, nullptr, nullptr, plugin_module, nullptr);
    if (!timer_window) {
        return Fail("Could not create the owner window.");
    }
    std::array<std::byte, 0x230> smithy{};
    active_root = reinterpret_cast<std::uintptr_t>(smithy.data());
    Put(smithy, 0, game_base + smithy_vtable);
    Put(smithy, stage_offset, std::uint64_t{42});

    const auto candidate = SampleBatch(active_root);
    if (candidate.entries.size() != 2 || PreviewMerges(candidate.entries).size() != 2 ||
        PreviewMerges(candidate.entries)[0].inputs.size() != 3) {
        return Fail("The preview does not group each item's consumed copies.");
    }

    ShowBatchPreview(candidate);
    const HWND first = preview_window;
    if (!first || IsWindowEnabled(timer_window)) {
        return Fail("The preview did not open over a disabled game window.");
    }
    Render(first, L"preview");
    SendMessageW(first, WM_KEYDOWN, VK_ESCAPE, 0);
    if (preview_window || pending_preview || batch || IsWindow(first) || !IsWindowEnabled(timer_window)) {
        return Fail("Esc did not dismiss the preview cleanly.");
    }

    ShowBatchPreview(candidate);
    const HWND second = preview_window;
    ClosePreview(true);
    if (preview_window || IsWindow(second) || !batch || batch->total != 3 || !progress_window ||
        !IsWindowEnabled(timer_window)) {
        return Fail("Approving the preview did not start a three-step batch.");
    }
    UpdateProgress(0.4);
    Render(progress_window, L"progress");
    RequestStop(L"the test");
    if (batch || progress_window || !notice_window) {
        return Fail("Stopping between refinements did not end the batch with a notice.");
    }
    Render(notice_window, L"notice");
    SendMessageW(notice_window, WM_TIMER, 1, 0);
    if (IsWindow(notice_window)) {
        return Fail("The notice did not dismiss itself.");
    }

    const HWND action = ui::CreateActionButton(plugin_module, timer_window, [] { preview_requested = true; });
    if (!action || !(GetWindowLongPtrW(action, GWL_EXSTYLE) & WS_EX_NOACTIVATE)) {
        return Fail("The Bulk Refine button could take focus from the game.");
    }
    ui::SetActionPrompts(action, ui::Prompts::playstation);
    Render(action, L"button");
    SendMessageW(action, WM_LBUTTONUP, 0, 0);
    if (!preview_requested) {
        return Fail("Clicking Bulk Refine did not request a preview.");
    }
    DestroyWindow(action);
    DestroyWindow(timer_window);
    return true;
}

} // namespace
} // namespace bulk_refine

int wmain(int argc, wchar_t** argv) {
    if (argc == 3 && std::wstring_view(argv[1]) == L"--check-smithy") {
        return bulk_refine::CheckSmithyCode(argv[2]) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 3 && std::wstring(argv[1]) == L"--render") {
        bulk_refine::render_folder = argv[2];
    }
    return bulk_refine::CheckRecipeAndDialog() && bulk_refine::CheckExchangeLayout() &&
        bulk_refine::CheckExchangeRefusesUnsupportedBuild() && bulk_refine::CheckPreviewLifecycle()
        ? EXIT_SUCCESS : EXIT_FAILURE;
}
