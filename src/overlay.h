#pragma once

#include "game_inventory.h"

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

HWND CreateActionButton(HINSTANCE instance, HWND owner, std::function<void()> on_click);
void SetActionPrompts(HWND button, Prompts prompts);

HWND CreateProgress(HINSTANCE instance, HWND owner, Prompts prompts, std::function<void()> on_stop);
// hold runs from 0 to 1 while the player holds the stop control.
void SetProgress(HWND progress, std::wstring heading, std::wstring detail, double hold);

// The notice closes itself after the given time.
HWND CreateNotice(HINSTANCE instance, HWND owner, std::wstring text, UINT milliseconds);

// Keeps a panel at the owner's lower-left corner.
void PlaceBottomLeft(HWND panel, HWND owner);

} // namespace bulk_refine::ui
