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
    const bool smithy = SmithyCodeMatches();
    const bool recipe_table = RecipeTableAvailable(GetCurrentProcess(), game_base);
    game_base = 0;
    UnmapViewOfFile(image);
    return (smithy || Fail("The smithy or exchange code does not match.")) &&
        (recipe_table || Fail("The recipe code does not match. Refine to Max would be off."));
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
// memory. The old layout had the same function prefixes as 1.0.0.4090.
bool CheckExchangeLayout() {
    std::vector<std::uint8_t> image(0xd934c0 + 8);
    const auto base = reinterpret_cast<std::uintptr_t>(image.data());
    const auto put = [&](std::size_t rva, const auto& value) {
        std::memcpy(image.data() + rva, &value, sizeof value);
    };
    put(0x5c0060, std::array<std::uint8_t, 16>{
        0x40,0x55,0x53,0x56,0x57,0x41,0x54,0x41,0x56,0x41,0x57,0x48,0x8d,0xac,0x24,0x30});
    put(0x5bfd30, std::array<std::uint8_t, 8>{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c});
    put(0xd934c0, std::array<std::uint8_t, 8>{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74});
    constexpr std::pair<std::size_t, std::uint32_t> fields[]{
        {0x5bff75, 0x3a0}, {0x5bfee3, 0x3a8}, {0x5bfda3, 0x3b8}, {0x5bfe21, 0x3d8},
        {0x5bfe36, 0x3e0}, {0x5c01ca, 0x400}, {0x5c01ac, 0x404}, {0x5c0141, 0x405},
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
    const std::array materials{StackUse{{1001603, 9, 1, 12, 1328, 0, 0}, 5}};
    if (SendMaterialExchange(here, here, 14524, target, materials) ||
        RecipeTableAvailable(GetCurrentProcess(), here)) {
        return Fail("A materials request was allowed without the supported game code.");
    }
    return true;
}

bool CheckSettingsFile() {
    wchar_t folder[MAX_PATH]{};
    GetTempPathW(MAX_PATH, folder);
    const auto directory = std::wstring(folder) + L"BulkRefineTest" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(directory.c_str(), nullptr);
    const auto settings = directory + L"\\BulkRefine.ini";
    log_path = directory + L"\\BulkRefine.log";
    const bool off_without_file = MaxRefineTurnedOff();
    WritePrivateProfileStringW(L"BulkRefine", L"RefineToMax", L"0", settings.c_str());
    const bool off = MaxRefineTurnedOff();
    WritePrivateProfileStringW(L"BulkRefine", L"RefineToMax", L"1", settings.c_str());
    const bool off_when_on = MaxRefineTurnedOff();
    log_path.clear();
    DeleteFileW(settings.c_str());
    RemoveDirectoryW(directory.c_str());
    return !off_without_file && off && !off_when_on ? true : Fail("BulkRefine.ini was not followed.");
}

bool CheckStickShortcut() {
    using Press = StickShortcut::Action;
    StickShortcut press;
    if (press.Update(true, true, true, 1000) != Press::none || press.Update(true, true, true, 1400) != Press::none ||
        press.Progress(1400) <= 0 || press.Update(false, true, true, 1410) != Press::click) {
        return Fail("A short press of both sticks was not a click.");
    }
    if (press.Update(true, true, true, 2000) != Press::none || press.Update(true, true, true, 2500) != Press::hold ||
        press.Update(true, true, true, 3000) != Press::none || press.Update(false, true, true, 3010) != Press::none) {
        return Fail("Holding both sticks did not act exactly once.");
    }
    // A press that began in a panel must not act after the panel closes.
    if (press.Update(true, false, true, 4000) != Press::none || press.Update(true, true, true, 4900) != Press::none ||
        press.Update(false, true, true, 5000) != Press::none) {
        return Fail("A press that started in a panel was used.");
    }
    return press.Update(true, true, false, 6000) == Press::click && press.Update(false, true, false, 6100) == Press::none
        ? true : Fail("Without Refine to Max, both sticks should act at once.");
}

bool CheckMaterialsOffer() {
    std::array<std::byte, 0x300> smithy{};
    std::array<std::byte, 0x30> recipes{};
    std::array<std::byte, 0x40> ingredients{};
    const auto address = [](auto& bytes) { return reinterpret_cast<std::uintptr_t>(bytes.data()); };
    Put(smithy, target_offset, NativeItem{1002936, 6681, 3, 0, 1});
    Put(smithy, recipes_offset, NativeItemList{address(recipes), 2, 2});
    Put(recipes, 0, std::uint16_t{14534});
    Put(recipes, 0x18, std::uint16_t{14524});
    Put(recipes, 0x20, NativeItemList{address(ingredients), 2, 2});
    Put(ingredients, 0, std::uint16_t{1328});
    Put(ingredients, 8, std::int64_t{5});
    Put(ingredients, 0x20, std::uint16_t{1329});
    Put(ingredients, 0x28, std::int64_t{4});
    const SmithyItem item{1002936, 6681, 3, 1};
    LevelRecipe recipe{14524, 3, {{1328, 5}, {1329, 4}}};
    if (!OffersMaterials(address(smithy), item, recipe)) {
        return Fail("The smithy's materials recipe was not recognized.");
    }
    recipe.costs[0].quantity = 6;
    const bool wrong_cost = OffersMaterials(address(smithy), item, recipe);
    recipe.costs[0].quantity = 5;
    recipe.recipe = 14525;
    const bool wrong_recipe = OffersMaterials(address(smithy), item, recipe);
    recipe.recipe = 14524;
    const bool wrong_item = OffersMaterials(address(smithy), {1002936, 6681, 4, 1}, recipe);
    return wrong_cost || wrong_recipe || wrong_item ? Fail("A different materials recipe was accepted.") : true;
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
    return {{1, 2, root, 42}, PlanSmithyBatch(inventory, probe)};
}

// Plays controller and keyboard input through the real panel logic. The test
// smithy has no items, so each shortcut is told apart by its own notice.
void Press(HWND panel, WPARAM key) {
    SendMessageW(panel, WM_KEYDOWN, key, 0);
    if (IsWindow(panel)) {
        SendMessageW(panel, WM_KEYUP, key, 0);
    }
}

bool CheckInputRouting(const Upgrade& candidate, const ui::Upgrade& shown) {
    const auto opened = [](const Input& input, ULONGLONG now) -> std::wstring {
        Close(notice_window);
        HandlePanels(input, now);
        return notice_window ? ui::NoticeText(notice_window) : L"";
    };
    const std::wstring bulk = L"Could not read the inventory";
    const std::wstring max = L"Select an item to refine first";
    Input idle;
    idle.game_focused = true;
    Input both = idle;
    both.pad.shortcut = true;
    Input bulk_key = idle;
    bulk_key.bulk_key = true;
    Input max_key = idle;
    max_key.max_key = true;
    Input elsewhere = both;
    elsewhere.game_focused = false;

    max_refine_available = true;
    if (opened(both, 1000) != L"" || opened(both, 1300) != L"" || opened(idle, 1320) != bulk) {
        return Fail("Clicking both sticks did not open Bulk Refine on release.");
    }
    if (opened(both, 2000) != L"" || opened(both, 2500) != max || opened(both, 2600) != L"" ||
        opened(idle, 2700) != L"") {
        return Fail("Holding both sticks did not open only Refine to Max.");
    }
    if (opened(bulk_key, 3000) != bulk || opened(bulk_key, 3025) != L"" || opened(idle, 3050) != L"" ||
        opened(max_key, 3100) != max || opened(max_key, 3125) != L"" || opened(idle, 3150) != L"") {
        return Fail("F8 and F9 did not open their own panels once.");
    }
    if (opened(elsewhere, 4000) != L"" || opened(elsewhere, 4600) != L"" || opened(idle, 4700) != L"") {
        return Fail("The sticks acted while another window was in front.");
    }
    max_refine_available = false;
    if (opened(max_key, 5000) != L"" || opened(idle, 5025) != L"" || opened(both, 5100) != bulk ||
        opened(idle, 5700) != L"") {
        return Fail("With Refine to Max off, its shortcuts still acted.");
    }
    max_refine_available = true;
    Close(notice_window);

    // The sticks that opened the panel, and a held Cross, must not approve it.
    ShowUpgradePreview(candidate, shown);
    Input panel;
    panel.preview_focused = true;
    Input confirm = panel;
    confirm.pad.confirm = true;
    Input left = panel;
    left.pad.left = true;
    Input back = panel;
    back.pad.back = true;
    HandlePanels(confirm, 6000);
    if (!preview_window) {
        return Fail("A button held from before the panel opened approved it.");
    }
    HandlePanels(panel, 6025);
    HandlePanels(left, 6050);
    HandlePanels(left, 6075); // Holding the D-pad moves one level.
    HandlePanels(panel, 6100);
    HandlePanels(confirm, 6125);
    HandlePanels(confirm, 6500);
    HandlePanels(panel, 6525);
    if (!preview_window || upgrade) {
        return Fail("Cross closed the panel before it was released.");
    }
    HandlePanels(panel, 6525 + release_time);
    if (preview_window || !upgrade || upgrade->total != candidate.recipes.size() - 1) {
        return Fail("D-pad left and Cross did not approve one level lower.");
    }
    // Circle stops the run only after a hold.
    Input stop = idle;
    stop.pad.back = true;
    HandleStop(stop, 7000);
    HandleStop(idle, 7100);
    HandleStop(stop, 7200);
    HandleStop(stop, 7200 + stop_hold_time - 1);
    if (upgrade->stopping) {
        return Fail("A short press stopped the run.");
    }
    HandleStop(stop, 7200 + stop_hold_time);
    if (!upgrade->stopping) {
        return Fail("Holding Circle did not stop the run.");
    }
    EndRun(L"", L"");

    ShowUpgradePreview(candidate, shown);
    HandlePanels(panel, 8000);
    HandlePanels(back, 8025);
    HandlePanels(back, 8400);
    HandlePanels(panel, 8425);
    if (!preview_window) {
        return Fail("Circle closed the panel before it was released.");
    }
    HandlePanels(panel, 8425 + release_time);
    if (preview_window || upgrade || pending_upgrade) {
        return Fail("Circle did not cancel the panel.");
    }
    max_refine_available = false;
    return true;
}

// Key items live outside the bag, and only the item's own inventory counts.
bool CheckTargetInventory() {
    auto worn = InventorySlot{9, 1, 0xffff, 0, 6681, 3, 0};
    worn.equipped = true;
    const Holdings holdings{1, 2, {{7, 1, 4, 64, 6503, 4, 0}, {8, 1, 1, 5, 6763, 3, 0}}, {worn}};
    const auto* key_item = FindTarget(holdings, {7, 6503, 4, 1}, 4);
    if (!key_item || key_item->bucket != 4 || key_item->slot != 64 || FindTarget(holdings, {7, 6503, 4, 1}, 1)) {
        return Fail("A key item was not found in its own inventory.");
    }
    return FindTarget(holdings, {8, 6763, 3, 1}, 1) && FindTarget(holdings, {9, 6681, 3, 1}, 1) &&
        !FindTarget(holdings, {9, 6681, 4, 1}, 1) ? true : Fail("The selected item was matched wrongly.");
}

bool CheckUpgradeLifecycle() {
    const std::vector<LevelRecipe> recipes{
        {1, 3, {{10, 30}, {11, 20}}}, {2, 4, {{10, 40}, {11, 25}, {12, 3}, {13, 1}}},
        {3, 5, {{10, 50}, {11, 30}, {12, 5}, {13, 1}}}, {4, 6, {{10, 60}, {14, 9}}},
    };
    const Holdings holdings{1, 2, {{1, 200, 1, 0, 10, 0, 0}, {2, 90, 1, 1, 11, 0, 0}, {3, 12, 1, 2, 12, 0, 0},
                                   {4, 4, 1, 3, 13, 0, 0}, {5, 2, 1, 4, 14, 0, 0}}, {}};
    const Upgrade candidate{{1, 2, active_root, 42}, {1002936, 6681, 3, 1}, true,
                            {recipes.begin(), recipes.begin() + 3}, {1}, 1};
    const auto shown = DescribeUpgrade(candidate, recipes, holdings);
    if (AffordableLevels(recipes, holdings.slots) != 3 || shown.targets.size() != 3 ||
        shown.targets.back().level != 6 || shown.targets.back().materials.size() != 4 ||
        shown.targets.back().materials[0].uses != 120 ||
        shown.limit != L"+7 is out of reach: it needs 7 more Item #14.") {
        return Fail("The Refine to Max preview does not add up.");
    }

    ShowUpgradePreview(candidate, shown);
    const HWND first = preview_window;
    if (!first || IsWindowEnabled(timer_window) || PendingRun() == nullptr) {
        return Fail("The Refine to Max preview did not open.");
    }
    SendMessageW(first, WM_KEYUP, VK_RETURN, 0);
    SendMessageW(first, WM_KEYDOWN, VK_ESCAPE, 0);
    if (!preview_window) {
        return Fail("The panel closed while its key was still down.");
    }
    SendMessageW(first, WM_KEYUP, VK_ESCAPE, 0);
    if (preview_window || pending_upgrade || upgrade || IsWindow(first) || !IsWindowEnabled(timer_window)) {
        return Fail("Esc did not dismiss the Refine to Max preview cleanly.");
    }

    if (!CheckInputRouting(candidate, shown)) {
        return false;
    }

    auto sample = shown;
    sample.name = L"Demenissian Soldier's Large Shield";
    const wchar_t* names[]{L"Iron Ore", L"Copper Ore", L"Bloodstone", L"Abyss Artifact"};
    for (auto& target : sample.targets) {
        for (std::size_t index = 0; index < target.materials.size(); ++index) {
            target.materials[index].name = names[index];
        }
    }
    sample.limit = L"+7 is out of reach: it needs 7 more Aeserion's Scale.";
    ShowUpgradePreview(candidate, sample);
    Render(preview_window, L"upgrade");
    SendMessageW(preview_window, WM_KEYDOWN, VK_RIGHT, 0);
    ui::StepUpgrade(preview_window, -1);
    Render(preview_window, L"upgrade_lower");
    ClosePreview(true);
    if (preview_window || !upgrade || upgrade->total != 2 || upgrade->recipes.size() != 2 || !progress_window ||
        !IsWindowEnabled(timer_window)) {
        return Fail("Lowering the level did not start a two-level upgrade.");
    }
    UpdateProgress(0);
    Render(progress_window, L"upgrade_progress");
    // The test smithy has no item list, so a stop ends the run once settled.
    RequestStop(L"the test");
    upgrade->last_progress = GetTickCount64() - settle_time - 1;
    AdvanceUpgrade();
    if (upgrade || progress_window || !notice_window) {
        return Fail("Stopping Refine to Max did not end it with a notice.");
    }
    Close(notice_window);
    return true;
}

bool CheckPreviewLifecycle() {
    plugin_module = GetModuleHandleW(nullptr);
    timer_window = CreateWindowExW(0, L"STATIC", L"Smithy test", WS_OVERLAPPED,
                                    0, 0, 1920, 1080, nullptr, nullptr, plugin_module, nullptr);
    if (!timer_window) {
        return Fail("Could not create the owner window.");
    }
    std::array<std::byte, 0x300> smithy{};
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
    Press(first, VK_ESCAPE);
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

    if (!CheckUpgradeLifecycle()) {
        return false;
    }

    const HWND action = ui::CreateActionButton(plugin_module, timer_window, {L"Bulk Refine", L"F8"},
                                               [] { preview_requested = true; });
    if (!action || !(GetWindowLongPtrW(action, GWL_EXSTYLE) & WS_EX_NOACTIVATE)) {
        return Fail("The Bulk Refine button could take focus from the game.");
    }
    ui::SetActionButton(action, ui::Prompts::playstation);
    Render(action, L"button");
    const HWND hold_action = ui::CreateActionButton(plugin_module, timer_window, {L"Refine to Max", L"F9", true},
                                                    [] { upgrade_requested = true; });
    Render(hold_action, L"button_max_keyboard");
    ui::SetActionButton(hold_action, ui::Prompts::xbox, 0.6);
    Render(hold_action, L"button_max");
    SendMessageW(hold_action, WM_LBUTTONUP, 0, 0);
    ui::PlaceBottomLeft(action, timer_window);
    ui::PlaceBottomLeft(hold_action, timer_window, action);
    RECT left{};
    RECT right{};
    GetWindowRect(action, &left);
    GetWindowRect(hold_action, &right);
    if (!upgrade_requested || right.left <= left.right || right.top != left.top) {
        return Fail("The Refine to Max button does not work beside Bulk Refine.");
    }
    DestroyWindow(hold_action);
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
        bulk_refine::CheckExchangeRefusesUnsupportedBuild() && bulk_refine::CheckStickShortcut() &&
        bulk_refine::CheckSettingsFile() && bulk_refine::CheckTargetInventory() &&
        bulk_refine::CheckMaterialsOffer() && bulk_refine::CheckPreviewLifecycle()
        ? EXIT_SUCCESS : EXIT_FAILURE;
}
