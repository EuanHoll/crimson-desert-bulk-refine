#pragma once

#include "game_inventory.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Borderless panels drawn in the game's dark-and-gold menu style. Each window
// is owned by the game window and sized from the game's client area.
namespace bulk_refine::ui {

enum class Prompts { keyboard, playstation, xbox };

struct Copy {
    std::wstring name;
    unsigned level;
    std::uint64_t id;
};

// The copies on the left are consumed to make the copy on the right.
struct Merge {
    std::vector<Copy> inputs;
    Copy output;
};

// on_close runs once with the player's answer; the panel then closes itself.
HWND CreatePreview(HINSTANCE instance, HWND owner, std::vector<Merge> merges, Prompts prompts,
                   std::function<void(bool approve)> on_close);
void ClosePreview(HWND preview, bool approve);
void ScrollPreview(HWND preview, int direction);

struct MaterialLine {
    std::wstring name;
    std::int64_t uses;
    std::int64_t have;
};

// One level the player can choose, with the materials used to get there.
struct UpgradeTarget {
    unsigned level;
    std::vector<MaterialLine> materials;
};

struct Upgrade {
    std::wstring name;
    bool equipped;
    unsigned level;
    // Each level the materials reach, lowest first. Opens at the last one.
    std::vector<UpgradeTarget> targets;
    // Why the last target is the limit.
    std::wstring limit;
};

// on_close runs once with the number of levels to refine, or 0 to cancel.
// ClosePreview also closes this panel.
HWND CreateUpgrade(HINSTANCE instance, HWND owner, Upgrade upgrade, Prompts prompts,
                   std::function<void(std::size_t levels)> on_close);
void StepUpgrade(HWND upgrade, int direction);

struct ActionLabel {
    const wchar_t* text;
    const wchar_t* key;
    // The controller shortcut is a hold of both sticks instead of a click.
    bool hold = false;
};

HWND CreateActionButton(HINSTANCE instance, HWND owner, ActionLabel label, std::function<void()> on_click);
// hold runs from 0 to 1 while the player holds the button's shortcut.
void SetActionButton(HWND button, Prompts prompts, double hold = 0);

HWND CreateProgress(HINSTANCE instance, HWND owner, Prompts prompts, std::function<void()> on_stop);
// hold runs from 0 to 1 while the player holds the stop control.
void SetProgress(HWND progress, std::wstring heading, std::wstring detail, double hold);

// The notice closes itself after the given time.
HWND CreateNotice(HINSTANCE instance, HWND owner, std::wstring text, UINT milliseconds);
std::wstring NoticeText(HWND notice);

// Keeps a panel at the owner's lower-left corner, or just right of `beside`.
void PlaceBottomLeft(HWND panel, HWND owner, HWND beside = nullptr);

} // namespace bulk_refine::ui
