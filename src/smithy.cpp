#include "smithy.h"
#include "exchange_request.h"
#include "material_plan.h"
#include "recipe_table.h"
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
// Clicking both sticks opens Bulk Refine. Holding them this long opens Refine to Max.
constexpr ULONGLONG stick_hold_time = 500;
// How long a panel's button must be up before the panel closes.
constexpr ULONGLONG release_time = 75;
// How long to try to show the refined item in the smithy before finishing.
constexpr ULONGLONG settle_time = 1000;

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
// Off when its own code checks fail or BulkRefine.ini turns it off.
bool max_refine_available = false;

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

// Approved work that runs from the smithy timer.
struct Run {
    std::uintptr_t character;
    std::uintptr_t bag;
    std::uintptr_t root;
    std::uint64_t stage;
    ULONGLONG last_progress = 0;
    std::size_t total = 0;
    std::size_t done = 0;
    bool stopping = false;
    const wchar_t* waiting = L"the smithy did not respond";
    // A waiting run retries at this pace, not on every timer tick, since
    // each attempt reselects rows and tabs in the game's menu.
    ULONGLONG retry_at = 0;
    // When the smithy first showed the current step without its recipe.
    ULONGLONG unoffered_since = 0;
};

struct Batch : Run {
    std::vector<BatchEntry> entries;
    std::size_t next = 0;
};

// One item refined level by level with materials.
struct Upgrade : Run {
    // The item as it is now. Each receipt binds the refined item.
    SmithyItem item;
    bool equipped;
    // One recipe per level, lowest first, and where their materials may come from.
    std::vector<LevelRecipe> recipes;
    std::vector<std::uint16_t> buckets;
    // The inventory that holds the item when it is not worn.
    std::uint16_t home;
};

struct PendingUpgrade {
    Holdings before;
    InventorySlot target;
    ULONGLONG started;
};

// Tells a click of both sticks from a hold. A press that starts while the
// shortcut is not allowed, or that already opened a panel, does nothing.
struct StickShortcut {
    enum class Action { none, click, hold };

    bool down = false;
    bool armed = false;
    ULONGLONG since = 0;

    Action Update(bool pressed, bool allowed, bool hold_enabled, ULONGLONG now) {
        const bool started = pressed && !down;
        const bool ended = !pressed && down;
        down = pressed;
        if (started) {
            armed = allowed;
            since = now;
        }
        if (!armed) {
            return Action::none;
        }
        armed = allowed && !ended;
        if (ended) {
            return allowed ? Action::click : Action::none;
        }
        if (armed && (!hold_enabled || now - since >= stick_hold_time)) {
            armed = false;
            return hold_enabled ? Action::hold : Action::click;
        }
        return Action::none;
    }

    // From 0 to 1. A quick click shows nothing.
    double Progress(ULONGLONG now) const {
        constexpr ULONGLONG click = 150;
        return armed && now - since > click
            ? static_cast<double>(now - since - click) / (stick_hold_time - click) : 0;
    }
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

struct ItemLabel {
    std::uint32_t key;
    const wchar_t* name;
};

constexpr ItemLabel labels[] {
#include "item_names.inc"
};
// A window timer keeps input and modal operations on the native smithy thread.
thread_local std::uintptr_t active_root = 0;
thread_local HWND timer_window = nullptr;
thread_local UINT_PTR timer_id = 0;
thread_local bool bulk_key_held = false;
thread_local bool max_key_held = false;
thread_local StickShortcut sticks;
thread_local bool preview_requested = false;
thread_local bool upgrade_requested = false;
thread_local ULONGLONG stop_held_since = 0;
thread_local std::optional<PendingResult> observing;
thread_local std::optional<PendingUpgrade> observing_upgrade;

thread_local HWND action_button = nullptr;
thread_local HWND max_button = nullptr;
thread_local HWND preview_window = nullptr;
thread_local HWND progress_window = nullptr;
thread_local HWND notice_window = nullptr;
thread_local std::optional<Batch> batch;
thread_local std::optional<Upgrade> upgrade;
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
            buttons.left |= (current & XINPUT_GAMEPAD_DPAD_LEFT) != 0;
            buttons.right |= (current & XINPUT_GAMEPAD_DPAD_RIGHT) != 0;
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

// Shows the smithy's item list on its Equipped or Inventory tab.
bool EnsureInventory(std::uintptr_t root, bool equipped = false) {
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
    if (equipped_only != static_cast<std::uint8_t>(equipped) &&
        !ChangeTab(root, inventory_tabs_offset, equipped ? 0 : 1)) {
        return false;
    }
    return Read(root + screen_offset, material_pane) && material_pane == 0 &&
        Read(widget + equipped_only_offset, equipped_only) &&
        equipped_only == static_cast<std::uint8_t>(equipped);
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

// True when the smithy lists this exact recipe, with these costs, for the
// selected item. The live list leaves out the item itself.
bool OffersMaterials(std::uintptr_t root, const SmithyItem& item, const LevelRecipe& recipe) {
    NativeItem target{};
    NativeItemList recipes{};
    if (!Read(root + target_offset, target) || Item(target) != item || item.level != recipe.level ||
        !Read(root + recipes_offset, recipes) || recipes.count > 3 || recipes.count > recipes.capacity) {
        return false;
    }
    for (std::uint32_t index = 0; index < recipes.count; ++index) {
        std::uint16_t id = 0xffff;
        NativeItemList ingredients{};
        const auto entry = recipes.items + 0x18 * index;
        if (!Read(entry, id) || id != recipe.recipe) {
            continue;
        }
        if (!Read(entry + 8, ingredients) || ingredients.count != recipe.costs.size() ||
            ingredients.count > ingredients.capacity) {
            return false;
        }
        std::vector<MaterialCost> costs;
        for (std::uint32_t cost = 0; cost < ingredients.count; ++cost) {
            std::uint16_t type = 0xffff;
            std::int64_t quantity = 0;
            std::uint64_t alternate_quantity = 0;
            std::uint16_t level = 0;
            const auto ingredient = ingredients.items + 0x20 * cost;
            if (!Read(ingredient, type) || !Read(ingredient + 8, quantity) ||
                !Read(ingredient + 0x10, alternate_quantity) || !Read(ingredient + 0x18, level) ||
                alternate_quantity != 0 || level != 0) {
                return false;
            }
            costs.push_back({type, quantity});
        }
        return std::ranges::is_permutation(costs, recipe.costs);
    }
    return false;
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

// Selects an item in its tab. The list can still hold the item's old level
// after a refinement, so reload it once by changing tabs.
bool ShowItem(std::uintptr_t root, const SmithyItem& item, bool equipped) {
    for (const bool reload : {false, true}) {
        if ((reload && !EnsureInventory(root, !equipped)) || !EnsureInventory(root, equipped)) {
            return false;
        }
        if (const auto rows = ReadNativeRows(root, equipped)) {
            const auto row = std::ranges::find(*rows, item, &InventoryRow::item);
            if (row != rows->end()) {
                return SelectInventoryRow(root, *row);
            }
        }
    }
    return false;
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
    if (const auto key = ReadItemKey(GetCurrentProcess(), game_base, item)) {
        const auto label = std::ranges::lower_bound(labels, *key, {}, &ItemLabel::key);
        if (label != std::end(labels) && label->key == *key) {
            return label->name;
        }
    }
    return L"Item #" + std::to_wstring(item);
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
thread_local std::optional<Upgrade> pending_upgrade;
thread_local bool preview_controls_released = false;
thread_local ControllerButtons preview_held;
// The controller's answer to the panel, given once its button is released.
thread_local std::optional<bool> preview_answer;
thread_local ULONGLONG preview_released_at = 0;

void ClosePreview(bool approve) {
    if (preview_window) {
        ui::ClosePreview(preview_window, approve);
    }
}

Run* Running() {
    return batch ? static_cast<Run*>(&*batch) : upgrade ? &*upgrade : nullptr;
}

const Run* PendingRun() {
    return pending_preview ? static_cast<Run*>(&*pending_preview) : pending_upgrade ? &*pending_upgrade : nullptr;
}

void EndRun(const wchar_t* log, const std::wstring& notice) {
    const auto* run = Running();
    if (!run) {
        return;
    }
    Note(log);
    const bool here = active_root == run->root && SmithyStage(active_root) == run->stage;
    batch.reset();
    upgrade.reset();
    observing.reset();
    observing_upgrade.reset();
    stop_held_since = 0;
    Close(progress_window);
    if (here && !notice.empty()) {
        ShowNotice(notice);
    }
}

std::wstring Tally(const Run& running) {
    return std::to_wstring(running.done) + L" of " + std::to_wstring(running.total) + L" refinements";
}

// Ends the run because the game state no longer matches the preview.
void Halt(const wchar_t* reason) {
    const auto* run = Running();
    if (!run) {
        return;
    }
    const std::wstring log = L"BulkRefine: stopped after " + Tally(*run) + L": " + reason + L".\n";
    const std::wstring notice = L"Stopped after " + Tally(*run) + L": " + reason;
    EndRun(log.c_str(), notice);
}

void FinishWhenStopped() {
    if (batch && batch->stopping && !observing) {
        const std::wstring log = L"BulkRefine: player stopped the batch after " + Tally(*batch) + L".\n";
        EndRun(log.c_str(), L"Stopped after " + Tally(*batch));
    }
}

void RequestStop(const wchar_t* control) {
    auto* run = Running();
    if (!run || run->stopping) {
        return;
    }
    run->stopping = true;
    const std::wstring log = std::wstring(L"BulkRefine: stop requested with ") + control + L".\n";
    Note(log.c_str());
    FinishWhenStopped();
}

void ShowRunStarted() {
    auto& run = *Running();
    run.last_progress = GetTickCount64();
    const std::wstring log = L"BulkRefine: preview approved for " + std::to_wstring(run.total) +
        L" refinements.\n";
    Note(log.c_str());
    Close(action_button);
    Close(max_button);
    progress_window = ui::CreateProgress(plugin_module, timer_window, CurrentPrompts(),
                                         [] { RequestStop(L"a click"); });
    if (progress_window) {
        ui::PlaceBottomLeft(progress_window, timer_window);
    }
}

void StartBatch(Batch approved) {
    approved.total = 0;
    for (const auto& entry : approved.entries) {
        approved.total += entry.plan.steps.size();
    }
    batch.emplace(std::move(approved));
    ShowRunStarted();
}

bool CanStart(const Run& candidate) {
    return active_root == candidate.root && SmithyStage(candidate.root) == candidate.stage &&
        !NativeDialogOpen(active_root);
}

void OnPreviewClosed(bool approve) {
    preview_window = nullptr;
    auto candidate = std::move(pending_preview);
    pending_preview.reset();
    // Re-enable the game first so it is activated again when the panel closes.
    EnableWindow(timer_window, TRUE);
    if (approve && candidate && CanStart(*candidate)) {
        StartBatch(std::move(*candidate));
    } else {
        Note(L"BulkRefine: preview dismissed.\n");
    }
}

void OnUpgradeClosed(std::size_t levels) {
    preview_window = nullptr;
    auto candidate = std::move(pending_upgrade);
    pending_upgrade.reset();
    EnableWindow(timer_window, TRUE);
    if (levels && candidate && levels <= candidate->recipes.size() && CanStart(*candidate)) {
        candidate->recipes.resize(levels);
        candidate->total = levels;
        upgrade.emplace(std::move(*candidate));
        ShowRunStarted();
    } else {
        Note(L"BulkRefine: preview dismissed.\n");
    }
}

bool OpenPreview(HWND window) {
    preview_window = window;
    if (!window) {
        pending_preview.reset();
        pending_upgrade.reset();
        Note(L"BulkRefine: could not open the preview.\n");
        return false;
    }
    preview_controls_released = false;
    preview_held = {};
    preview_answer.reset();
    preview_released_at = 0;
    EnableWindow(timer_window, FALSE);
    ShowWindow(preview_window, SW_SHOW);
    SetForegroundWindow(preview_window);
    return true;
}

void ShowBatchPreview(Batch candidate) {
    if (!IsWindowEnabled(timer_window)) {
        return;
    }
    auto merges = PreviewMerges(candidate.entries);
    pending_preview.emplace(std::move(candidate));
    OpenPreview(ui::CreatePreview(plugin_module, timer_window, std::move(merges), CurrentPrompts(),
                                  OnPreviewClosed));
}

// Why the materials do not reach the level after the first `levels` recipes.
std::wstring Shortage(std::span<const LevelRecipe> recipes, std::size_t levels, const Holdings& holdings) {
    std::wstring missing;
    for (const auto& total : TotalMaterials(recipes, levels + 1, holdings.slots)) {
        if (total.uses > total.have) {
            missing += (missing.empty() ? L"" : L", ") + std::to_wstring(total.uses - total.have) + L" more " +
                Name(total.item);
        }
    }
    return missing.empty() ? L"materials from fewer stacks" : missing;
}

ui::Upgrade DescribeUpgrade(const Upgrade& candidate, std::span<const LevelRecipe> recipes,
                            const Holdings& holdings) {
    ui::Upgrade shown{Name(candidate.item.item_id), candidate.equipped, candidate.item.level, {}, {}};
    const auto levels = candidate.recipes.size();
    for (std::size_t count = 1; count <= levels; ++count) {
        ui::UpgradeTarget target{candidate.item.level + static_cast<unsigned>(count), {}};
        for (const auto& total : TotalMaterials(recipes, count, holdings.slots)) {
            target.materials.push_back({Name(total.item), total.uses, total.have});
        }
        shown.targets.push_back(std::move(target));
    }
    const auto next = std::to_wstring(candidate.item.level + levels + 1);
    shown.limit = levels == recipes.size()
        ? L"+" + std::to_wstring(candidate.item.level + levels) + L" is this item's highest level."
        : L"+" + next + L" is out of reach: it needs " + Shortage(recipes, levels, holdings) + L".";
    return shown;
}

void ShowUpgradePreview(Upgrade candidate, ui::Upgrade shown) {
    if (!IsWindowEnabled(timer_window)) {
        return;
    }
    pending_upgrade.emplace(std::move(candidate));
    OpenPreview(ui::CreateUpgrade(plugin_module, timer_window, std::move(shown), CurrentPrompts(),
                                  OnUpgradeClosed));
}

// Reads the inventories a refinement can touch. The item's own inventory may
// not be one its materials can come from.
bool ReadHoldings(std::span<const std::uint16_t> material_buckets, std::uint16_t home, Holdings& holdings) {
    std::vector<std::uint16_t> buckets(material_buckets.begin(), material_buckets.end());
    const bool separate = std::ranges::find(buckets, home) == buckets.end();
    if (separate) {
        buckets.push_back(home);
    }
    if (InspectHoldings(GetCurrentProcess(), buckets, holdings) != Inspection::ready) {
        return false;
    }
    for (auto& slot : holdings.slots) {
        slot.reserved |= separate && slot.bucket == home;
    }
    return true;
}

const InventorySlot* FindTarget(const Holdings& holdings, const SmithyItem& item, std::uint16_t home) {
    for (const auto* list : {&holdings.equipped, &holdings.slots}) {
        for (const auto& slot : *list) {
            if (slot.instance_id == item.instance_id && slot.item_id == item.item_id &&
                slot.subtype == item.level && slot.quantity == 1 &&
                (slot.equipped || slot.bucket == home)) {
                return &slot;
            }
        }
    }
    return nullptr;
}

void PreviewUpgrade(std::uintptr_t root) {
    const auto stage = SmithyStage(root);
    if (!stage || Running() || preview_window || NativeDialogOpen(root)) {
        return;
    }
    Close(notice_window);
    const auto refuse = [](const std::wstring& reason) {
        Note((L"BulkRefine: Refine to Max: " + reason + L".\n").c_str());
        ShowNotice(reason);
    };
    const auto process = GetCurrentProcess();
    NativeItem selected{};
    if (!Read(root + target_offset, selected) || selected.item_id == 0xffff || selected.instance_id == 0 ||
        selected.quantity != 1) {
        refuse(L"Select an item to refine first");
        return;
    }
    const auto item = Item(selected);
    const auto recipes = ReadMaterialRecipes(process, game_base, item.item_id, item.level);
    if (!recipes) {
        refuse(L"Could not read this item's refinement costs");
        return;
    }
    if (recipes->empty()) {
        refuse(item.level ? Name(item.item_id) + L" is already at its highest level"
                          : Name(item.item_id) + L" can't be refined");
        return;
    }
    const auto buckets = ReadMaterialBuckets(process, game_base, recipes->front().recipe);
    if (!buckets || !std::ranges::all_of(*recipes, [&](const LevelRecipe& recipe) {
            return ReadMaterialBuckets(process, game_base, recipe.recipe) == buckets;
        })) {
        refuse(L"Could not read this item's refinement costs");
        return;
    }
    if (!OffersMaterials(root, item, recipes->front())) {
        refuse(L"The smithy does not offer this item's materials recipe");
        return;
    }
    const auto home = ReadHomeBucket(process, game_base, item.item_id);
    if (!home) {
        refuse(L"Refine to Max does not support this item");
        return;
    }
    Holdings holdings{};
    if (!ReadHoldings(*buckets, *home, holdings)) {
        refuse(L"Could not read the inventory");
        return;
    }
    const auto* target = FindTarget(holdings, item, *home);
    if (!target) {
        refuse(L"Could not find this item in the inventory");
        return;
    }
    const auto levels = AffordableLevels(*recipes, holdings.slots);
    if (levels == 0) {
        refuse(L"+" + std::to_wstring(item.level + 1) + L" needs " + Shortage(*recipes, 0, holdings));
        return;
    }
    Upgrade candidate{{holdings.character, holdings.bag, root, stage}, item, target->equipped,
                      {recipes->begin(), recipes->begin() + static_cast<std::ptrdiff_t>(levels)}, *buckets, *home};
    auto shown = DescribeUpgrade(candidate, *recipes, holdings);
    const std::wstring log = L"BulkRefine: Refine to Max: " + shown.name + L" #" +
        std::to_wstring(item.instance_id) + (target->equipped ? L" (equipped) +" : L" +") +
        std::to_wstring(item.level) + L" can reach +" + std::to_wstring(item.level + levels) + L". " +
        shown.limit + L"\n";
    Note(log.c_str());
    ShowUpgradePreview(std::move(candidate), std::move(shown));
}

void Preview(std::uintptr_t root) {
    const auto stage = SmithyStage(root);
    if (!stage || Running() || preview_window || NativeDialogOpen(root)) {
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
    ShowBatchPreview({{inventory.character, inventory.bag, root, stage}, std::move(*entries)});
}

void UpdateActionButtons(double hold) {
    const bool show = GameFocused() && HasSmithyStage(active_root) && !preview_window &&
        !Running() && !NativeDialogOpen(active_root) && !IsIconic(timer_window);
    if (!show) {
        for (const HWND button : {action_button, max_button}) {
            if (button && IsWindowVisible(button)) {
                ShowWindow(button, SW_HIDE);
            }
        }
        return;
    }
    if (!action_button || !IsWindow(action_button)) {
        action_button = ui::CreateActionButton(plugin_module, timer_window, {L"Bulk Refine", L"F8"},
                                               [] { preview_requested = true; });
        if (!action_button) {
            return;
        }
    }
    ui::SetActionButton(action_button, CurrentPrompts());
    ui::PlaceBottomLeft(action_button, timer_window);
    if (!max_refine_available) {
        return;
    }
    if (!max_button || !IsWindow(max_button)) {
        max_button = ui::CreateActionButton(plugin_module, timer_window, {L"Refine to Max", L"F9", true},
                                            [] { upgrade_requested = true; });
        if (!max_button) {
            return;
        }
    }
    ui::SetActionButton(max_button, CurrentPrompts(), hold);
    ui::PlaceBottomLeft(max_button, timer_window, action_button);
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
                EndRun(L"BulkRefine: all approved refinements completed.\n",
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

void ObserveUpgrade() {
    if (!observing_upgrade || !upgrade || upgrade->done >= upgrade->recipes.size()) {
        observing_upgrade.reset();
        return;
    }
    const auto& pending = *observing_upgrade;
    Holdings after{};
    if (ReadHoldings(upgrade->buckets, upgrade->home, after) &&
        after.character == pending.before.character && after.bag == pending.before.bag) {
        if (const auto refined = ConfirmRefinement(pending.before, after, pending.target,
                                                   upgrade->recipes[upgrade->done])) {
            const std::wstring log = L"BulkRefine: materials receipt verified: #" +
                std::to_wstring(refined->instance_id) + L" is +" + std::to_wstring(refined->subtype) + L".\n";
            Note(log.c_str());
            upgrade->item = {refined->instance_id, refined->item_id, refined->subtype, refined->quantity};
            upgrade->last_progress = GetTickCount64();
            ++upgrade->done;
            observing_upgrade.reset();
            return;
        }
    }
    if (GetTickCount64() - pending.started > receipt_timeout) {
        observing_upgrade.reset();
        Halt(L"the game did not apply the refinement");
    }
}

// Logs each new reason the run is waiting.
void Wait(const wchar_t* reason, const std::wstring& detail = {}) {
    if (auto* run = Running()) {
        run->waiting = reason;
        run->retry_at = GetTickCount64() + retry_interval;
    }
    static thread_local std::wstring last;
    if (reason + detail != last) {
        last = reason + detail;
        const std::wstring line = L"BulkRefine: waiting: " + last + L".\n";
        Note(line.c_str());
    }
}

// Whether the run can take its next step now. Waits or stops it otherwise.
bool ReadyForStep(const Run& run, ULONGLONG now) {
    if (now - run.last_progress > stall_timeout) {
        Halt(run.waiting);
        return false;
    }
    // A sent request is settled by its receipt.
    if (observing || observing_upgrade || now < run.retry_at) {
        return false;
    }
    if (!BatchMayRun()) {
        // Name the foreground window so a stall can be traced.
        const HWND foreground = GetForegroundWindow();
        wchar_t title[128]{};
        GetWindowTextW(foreground, title, 128);
        DWORD process = 0;
        GetWindowThreadProcessId(foreground, &process);
        Wait(L"the game was not the active window",
             L" (foreground: \"" + std::wstring(title) + L"\", process " + std::to_wstring(process) + L")");
        return false;
    }
    const auto stage = SmithyStage(active_root);
    if (!stage || active_root != run.root || stage != run.stage) {
        Halt(L"the smithy closed");
        return false;
    }
    if (NativeDialogOpen(active_root)) {
        Wait(L"a smithy dialog stayed open");
        return false;
    }
    return true;
}

// Stops a run once the smithy has gone too long without listing its next recipe.
bool WaitForRecipe(Run& run, ULONGLONG now, const wchar_t* waiting) {
    if (!run.unoffered_since) {
        run.unoffered_since = now;
    } else if (now - run.unoffered_since > unoffered_timeout) {
        return false;
    }
    Wait(waiting);
    return true;
}

void AdvanceUpgrade() {
    if (!upgrade || observing_upgrade) {
        return;
    }
    auto& run = *upgrade;
    const auto now = GetTickCount64();
    if (run.stopping || run.done == run.total) {
        // Leave the refined item selected at its new level.
        if (SmithyStage(active_root) == run.stage && active_root == run.root && BatchMayRun() &&
            !NativeDialogOpen(active_root) && now - run.last_progress <= settle_time) {
            if (now < run.retry_at) {
                return;
            }
            if (!ShowItem(active_root, run.item, run.equipped)) {
                run.retry_at = now + retry_interval;
                return;
            }
        }
        const auto level = std::to_wstring(run.item.level);
        if (run.done == run.total) {
            EndRun(L"BulkRefine: all approved refinements completed.\n",
                   Name(run.item.item_id) + L" refined to +" + level);
        } else {
            const std::wstring log = L"BulkRefine: player stopped Refine to Max after " + Tally(run) + L".\n";
            EndRun(log.c_str(), L"Stopped at +" + level + L" after " + Tally(run));
        }
        return;
    }
    if (!ReadyForStep(run, now)) {
        return;
    }
    const auto& recipe = run.recipes[run.done];
    Holdings holdings{};
    if (!ReadHoldings(run.buckets, run.home, holdings)) {
        Wait(L"the inventory could not be read");
        return;
    }
    const auto* target = FindTarget(holdings, run.item, run.home);
    if (holdings.character != run.character || holdings.bag != run.bag || !target ||
        target->equipped != run.equipped) {
        Halt(L"the item changed");
        return;
    }
    const auto materials = AllocateStacks(recipe, holdings.slots);
    if (!materials) {
        Halt(L"the materials changed");
        return;
    }
    if (!OffersMaterials(active_root, run.item, recipe) &&
        (!ShowItem(active_root, run.item, run.equipped) || !OffersMaterials(active_root, run.item, recipe))) {
        if (!WaitForRecipe(run, now, L"the smithy did not show the next refinement")) {
            Halt(L"the smithy did not offer the next refinement");
        }
        return;
    }
    run.unoffered_since = 0;
    std::wstring call = L"BulkRefine: refining " + Name(run.item.item_id) + L" #" +
        std::to_wstring(run.item.instance_id) + L" +" + std::to_wstring(run.item.level) + L" with";
    for (const auto& [slot, quantity] : *materials) {
        call += L" " + std::to_wstring(quantity) + L"x " + Name(slot.item_id) + L" (" +
            std::to_wstring(slot.bucket) + L"/" + std::to_wstring(slot.slot) + L"),";
    }
    call += L" recipe " + std::to_wstring(recipe.recipe) + (target->equipped ? L", equipment slot " : L", slot ") +
        (target->equipped ? L"" : std::to_wstring(target->bucket) + L"/") + std::to_wstring(target->slot) + L".\n";
    Note(call.c_str());
    if (!SendMaterialExchange(game_base, holdings.character, recipe.recipe, *target, *materials)) {
        Halt(L"the game's exchange request did not match the supported build");
        return;
    }
    run.waiting = L"the refinement did not finish";
    const auto sent = *target;
    observing_upgrade.emplace(PendingUpgrade{std::move(holdings), sent, now});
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
    if (!ReadyForStep(*batch, now)) {
        return;
    }
    auto& entry = batch->entries[batch->next];
    const auto& step = entry.plan.steps[entry.plan.completed_steps];
    const SmithyItem target{step.target.id, entry.item_id, static_cast<std::uint16_t>(step.target.level), 1};
    InventorySnapshot inventory{};
    const auto view = ReadView(active_root);
    if (!view || InspectInventory(GetCurrentProcess(), inventory) != Inspection::ready) {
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
        Wait(L"the smithy list did not load");
        return;
    }
    const auto row = std::ranges::find(*rows, target, &InventoryRow::item);
    if (row == rows->end() || !SelectInventoryRow(active_root, *row)) {
        Wait(L"the refined copy did not appear in the smithy");
        return;
    }
    if (!SelectSameEquipment(active_root, target)) {
        // The preview could not check a level it reaches only by merging when
        // no copy was already there. Stop instead of retrying a merge the game
        // does not offer.
        if (!WaitForRecipe(*batch, now, L"Same Equipment was not offered")) {
            RestoreView(active_root, *view);
            const std::wstring reason = L"the game does not merge +" + std::to_wstring(target.level) +
                L" copies of this item";
            Halt(reason.c_str());
        }
        return;
    }
    batch->unoffered_since = 0;
    const auto offer = ReadOffer(active_root, available_offset);
    if (!offer || !NativeQuickRefineReady(active_root)) {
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
    const auto* run = Running();
    if (!run || !progress_window) {
        return;
    }
    ui::PlaceBottomLeft(progress_window, timer_window);
    std::wstring heading = L"Refining equipment…";
    std::wstring detail = std::to_wstring(run->done) + L" of " + std::to_wstring(run->total) + L" done";
    if (upgrade) {
        const auto start = upgrade->recipes.front().level;
        heading = L"Refining to +" + std::to_wstring(start + run->total) + L"…";
        detail = Name(upgrade->item.item_id) + L"  ·  now +" + std::to_wstring(upgrade->item.level);
    }
    ui::SetProgress(progress_window, run->stopping ? L"Stopping…" : heading, std::move(detail), hold);
}

// Everything the player is pressing on one timer tick.
struct Input {
    ControllerButtons pad;
    bool escape = false;
    bool bulk_key = false;
    bool max_key = false;
    bool game_focused = false;
    bool preview_focused = false;
};

Input ReadInput() {
    const auto down = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
    return {ReadController(), down(VK_ESCAPE), down(VK_F8), down(VK_F9), GameFocused(),
            preview_window && GetForegroundWindow() == preview_window};
}

// Applies one tick of input to the open panel, or opens one.
void HandlePanels(const Input& input, ULONGLONG now) {
    const auto& pad = input.pad;
    const bool max_key = max_refine_available && input.max_key;
    const auto stick_action = sticks.Update(pad.shortcut, input.game_focused && HasSmithyStage(active_root) &&
        !Running() && !preview_window, max_refine_available, now);
    const bool open_batch = preview_requested || (input.bulk_key && !bulk_key_held && input.game_focused) ||
        stick_action == StickShortcut::Action::click;
    const bool open_upgrade = upgrade_requested || (max_key && !max_key_held && input.game_focused) ||
        stick_action == StickShortcut::Action::hold;
    bulk_key_held = input.bulk_key;
    max_key_held = max_key;
    preview_requested = false;
    upgrade_requested = false;
    if (!preview_window) {
        if (HasSmithyStage(active_root) && !Running()) {
            if (open_batch) {
                Preview(active_root);
            } else if (open_upgrade && max_refine_available) {
                PreviewUpgrade(active_root);
            }
        }
        return;
    }
    const auto* pending = PendingRun();
    if (!pending || pending->root != active_root || SmithyStage(active_root) != pending->stage) {
        ClosePreview(false);
        return;
    }
    if (!input.preview_focused) {
        preview_answer.reset();
        return;
    }
    // The panel handles the keyboard. Ignore controller buttons still held
    // from the press that opened it.
    preview_controls_released |= !pad.confirm && !pad.back && !pad.shortcut && !input.bulk_key && !max_key;
    // The game reads the controller again as soon as the panel closes. A button
    // still down then would also close the smithy or select an item, so answer
    // only once it has been up for a moment.
    if (preview_controls_released && (pad.back || pad.confirm)) {
        preview_answer = !pad.back && preview_answer.value_or(true);
        preview_released_at = 0;
        return;
    }
    if (preview_answer) {
        if (!preview_released_at) {
            preview_released_at = now;
        } else if (now - preview_released_at >= release_time) {
            ClosePreview(*preview_answer);
        }
        return;
    }
    const bool up = pad.up && !preview_held.up;
    const bool down = pad.down && !preview_held.down;
    const bool left = pad.left && !preview_held.left;
    const bool right = pad.right && !preview_held.right;
    if (pending_upgrade) {
        if (up || down || left || right) {
            ui::StepUpgrade(preview_window, up || right ? 1 : -1);
        }
    } else if (up || down) {
        ui::ScrollPreview(preview_window, up ? -1 : 1);
    }
    preview_held = pad;
}

// A tap of Circle / B or Esc also dismisses the game's own refinement
// screens, so only a deliberate hold stops the run. Returns its progress.
double HandleStop(const Input& input, ULONGLONG now) {
    const auto* run = Running();
    if (!run || run->stopping || !(input.pad.back || input.escape) || !input.game_focused) {
        stop_held_since = 0;
        return 0;
    }
    if (!stop_held_since) {
        stop_held_since = now;
    }
    const double hold = static_cast<double>(now - stop_held_since) / stop_hold_time;
    if (hold >= 1) {
        RequestStop(input.escape ? L"Esc" : L"Circle / B");
    }
    return hold;
}

void CALLBACK OnTimer(HWND window, UINT, UINT_PTR id, DWORD) noexcept {
    if (window != timer_window || id != timer_id) {
        return;
    }
    try {
        static thread_local ULONGLONG last_observation = 0;
        const auto now = GetTickCount64();
        if ((observing || observing_upgrade) && now - last_observation >= 50) {
            last_observation = now;
            if (observing) {
                ObserveReceipt();
            } else {
                ObserveUpgrade();
            }
        }
        const auto input = ReadInput();
        HandlePanels(input, now);
        const double hold = HandleStop(input, now);
        AdvanceBatch();
        AdvanceUpgrade();
        UpdateProgress(hold);
        UpdateActionButtons(max_refine_available ? sticks.Progress(now) : 0);
        if (!Running() && !preview_window && !HasSmithyStage(active_root)) {
            Close(action_button);
            Close(max_button);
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
        observing_upgrade.reset();
        EndRun(L"BulkRefine: the current operation ended unexpectedly.\n", L"Bulk Refine stopped unexpectedly");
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

// BulkRefine.ini beside the plugin is optional.
bool MaxRefineTurnedOff() {
    if (log_path.empty()) {
        return false;
    }
    const auto settings = log_path.substr(0, log_path.find_last_of(L'\\') + 1) + L"BulkRefine.ini";
    return GetPrivateProfileIntW(L"BulkRefine", L"RefineToMax", 1, settings.c_str()) == 0;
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
        // Refine to Max has its own checks, so Bulk Refine still works without it.
        if (MaxRefineTurnedOff()) {
            Note(L"BulkRefine: Refine to Max is turned off in BulkRefine.ini.\n");
        } else if (!RecipeTableAvailable(GetCurrentProcess(), game_base)) {
            Note(L"BulkRefine: Refine to Max is off: the game's recipe code does not match.\n");
        } else {
            max_refine_available = true;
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
