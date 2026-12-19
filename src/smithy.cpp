#include "smithy.h"
#include "exchange_request.h"
#include "smithy_offer.h"
#include "playstation_input.h"
#include "overlay.h"

#include <MinHook.h>
#include <Xinput.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace bulk_refine {
namespace {

// Steam 1.0.0.4090 (2.07.03, build 27471360). RTTI: pa::uiCommonScript::UIGamePlayControlRootItemEnchant,
// UIGamePlayControlCommon_ItemList and UIGamePlayControlCommon_TabBar.
constexpr std::uintptr_t smithy_vtable = 0x5cd3ad8;
constexpr std::uintptr_t inventory_vtable = 0x5ca1ac8;
constexpr std::uintptr_t tabs_vtable = 0x5c78d70;
// The read-only section that holds the game's class vtables.
constexpr std::uintptr_t vtables_begin = 0x57f9000;
constexpr std::uintptr_t vtables_end = 0x6cfe000;

constexpr std::uintptr_t stage_offset = 0x128;
constexpr std::uintptr_t dialog_offset = 0x210;
constexpr std::uintptr_t recipes_offset = 0x218;
constexpr std::uintptr_t available_offset = 0x238;
constexpr std::uintptr_t requirements_offset = 0x258;
constexpr std::uintptr_t recipe_index_offset = 0x268;
constexpr std::uintptr_t recipe_tab_offset = 0x26c;
constexpr std::uintptr_t target_offset = 0x270;
constexpr std::uintptr_t screen_offset = 0x4cc;
constexpr std::uintptr_t quick_refine_widget_offset = 0x178;
constexpr std::uintptr_t widget_ready_offset = 0x215;
constexpr std::uintptr_t inventory_widget_offset = 0x1a0;
constexpr std::uintptr_t inventory_tabs_offset = 0x1a8;
constexpr std::uintptr_t recipe_tabs_offset = 0x1c0;
constexpr std::uintptr_t active_row_offset = 0x24c;
constexpr std::uintptr_t full_inventory_offset = 0x1b8;
// The smithy writes (inventory tab == 0) here when the inventory tab changes.
constexpr std::uintptr_t equipped_only_offset = 0x234;
constexpr std::uintptr_t scroll_to_row_rva = 0xeaa450;
constexpr std::uintptr_t lookup_row_rva = 0xea8e40;
constexpr std::uintptr_t select_tab_rva = 0x10c8d20;
constexpr std::uintptr_t activate_row_rva = 0x116eac0;
constexpr std::uintptr_t select_row_rva = 0x1309c70;
constexpr std::uintptr_t toggle_material_pane_rva = 0x130e0e0;
// A batch that cannot take its next step for this long stops.
constexpr ULONGLONG stall_timeout = 60'000;
// The gap between attempts while a batch waits.
constexpr ULONGLONG retry_interval = 250;
// The smithy refreshes its recipes within a few frames of a selection. A
// step still without Same Equipment after this long cannot be merged.
constexpr ULONGLONG unoffered_timeout = 1500;
// The exchange request has no scene; the game applies it within a few frames.
constexpr ULONGLONG receipt_timeout = 5000;
constexpr ULONGLONG stop_hold_time = 900;

using Selection = void (*)(std::uintptr_t, std::uintptr_t, std::uint8_t, std::uintptr_t, std::uint32_t);
using TabChanged = void (*)(std::uintptr_t, std::uintptr_t, std::uint8_t, std::uint32_t,
                            std::uint32_t, std::uintptr_t);
using Action = void (*)(std::uintptr_t);
using LookupRow = std::uintptr_t (*)(std::uintptr_t, std::uint32_t);
using ScrollToRow = bool (*)(std::uintptr_t, std::uint32_t, bool);
using SelectTab = void (*)(std::uintptr_t, std::uint32_t, bool, bool, bool);
using ActivateRow = void (*)(std::uintptr_t, std::uintptr_t, std::uint32_t);
using SelectRow = void (*)(std::uintptr_t, std::uintptr_t, std::uint32_t);

Selection original_selection = nullptr;
TabChanged original_tab_changed = nullptr;
std::uintptr_t game_base = 0;
HMODULE plugin_module = nullptr;
std::wstring log_path;

struct NativeItemList {
    std::uintptr_t items;
    std::uint32_t count;
    std::uint32_t capacity;
};

struct NativeItem {
    std::uint64_t instance_id;
    std::uint16_t item_id;
    std::uint16_t level;
    std::uint32_t unknown;
    std::int64_t quantity;
};
static_assert(sizeof(NativeItem) == 24);

// An exchange request sent for the current step, waiting for its receipt.
struct PendingResult {
    InventorySnapshot inventory;
    ULONGLONG started;
};

struct Batch {
    std::uintptr_t character;
    std::uintptr_t bag;
    std::uintptr_t root;
    std::uint64_t stage;
    std::vector<BatchEntry> entries;
    std::size_t next = 0;
    ULONGLONG last_progress = 0;
    std::size_t total = 0;
    std::size_t done = 0;
    bool stopping = false;
    const wchar_t* waiting = L"the smithy did not respond";
    // A waiting batch retries at this pace, not on every timer tick, since
    // each attempt reselects rows and tabs in the game's menu.
    ULONGLONG retry_at = 0;
    // When the smithy first showed the current step without Same Equipment.
    ULONGLONG unoffered_since = 0;
};

struct InventoryRow {
    std::uint32_t row;
    SmithyItem item;
};

struct SmithyView {
    SmithyItem target;
    std::uint32_t recipe_tab;
    bool equipped_only;
    bool material_pane;
};

struct EquipmentLabel {
    std::uint16_t item;
    const wchar_t* name;
};

constexpr EquipmentLabel labels[] {
#include "equipment_names.inc"
};
// A window timer keeps input and modal operations on the native smithy thread.
thread_local std::uintptr_t active_root = 0;
thread_local HWND timer_window = nullptr;
thread_local UINT_PTR timer_id = 0;
thread_local bool hotkey_held = false;
thread_local bool preview_requested = false;
thread_local ULONGLONG stop_held_since = 0;
thread_local std::optional<PendingResult> observing;

thread_local HWND action_button = nullptr;
thread_local HWND preview_window = nullptr;
thread_local HWND progress_window = nullptr;
thread_local HWND notice_window = nullptr;
thread_local std::optional<Batch> batch;
thread_local ui::Prompts prompts = ui::Prompts::keyboard;
thread_local ULONGLONG prompts_checked = 0;

template <typename T>
bool Read(std::uintptr_t address, T& value) {
    SIZE_T bytes = 0;
    return address && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
                                        &value, sizeof value, &bytes) && bytes == sizeof value;
}

SmithyItem Item(const NativeItem& item) {
    return {item.instance_id, item.item_id, item.level, item.quantity};
}

void Note(const wchar_t* message) {
    OutputDebugStringW(message);
    if (log_path.empty()) {
        return;
    }
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t clock[16]{};
    swprintf_s(clock, L"%02u:%02u:%02u.%03u ", time.wHour, time.wMinute, time.wSecond, time.wMilliseconds);
    const std::wstring stamped = clock + std::wstring(message);
    std::string line(stamped.size() * 4 + 1, '\0');
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, stamped.c_str(), -1, line.data(),
                                          static_cast<int>(line.size()), nullptr, nullptr);
    if (bytes <= 1) {
        return;
    }
    const HANDLE log = CreateFileW(log_path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(log, line.data(), static_cast<DWORD>(bytes - 1), &written, nullptr);
        CloseHandle(log);
    }
}

bool GameFocused() {
    DWORD process = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &process);
    return process == GetCurrentProcessId();
}

// Windows can briefly report no foreground window while the game changes
// screens. Only another application in front, or a minimized game, pauses a
// running batch.
bool BatchMayRun() {
    const HWND foreground = GetForegroundWindow();
    return (!foreground || GameFocused()) && timer_window && !IsIconic(timer_window);
}

ControllerButtons ReadController() {
    constexpr WORD both_stick_clicks = XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB;
    ControllerButtons buttons = ReadPlayStationButtons();
    for (DWORD index = 0; index < XUSER_MAX_COUNT; ++index) {
        XINPUT_STATE state{};
        if (XInputGetState(index, &state) == ERROR_SUCCESS) {
            const auto current = state.Gamepad.wButtons;
            buttons.shortcut |= (current & both_stick_clicks) == both_stick_clicks;
            buttons.confirm |= (current & XINPUT_GAMEPAD_A) != 0;
            buttons.back |= (current & XINPUT_GAMEPAD_B) != 0;
            buttons.up |= (current & XINPUT_GAMEPAD_DPAD_UP) != 0;
            buttons.down |= (current & XINPUT_GAMEPAD_DPAD_DOWN) != 0;
        }
    }
    return buttons;
}

bool IsSmithy(std::uintptr_t root) {
    std::uintptr_t vtable = 0;
    return Read(root, vtable) && vtable == game_base + smithy_vtable;
}

std::uint64_t SmithyStage(std::uintptr_t root) {
    std::uint64_t stage = 0;
    return IsSmithy(root) && Read(root + stage_offset, stage) ? stage : 0;
}

bool HasSmithyStage(std::uintptr_t root) {
    return SmithyStage(root) != 0;
}

bool NativeDialogOpen(std::uintptr_t root) {
    std::uintptr_t dialog = 0;
    std::uintptr_t vtable = 0;
    std::uintptr_t owner = 0;
    std::uintptr_t component = 0;
    if (!Read(root + dialog_offset, dialog)) {
        return true;
    }
    // Any live game dialog owned by the smithy (Quick Refine, the refine
    // prompt). The Quick Refine class has no RTTI name to pin across builds,
    // so accept any vtable in the game's class tables. A dismissed dialog can
    // leave its old address in the smithy, so the owner and component must
    // still be live.
    return dialog && Read(dialog, vtable) &&
        vtable >= game_base + vtables_begin && vtable < game_base + vtables_end &&
        Read(dialog + 0x28, owner) && owner == root &&
        Read(dialog + 8, component) && component != 0;
}

std::uintptr_t InventoryWidget(std::uintptr_t root) {
    std::uintptr_t widget = 0;
    std::uintptr_t vtable = 0;
    std::uintptr_t owner = 0;
    return HasSmithyStage(root) && Read(root + inventory_widget_offset, widget) &&
        Read(widget, vtable) && vtable == game_base + inventory_vtable &&
        Read(widget + 0x28, owner) && owner == root ? widget : 0;
}

bool CanReadNativeFunction(std::uintptr_t rva, const std::array<std::uint8_t, 8>& prefix) {
    std::array<std::uint8_t, 8> bytes{};
    return Read(game_base + rva, bytes) && bytes == prefix;
}

bool ChangeTab(std::uintptr_t root, std::uintptr_t offset, std::uint32_t index) {
    std::uintptr_t tabs = 0;
    std::uintptr_t vtable = 0;
    std::uintptr_t owner = 0;
    std::uint32_t count = 0;
    if (!HasSmithyStage(root) || !Read(root + offset, tabs) ||
        !Read(tabs, vtable) || vtable != game_base + tabs_vtable ||
        !Read(tabs + 0x28, owner) || owner != root ||
        !Read(tabs + 0xd0, count) || index >= count) {
        return false;
    }
    // The tab dispatcher also takes a fifth flag on the stack. Match the
    // game's programmatic tab changes, which explicitly clear it.
    reinterpret_cast<SelectTab>(game_base + select_tab_rva)(tabs, index, false, true, false);
    return true;
}

bool EnsureInventory(std::uintptr_t root) {
    const auto widget = InventoryWidget(root);
    std::uint8_t material_pane = 0;
    std::uint8_t equipped_only = 0;
    if (!widget || !Read(root + screen_offset, material_pane) || material_pane > 1 ||
        !Read(widget + equipped_only_offset, equipped_only) || equipped_only > 1) {
        return false;
    }
    if (material_pane) {
        reinterpret_cast<Action>(game_base + toggle_material_pane_rva)(root);
    }
    if (equipped_only && !ChangeTab(root, inventory_tabs_offset, 1)) {
        return false;
    }
    return Read(root + screen_offset, material_pane) && material_pane == 0 &&
        Read(widget + equipped_only_offset, equipped_only) && equipped_only == 0;
}

bool IsSameEquipmentRecipe(const NativeItemList& recipes, std::uint32_t index, const SmithyItem& item) {
    NativeItemList ingredients{};
    std::uint16_t type = 0;
    std::uint64_t quantity = 0;
    std::uint64_t alternate_quantity = 0;
    std::uint16_t level = 0;
    const auto entry = recipes.items + 0x18 * index;
    return recipes.items && index < recipes.count && recipes.count <= recipes.capacity &&
        Read(entry + 8, ingredients) && ingredients.items && ingredients.count == 1 &&
        ingredients.capacity >= ingredients.count && Read(ingredients.items, type) &&
        Read(ingredients.items + 8, quantity) && Read(ingredients.items + 0x10, alternate_quantity) &&
        Read(ingredients.items + 0x18, level) &&
        IsSingleDuplicateIngredient(item, type, level, quantity, alternate_quantity);
}

bool SelectSameEquipment(std::uintptr_t root, const SmithyItem& item) {
    NativeItemList recipes{};
    if (!Read(root + recipes_offset, recipes) || recipes.count > 3) {
        return false;
    }
    for (std::uint32_t index = 0; index < recipes.count; ++index) {
        if (!IsSameEquipmentRecipe(recipes, index, item)) {
            continue;
        }
        // The game only renders the physical recipe tabs present for this item.
        // Use the same tab dispatcher as the smithy and verify its resolved index.
        std::uint32_t active = UINT32_MAX;
        if (Read(root + recipe_index_offset, active) && active == index) {
            return true;
        }
        for (const auto tab : std::array<std::uint32_t, 3>{1, 0, 2}) {
            if (ChangeTab(root, recipe_tabs_offset, tab) &&
                Read(root + recipe_index_offset, active) && active == index) {
                return true;
            }
        }
        return false;
    }
    return false;
}

bool NativeQuickRefineReady(std::uintptr_t root) {
    std::uintptr_t widget = 0;
    std::uint8_t ready = 0;
    return IsSmithy(root) && Read(root + quick_refine_widget_offset, widget) && widget != 0 &&
        Read(widget + widget_ready_offset, ready) && ready == 1;
}

std::optional<SmithyItem> ModelItem(std::uintptr_t model) {
    std::uintptr_t components = 0;
    NativeItem item{};
    if (!Read(model + 0xe0, components) || !components) {
        return std::nullopt;
    }
    if (!Read(components + 0x8c0, item) || item.item_id == 0xffff || item.quantity <= 0) {
        if (!Read(components + 0x618, item)) {
            return std::nullopt;
        }
    }
    if (item.item_id == 0xffff || item.instance_id == 0 || item.quantity != 1) {
        return std::nullopt;
    }
    return Item(item);
}

std::optional<SmithyOffer> ReadOffer(std::uintptr_t root, std::uintptr_t donor_offset) {
    if (!IsSmithy(root)) {
        return std::nullopt;
    }
    std::uint64_t stage = 0;
    std::array<std::uint8_t, 3> screen{};
    NativeItemList donors{};
    NativeItemList requirements{};
    NativeItemList recipes{};
    std::uint32_t recipe_index = UINT32_MAX;
    NativeItem target{};
    NativeItem donor{};
    if (!Read(root + stage_offset, stage) || stage == 0 ||
        !Read(root + screen_offset, screen) || screen[0] != 0 || screen[1] != 0 ||
        !Read(root + donor_offset, donors) || donors.count != 1 || donors.capacity < donors.count ||
        !Read(root + requirements_offset, requirements) || requirements.count != 0 ||
        !Read(root + target_offset, target) || !Read(donors.items, donor) ||
        !Read(root + recipes_offset, recipes) || !Read(root + recipe_index_offset, recipe_index) ||
        !IsSameEquipmentRecipe(recipes, recipe_index, Item(target))) {
        return std::nullopt;
    }
    return SmithyOffer{stage,
        Item(target), Item(donor)};
}

std::optional<std::vector<InventoryRow>> ReadNativeRows(std::uintptr_t root, bool equipped_only) {
    const auto widget = InventoryWidget(root);
    NativeItemList rows{};
    std::uint32_t row_count = 0;
    std::uint8_t filter = 0xff;
    if (!widget || !Read(widget + equipped_only_offset, filter) ||
        filter != static_cast<std::uint8_t>(equipped_only) ||
        !Read(widget + full_inventory_offset, rows) || (rows.count != 0 && !rows.items) || rows.count > 4096 ||
        rows.count > rows.capacity || !Read(widget + 0x104, row_count) || rows.count != row_count) {
        return std::nullopt;
    }
    std::vector<InventoryRow> result;
    result.reserve(rows.count);
    for (std::uint32_t index = 0; index < rows.count; ++index) {
        NativeItem item{};
        if (!Read(rows.items + 0x100 * index, item)) {
            return std::nullopt;
        }
        if (item.item_id != 0xffff && item.instance_id != 0 && item.quantity == 1) {
            result.push_back({index, Item(item)});
        }
    }
    return result;
}

bool ProtectEquipped(std::uintptr_t root, InventorySnapshot& inventory, bool already_equipped_tab) {
    std::uint8_t material_pane = 0;
    if (!Read(root + screen_offset, material_pane) || material_pane > 1) {
        return false;
    }
    if (material_pane) {
        reinterpret_cast<Action>(game_base + toggle_material_pane_rva)(root);
    }
    if (!already_equipped_tab && !ChangeTab(root, inventory_tabs_offset, 0)) {
        return false;
    }
    const auto equipped = ReadNativeRows(root, true);
    if (!equipped) {
        return false;
    }
    std::unordered_set<std::uint64_t> equipped_ids;
    for (const auto& row : *equipped) {
        equipped_ids.insert(row.item.instance_id);
    }
    for (auto& slot : inventory.slots) {
        slot.equipped = equipped_ids.contains(slot.instance_id);
    }
    return true;
}

bool SelectInventoryRow(std::uintptr_t root, const InventoryRow& row) {
    const auto widget = InventoryWidget(root);
    if (!widget) {
        return false;
    }
    std::uint32_t row_count = 0;
    if (!Read(widget + 0x104, row_count) || row.row >= row_count) {
        return false;
    }
    const auto lookup = reinterpret_cast<LookupRow>(game_base + lookup_row_rva);
    auto model = lookup(widget, row.row);
    if (!model) {
        reinterpret_cast<ScrollToRow>(game_base + scroll_to_row_rva)(widget, row.row, true);
        model = lookup(widget, row.row);
    }
    if (ModelItem(model) != row.item) {
        return false;
    }
    reinterpret_cast<ActivateRow>(game_base + activate_row_rva)(widget, model, row.row);
    reinterpret_cast<SelectRow>(game_base + select_row_rva)(root, model, row.row);
    std::uint32_t activated = UINT32_MAX;
    NativeItem target{};
    return Read(widget + active_row_offset, activated) && activated == row.row &&
        Read(root + target_offset, target) && Item(target) == row.item;
}

std::optional<SmithyView> ReadView(std::uintptr_t root) {
    const auto widget = InventoryWidget(root);
    NativeItem target{};
    std::uint32_t recipe_tab = 0;
    std::uint8_t pane = 0;
    std::uint8_t equipped_only = 0;
    if (!widget || !Read(root + target_offset, target) || !Read(root + recipe_tab_offset, recipe_tab) ||
        !Read(root + screen_offset, pane) || pane > 1 ||
        !Read(widget + equipped_only_offset, equipped_only) || equipped_only > 1) {
        return std::nullopt;
    }
    return SmithyView{Item(target), recipe_tab, equipped_only != 0, pane != 0};
}

void RestoreView(std::uintptr_t root, const SmithyView& view) {
    if (view.equipped_only) {
        const auto current = ReadView(root);
        if (current && !current->equipped_only) {
            ChangeTab(root, inventory_tabs_offset, 0);
        }
    } else {
        EnsureInventory(root);
    }
    if (const auto rows = ReadNativeRows(root, view.equipped_only)) {
        const auto row = std::ranges::find(*rows, view.target, &InventoryRow::item);
        if (row != rows->end()) {
            SelectInventoryRow(root, *row);
        }
    }
    ChangeTab(root, recipe_tabs_offset, view.recipe_tab);
    if (view.material_pane && HasSmithyStage(root)) {
        reinterpret_cast<Action>(game_base + toggle_material_pane_rva)(root);
    }
}
std::wstring Name(std::uint16_t item) {
    const auto label = std::ranges::lower_bound(labels, item, {}, &EquipmentLabel::item);
    return label != std::end(labels) && label->item == item
        ? label->name : L"Equipment #" + std::to_wstring(item);
}

void Close(HWND& window) {
    if (window && IsWindow(window)) {
        DestroyWindow(window);
    }
    window = nullptr;
}

ui::Prompts CurrentPrompts() {
    const auto now = GetTickCount64();
    if (prompts_checked && now - prompts_checked < 1000) {
        return prompts;
    }
    prompts_checked = now;
    prompts = ui::Prompts::keyboard;
    if (PlayStationConnected()) {
        prompts = ui::Prompts::playstation;
    } else {
        for (DWORD index = 0; index < XUSER_MAX_COUNT; ++index) {
            XINPUT_STATE state{};
            if (XInputGetState(index, &state) == ERROR_SUCCESS) {
                prompts = ui::Prompts::xbox;
                break;
            }
        }
    }
    return prompts;
}

void ShowNotice(std::wstring message) {
    Close(notice_window);
    notice_window = ui::CreateNotice(plugin_module, timer_window, std::move(message), 2600);
    if (notice_window) {
        ShowWindow(notice_window, SW_SHOWNOACTIVATE);
    }
}

std::optional<std::vector<BatchEntry>> BuildBatch(std::uintptr_t root, InventorySnapshot& inventory) {
    const auto view = ReadView(root);
    if (!view) {
        return std::nullopt;
    }
    if (!ProtectEquipped(root, inventory, view->equipped_only) || !EnsureInventory(root)) {
        RestoreView(root, *view);
        Note(L"BulkRefine: equipped inventory could not be verified.\n");
        return std::nullopt;
    }
    const auto rows = ReadNativeRows(root, false);
    if (!rows) {
        RestoreView(root, *view);
        Note(L"BulkRefine: the smithy's full inventory could not be read.\n");
        return std::nullopt;
    }
    std::size_t checked = 0;
    std::size_t matched = 0;
    // Opens a target in the smithy and returns the donor the game pairs with it.
    const DonorProbe probe = [&](std::uint16_t item, const EquipmentCopy& target) -> std::optional<std::uint64_t> {
        ++checked;
        const SmithyItem wanted{target.id, item, static_cast<std::uint16_t>(target.level), 1};
        const auto row = std::ranges::find(*rows, wanted, &InventoryRow::item);
        if (row == rows->end() || !SelectInventoryRow(root, *row) || !SelectSameEquipment(root, wanted) ||
            !NativeQuickRefineReady(root)) {
            return std::nullopt;
        }
        const auto offer = ReadOffer(root, available_offset);
        if (!offer || offer->target != wanted) {
            return std::nullopt;
        }
        ++matched;
        return offer->donor.instance_id;
    };
    // Selects a copy and reports whether the smithy lists Same Equipment for it.
    const RecipeProbe listed = [&](std::uint16_t item, const EquipmentCopy& copy) -> std::optional<bool> {
        const SmithyItem wanted{copy.id, item, static_cast<std::uint16_t>(copy.level), 1};
        const auto row = std::ranges::find(*rows, wanted, &InventoryRow::item);
        NativeItemList recipes{};
        NativeItem target{};
        if (row == rows->end() || !SelectInventoryRow(root, *row) || !Read(root + target_offset, target) ||
            Item(target) != wanted || !Read(root + recipes_offset, recipes) || recipes.count > 3) {
            return std::nullopt;
        }
        for (std::uint32_t index = 0; index < recipes.count; ++index) {
            if (IsSameEquipmentRecipe(recipes, index, wanted)) {
                return true;
            }
        }
        return false;
    };
    auto entries = PlanSmithyBatch(inventory, probe, listed);
    RestoreView(root, *view);
    std::size_t steps = 0;
    for (const auto& entry : entries) {
        steps += entry.plan.steps.size();
    }
    const std::wstring report = L"BulkRefine: " + std::to_wstring(rows->size()) + L" inventory rows, " +
        std::to_wstring(checked) + L" pairs checked, " + std::to_wstring(matched) + L" matched the smithy, " +
        std::to_wstring(entries.size()) + L" items planned in " + std::to_wstring(steps) + L" refinements.\n";
    Note(report.c_str());
    return entries;
}

std::vector<ui::Merge> PreviewMerges(const std::vector<BatchEntry>& entries) {
    std::vector<ui::Merge> merges;
    for (const auto& entry : entries) {
        const auto name = Name(entry.item_id);
        for (const auto& result : entry.plan.results) {
            ui::Merge merge{{}, {name, result.copy.level, 0}};
            for (const auto& input : result.inputs) {
                merge.inputs.push_back({name, input.level, input.id});
            }
            merges.push_back(std::move(merge));
        }
    }
    return merges;
}

thread_local std::optional<Batch> pending_preview;
thread_local bool preview_controls_released = false;
thread_local bool preview_up_held = false;
thread_local bool preview_down_held = false;

void ClosePreview(bool approve) {
    if (preview_window) {
        ui::ClosePreview(preview_window, approve);
    }
}

void EndBatch(const wchar_t* log, const std::wstring& notice) {
    if (!batch) {
        return;
    }
    Note(log);
    const bool here = active_root == batch->root && SmithyStage(active_root) == batch->stage;
    batch.reset();
    observing.reset();
    stop_held_since = 0;
    Close(progress_window);
    if (here && !notice.empty()) {
        ShowNotice(notice);
    }
}

std::wstring Tally(const Batch& running) {
    return std::to_wstring(running.done) + L" of " + std::to_wstring(running.total) + L" refinements";
}

// Ends the batch because the game state no longer matches the preview.
void Halt(const wchar_t* reason) {
    if (!batch) {
        return;
    }
    const std::wstring log = L"BulkRefine: batch stopped after " + Tally(*batch) + L": " + reason + L".\n";
    const std::wstring notice = L"Stopped after " + Tally(*batch) + L": " + reason;
    EndBatch(log.c_str(), notice);
}

void FinishWhenStopped() {
    if (batch && batch->stopping && !observing) {
        const std::wstring log = L"BulkRefine: player stopped the batch after " + Tally(*batch) + L".\n";
        EndBatch(log.c_str(), L"Stopped after " + Tally(*batch));
    }
}

void RequestStop(const wchar_t* control) {
    if (!batch || batch->stopping) {
        return;
    }
    batch->stopping = true;
    const std::wstring log = std::wstring(L"BulkRefine: stop requested with ") + control + L".\n";
    Note(log.c_str());
    FinishWhenStopped();
}

void StartBatch(Batch approved) {
    approved.last_progress = GetTickCount64();
    approved.total = 0;
    for (const auto& entry : approved.entries) {
        approved.total += entry.plan.steps.size();
    }
    batch.emplace(std::move(approved));
    const std::wstring log = L"BulkRefine: preview approved for " + std::to_wstring(batch->total) +
        L" refinements.\n";
    Note(log.c_str());
    Close(action_button);
    progress_window = ui::CreateProgress(plugin_module, timer_window, CurrentPrompts(),
                                         [] { RequestStop(L"a click"); });
    if (progress_window) {
        ui::PlaceBottomLeft(progress_window, timer_window);
    }
}

void OnPreviewClosed(bool approve) {
    preview_window = nullptr;
    auto candidate = std::move(pending_preview);
    pending_preview.reset();
    // Re-enable the game first so it is activated again when the panel closes.
    EnableWindow(timer_window, TRUE);
    if (approve && candidate && active_root == candidate->root &&
        SmithyStage(candidate->root) == candidate->stage && !NativeDialogOpen(active_root)) {
        StartBatch(std::move(*candidate));
    } else {
        Note(L"BulkRefine: preview dismissed.\n");
    }
}

void ShowBatchPreview(Batch candidate) {
    if (!IsWindowEnabled(timer_window)) {
        return;
    }
    auto merges = PreviewMerges(candidate.entries);
    pending_preview.emplace(std::move(candidate));
    preview_controls_released = false;
    preview_up_held = false;
    preview_down_held = false;
    preview_window = ui::CreatePreview(plugin_module, timer_window, std::move(merges), CurrentPrompts(),
                                       OnPreviewClosed);
    if (!preview_window) {
        pending_preview.reset();
        Note(L"BulkRefine: could not open the inventory preview.\n");
        return;
    }
    EnableWindow(timer_window, FALSE);
    ShowWindow(preview_window, SW_SHOW);
    SetForegroundWindow(preview_window);
}

void Preview(std::uintptr_t root) {
    const auto stage = SmithyStage(root);
    if (!stage || batch || preview_window || observing || NativeDialogOpen(root)) {
        return;
    }
    Close(notice_window);
    InventorySnapshot inventory{};
    if (InspectInventory(GetCurrentProcess(), inventory) != Inspection::ready) {
        Note(L"BulkRefine: Character inventory could not be verified.\n");
        ShowNotice(L"Could not read the inventory");
        return;
    }
    auto entries = BuildBatch(root, inventory);
    if (SmithyStage(root) != stage) {
        return;
    }
    if (!entries || entries->empty()) {
        Note(L"BulkRefine: nothing to refine.\n");
        ShowNotice(entries ? L"Nothing to refine" : L"Could not read the smithy inventory");
        return;
    }
    ShowBatchPreview({inventory.character, inventory.bag, root, stage, std::move(*entries)});
}

void UpdateActionButton() {
    const bool show = GameFocused() && HasSmithyStage(active_root) && !preview_window &&
        !batch && !observing && !NativeDialogOpen(active_root) && !IsIconic(timer_window);
    if (!show) {
        if (action_button && IsWindowVisible(action_button)) {
            ShowWindow(action_button, SW_HIDE);
        }
        return;
    }
    if (!action_button || !IsWindow(action_button)) {
        action_button = ui::CreateActionButton(plugin_module, timer_window, [] { preview_requested = true; });
        if (!action_button) {
            return;
        }
    }
    ui::SetActionPrompts(action_button, CurrentPrompts());
    ui::PlaceBottomLeft(action_button, timer_window);
}

void ObserveReceipt() {
    if (!observing || !batch || batch->next >= batch->entries.size()) {
        observing.reset();
        return;
    }
    auto& receipt = *observing;
    auto& entry = batch->entries[batch->next];
    InventorySnapshot inventory{};
    if (InspectInventory(GetCurrentProcess(), inventory) == Inspection::ready &&
        inventory.character == receipt.inventory.character && inventory.bag == receipt.inventory.bag) {
        for (auto& slot : inventory.slots) {
            slot.equipped = std::ranges::any_of(receipt.inventory.slots, [&slot](const auto& original) {
                return original.equipped && original.instance_id == slot.instance_id;
            });
        }
        const auto group = ReadGroup(inventory, entry.item_id);
        if (group && ConfirmStep(entry.plan, entry.before, *group)) {
            const auto item = entry.item_id;
            const auto out_of_group = [item](const std::vector<InventorySlot>& slots) {
                using StockItem = std::tuple<std::uint64_t, std::int64_t, std::uint16_t, std::uint16_t, std::uint8_t, bool>;
                std::vector<StockItem> other;
                for (const auto& slot : slots) {
                    if (slot.item_id != item) {
                        other.emplace_back(slot.instance_id, slot.quantity, slot.item_id, slot.subtype,
                                           slot.lock_flag, slot.customized);
                    }
                }
                std::ranges::sort(other);
                return other;
            };
            if (out_of_group(inventory.slots) != out_of_group(receipt.inventory.slots)) {
                observing.reset();
                Halt(L"other inventory changed");
                return;
            }
            observing.reset();
            entry.before = *group;
            ++batch->done;
            batch->last_progress = GetTickCount64();
            Note(L"BulkRefine: native Same Equipment receipt verified.\n");
            if (entry.plan.completed_steps == entry.plan.steps.size()) {
                ++batch->next;
            }
            if (batch->next == batch->entries.size()) {
                const auto count = batch->done;
                EndBatch(L"BulkRefine: all approved refinements completed.\n",
                         std::to_wstring(count) + (count == 1 ? L" refinement completed" : L" refinements completed"));
            } else {
                FinishWhenStopped();
            }
            return;
        }
    }
    if (GetTickCount64() - receipt.started > receipt_timeout) {
        observing.reset();
        Halt(L"the game did not apply the refinement");
    }
}

// Logs each new reason the batch is waiting.
void Wait(const std::wstring& reason) {
    if (batch) {
        batch->retry_at = GetTickCount64() + retry_interval;
    }
    static thread_local std::wstring last;
    if (reason != last) {
        last = reason;
        const std::wstring line = L"BulkRefine: waiting: " + reason + L".\n";
        Note(line.c_str());
    }
}

void AdvanceBatch() {
    if (!batch) {
        return;
    }
    FinishWhenStopped();
    if (!batch) {
        return;
    }
    const auto now = GetTickCount64();
    if (now - batch->last_progress > stall_timeout) {
        Halt(batch->waiting);
        return;
    }
    // A sent request is settled by its receipt.
    if (observing || now < batch->retry_at) {
        return;
    }
    auto& entry = batch->entries[batch->next];
    const auto& step = entry.plan.steps[entry.plan.completed_steps];
    const SmithyItem target{step.target.id, entry.item_id, static_cast<std::uint16_t>(step.target.level), 1};
    if (!BatchMayRun()) {
        // Name the foreground window so a stall can be traced.
        const HWND foreground = GetForegroundWindow();
        wchar_t title[128]{};
        GetWindowTextW(foreground, title, 128);
        DWORD process = 0;
        GetWindowThreadProcessId(foreground, &process);
        batch->waiting = L"the game was not the active window";
        Wait(L"the game was not the active window (foreground: \"" + std::wstring(title) + L"\", process " +
             std::to_wstring(process) + L")");
        return;
    }
    const auto stage = SmithyStage(active_root);
    if (!stage || active_root != batch->root || stage != batch->stage) {
        Halt(L"the smithy closed");
        return;
    }
    if (NativeDialogOpen(active_root)) {
        batch->waiting = L"a smithy dialog stayed open";
        Wait(L"a smithy dialog stayed open");
        return;
    }
    InventorySnapshot inventory{};
    const auto view = ReadView(active_root);
    if (!view || InspectInventory(GetCurrentProcess(), inventory) != Inspection::ready) {
        batch->waiting = L"the inventory could not be read";
        Wait(L"the inventory could not be read");
        return;
    }
    if (!ProtectEquipped(active_root, inventory, view->equipped_only) || !EnsureInventory(active_root)) {
        RestoreView(active_root, *view);
        Halt(L"equipped gear could not be verified");
        return;
    }
    const auto current = ReadGroup(inventory, entry.item_id);
    if (inventory.character != batch->character || inventory.bag != batch->bag ||
        !current || *current != entry.before) {
        Halt(L"the item's copies changed");
        return;
    }

    const auto rows = ReadNativeRows(active_root, false);
    if (!rows) {
        batch->waiting = L"the smithy list did not load";
        Wait(L"the smithy list did not load");
        return;
    }
    const auto row = std::ranges::find(*rows, target, &InventoryRow::item);
    if (row == rows->end() || !SelectInventoryRow(active_root, *row)) {
        batch->waiting = L"the refined copy did not appear in the smithy";
        Wait(L"the refined copy did not appear in the smithy");
        return;
    }
    if (!SelectSameEquipment(active_root, target)) {
        // The preview could not check a level it reaches only by merging when
        // no copy was already there. Stop instead of retrying a merge the game
        // does not offer.
        if (!batch->unoffered_since) {
            batch->unoffered_since = now;
        } else if (now - batch->unoffered_since > unoffered_timeout) {
            RestoreView(active_root, *view);
            const std::wstring reason = L"the game does not merge +" + std::to_wstring(target.level) +
                L" copies of this item";
            Halt(reason.c_str());
            return;
        }
        batch->waiting = L"Same Equipment was not offered";
        Wait(L"Same Equipment was not offered");
        return;
    }
    batch->unoffered_since = 0;
    const auto offer = ReadOffer(active_root, available_offset);
    if (!offer || !NativeQuickRefineReady(active_root)) {
        batch->waiting = L"Same Equipment was not ready";
        Wait(L"Same Equipment was not ready");
        return;
    }
    if (offer->target != target || offer->donor.instance_id != step.donor.id ||
        offer->donor.level != step.donor.level || offer->donor.item_id != entry.item_id) {
        Halt(L"the smithy chose a different copy");
        return;
    }
    // The exchange index of the Same Equipment recipe the smithy now shows,
    // which ReadOffer has just verified.
    NativeItemList recipes{};
    std::uint32_t recipe_index = UINT32_MAX;
    std::uint16_t recipe = 0xffff;
    if (!Read(active_root + recipes_offset, recipes) || !Read(active_root + recipe_index_offset, recipe_index) ||
        recipe_index >= recipes.count || !Read(recipes.items + 0x18 * recipe_index, recipe)) {
        batch->waiting = L"the Same Equipment recipe could not be read";
        Wait(L"the Same Equipment recipe could not be read");
        return;
    }
    const auto find_slot = [&inventory](const EquipmentCopy& copy, std::uint16_t item) {
        return std::ranges::find_if(inventory.slots, [&](const InventorySlot& slot) {
            return slot.instance_id == copy.id && slot.item_id == item && slot.subtype == copy.level &&
                slot.quantity == 1;
        });
    };
    const auto target_slot = find_slot(step.target, entry.item_id);
    const auto donor_slot = find_slot(step.donor, entry.item_id);
    if (target_slot == inventory.slots.end() || donor_slot == inventory.slots.end()) {
        Halt(L"the planned copies were not in the inventory");
        return;
    }
    // The game's own exchange request, as its refinement scene sends it on
    // completion, without the prompt or the scene.
    const std::wstring call = L"BulkRefine: refining " + Name(entry.item_id) + L" #" +
        std::to_wstring(target.instance_id) + L" +" + std::to_wstring(target.level) + L" with #" +
        std::to_wstring(step.donor.id) + L" (recipe " + std::to_wstring(recipe) + L", slots " +
        std::to_wstring(target_slot->slot) + L"/" + std::to_wstring(donor_slot->slot) + L").\n";
    Note(call.c_str());
    if (!SendSameEquipmentExchange(game_base, inventory.character, recipe, *target_slot, *donor_slot)) {
        Halt(L"the game's exchange request did not match the supported build");
        return;
    }
    batch->waiting = L"the refinement did not finish";
    observing.emplace(PendingResult{std::move(inventory), now});
}

void UpdateProgress(double hold) {
    if (!batch || !progress_window) {
        return;
    }
    ui::PlaceBottomLeft(progress_window, timer_window);
    const std::wstring heading = batch->stopping ? L"Stopping…" : L"Refining equipment…";
    ui::SetProgress(progress_window, heading,
                    std::to_wstring(batch->done) + L" of " + std::to_wstring(batch->total) + L" done", hold);
}

void CALLBACK OnTimer(HWND window, UINT, UINT_PTR id, DWORD) noexcept {
    if (window != timer_window || id != timer_id) {
        return;
    }
    try {
        static thread_local ULONGLONG last_observation = 0;
        const auto now = GetTickCount64();
        if (observing && now - last_observation >= 50) {
            last_observation = now;
            ObserveReceipt();
        }
        const auto buttons = ReadController();
        const bool escape = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
        const bool pressed = (GetAsyncKeyState(VK_F8) & 0x8000) != 0 || buttons.shortcut;
        const bool new_press = pressed && !hotkey_held && GameFocused();
        hotkey_held = pressed;
        if (preview_window) {
            const bool stale = !pending_preview || pending_preview->root != active_root ||
                SmithyStage(active_root) != pending_preview->stage;
            if (stale) {
                ClosePreview(false);
            } else if (GetForegroundWindow() == preview_window) {
                // The panel handles the keyboard. Ignore controller buttons
                // still held from the press that opened it.
                preview_controls_released |= !buttons.confirm && !buttons.back && !pressed;
                if (preview_controls_released && (buttons.back || buttons.confirm)) {
                    ClosePreview(!buttons.back);
                } else {
                    if ((buttons.up && !preview_up_held) || (buttons.down && !preview_down_held)) {
                        ui::ScrollPreview(preview_window, buttons.up ? -1 : 1);
                    }
                    preview_up_held = buttons.up;
                    preview_down_held = buttons.down;
                }
            }
        } else if ((new_press || preview_requested) && HasSmithyStage(active_root) && !batch) {
            Preview(active_root);
        }
        preview_requested = false;

        // A tap of Circle / B or Esc also dismisses the game's own refinement
        // screens, so only a deliberate hold stops the batch.
        double hold = 0;
        if (batch && !batch->stopping && (buttons.back || escape) && GameFocused()) {
            if (!stop_held_since) {
                stop_held_since = now;
            }
            hold = static_cast<double>(now - stop_held_since) / stop_hold_time;
            if (hold >= 1) {
                RequestStop(escape ? L"Esc" : L"Circle / B");
            }
        } else {
            stop_held_since = 0;
        }
        AdvanceBatch();
        UpdateProgress(hold);
        UpdateActionButton();
        if (!batch && !observing && !preview_window && !HasSmithyStage(active_root)) {
            Close(action_button);
            Close(notice_window);
            Close(progress_window);
            KillTimer(timer_window, timer_id);
            timer_window = nullptr;
            timer_id = 0;
            active_root = 0;
        }
    } catch (...) {
        ClosePreview(false);
        observing.reset();
        EndBatch(L"BulkRefine: the current operation ended unexpectedly.\n", L"Bulk Refine stopped unexpectedly");
    }
}

BOOL CALLBACK PickGameWindow(HWND window, LPARAM found) {
    wchar_t type[64]{};
    GetClassNameW(window, type, 64);
    RECT area{};
    auto& best = *reinterpret_cast<HWND*>(found);
    if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER) || std::wstring_view(type) == L"BulkRefinePanel" ||
        !GetClientRect(window, &area)) {
        return TRUE;
    }
    RECT best_area{};
    if (!best || (GetClientRect(best, &best_area) &&
                  area.right * area.bottom > best_area.right * best_area.bottom)) {
        best = window;
    }
    return TRUE;
}

// The largest visible top-level window on the calling (smithy UI) thread.
HWND GameWindow() {
    const HWND foreground = GetForegroundWindow();
    DWORD process = 0;
    if (GetWindowThreadProcessId(foreground, &process) == GetCurrentThreadId() && !GetWindow(foreground, GW_OWNER)) {
        return foreground;
    }
    HWND found = nullptr;
    EnumThreadWindows(GetCurrentThreadId(), PickGameWindow, reinterpret_cast<LPARAM>(&found));
    return found;
}

void ArmTimer(std::uintptr_t root) {
    if (!HasSmithyStage(root)) {
        return;
    }
    if (timer_id) {
        active_root = root;
        return;
    }
    // The game's main window belongs to this UI thread. Find it directly so
    // arming does not depend on which window has focus at this moment.
    const HWND window = GameWindow();
    if (!window) {
        Note(L"BulkRefine: the game window was not found on the smithy thread.\n");
        return;
    }
    active_root = root;
    timer_window = window;
    timer_id = SetTimer(timer_window, reinterpret_cast<UINT_PTR>(OnTimer), 25, OnTimer);
    Note(timer_id ? L"BulkRefine: smithy input is active.\n"
                  : L"BulkRefine: could not start the smithy input timer.\n");
}

void OnSelection(std::uintptr_t root, std::uintptr_t source, std::uint8_t event,
                 std::uintptr_t item, std::uint32_t row) {
    original_selection(root, source, event, item, row);
    ArmTimer(root);
}

void OnTabChanged(std::uintptr_t root, std::uintptr_t source, std::uint8_t event,
                  std::uint32_t previous, std::uint32_t selected, std::uintptr_t tab) {
    original_tab_changed(root, source, event, previous, selected, tab);
    ArmTimer(root);
}

struct Hook {
    const wchar_t* name;
    std::uintptr_t rva;
    std::array<std::uint8_t, 8> prefix;
    void* detour;
    void** original;
};

const Hook hooks[]{
    {L"selection hook", 0x1308e90, {0x48,0x89,0x5c,0x24,0x18,0x55,0x56,0x57},
        reinterpret_cast<void*>(OnSelection), reinterpret_cast<void**>(&original_selection)},
    {L"tab hook", 0x1309760, {0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74},
        reinterpret_cast<void*>(OnTabChanged), reinterpret_cast<void**>(&original_tab_changed)},
};

void ReportCheck(const wchar_t* name, bool matches) {
#ifdef BULK_REFINE_XBOX_DEBUG
    Note((std::wstring(L"BulkRefine DEBUG: ") + name + (matches ? L" OK\n" : L" MISMATCH\n")).c_str());
#else
    (void)name;
    (void)matches;
#endif
}

bool SmithyCodeMatches() {
    bool matches = true;
    const auto check = [&](const wchar_t* name, bool ok) {
        ReportCheck(name, ok);
        matches = matches && ok;
    };
    check(L"row lookup", CanReadNativeFunction(lookup_row_rva, {0x48,0x89,0x5c,0x24,0x08,0x41,0xba,0xff}));
    check(L"scroll", CanReadNativeFunction(scroll_to_row_rva, {0x48,0x8b,0x81,0x08,0x01,0x00,0x00,0x4c}));
    check(L"tab selection", CanReadNativeFunction(select_tab_rva, {0xe9,0xeb,0xa8,0x1e,0x09,0x71,0x48,0x0f}));
    check(L"row activation", CanReadNativeFunction(activate_row_rva, {0x4c,0x8b,0x49,0x28,0x44,0x89,0x81,0x4c}));
    check(L"row selection", CanReadNativeFunction(select_row_rva, {0x48,0x85,0xd2,0x0f,0x84,0xa7,0x0c,0x00}));
    check(L"material pane", CanReadNativeFunction(toggle_material_pane_rva, {0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83}));
    check(L"exchange code and layout", ExchangeRequestAvailable(game_base));
    for (const auto& hook : hooks) {
        check(hook.name, CanReadNativeFunction(hook.rva, hook.prefix));
    }
    return matches;
}

DWORD WINAPI Start(void* module) noexcept {
    try {
        plugin_module = static_cast<HMODULE>(module);
        wchar_t path[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(static_cast<HMODULE>(module), path, MAX_PATH);
        if (length > 0 && length < MAX_PATH) {
            log_path.assign(path, length);
            const auto slash = log_path.find_last_of(L'\\');
            if (slash != std::wstring::npos) {
                log_path.replace(slash + 1, std::wstring::npos, L"BulkRefine.log");
            } else {
                log_path.clear();
            }
        }
        const auto image = CheckImage(GetCurrentProcess());
#ifdef BULK_REFINE_XBOX_DEBUG
        wchar_t version[160]{};
        swprintf_s(version, L"BulkRefine Xbox PC DEBUG 1: expected 1.0.0.4015, detected %u.%u.%u.%u.\n",
                   HIWORD(image.version_ms), LOWORD(image.version_ms), HIWORD(image.version_ls), LOWORD(image.version_ls));
        Note(version);
#endif
        if (!image.base) {
            Note(L"BulkRefine: unsupported executable.\n");
            return 0;
        }
        ReportCheck(L"inventory holder", image.holder_matches);
        ReportCheck(L"actor lookup", image.actor_matches);
        game_base = image.base;
        if (!SmithyCodeMatches() || !image.supported()) {
            game_base = 0;
            Note(L"BulkRefine: incompatible game code. No hooks installed.\n");
            return 0;
        }
        HMODULE pinned = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                reinterpret_cast<LPCWSTR>(module), &pinned) ||
            MH_Initialize() != MH_OK) {
            Note(L"BulkRefine: could not initialize the native hooks.\n");
            return 0;
        }
        for (const auto& hook : hooks) {
            auto* location = reinterpret_cast<void*>(game_base + hook.rva);
            if (MH_CreateHook(location, hook.detour, hook.original) != MH_OK ||
                MH_QueueEnableHook(location) != MH_OK) {
                Note(L"BulkRefine: could not prepare a native smithy hook.\n");
                MH_Uninitialize();
                return 0;
            }
        }
        if (MH_ApplyQueued() != MH_OK) {
            Note(L"BulkRefine: could not enable the native smithy hooks.\n");
            MH_Uninitialize();
        } else {
            Note(L"BulkRefine: native smithy hooks are active.\n");
        }
    } catch (...) {
        return 0;
    }
    return 0;
}

} // namespace

void InstallSmithyAction(HMODULE self) noexcept {
    // The worker runs after Windows releases the DLL loader lock.
    if (const HANDLE thread = CreateThread(nullptr, 0, Start, self, 0, nullptr)) {
        CloseHandle(thread);
    }
}

} // namespace bulk_refine
