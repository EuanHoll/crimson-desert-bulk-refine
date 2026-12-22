#pragma once

#include <cstdint>
#include <optional>
#include <span>

namespace bulk_refine {

struct ControllerButtons {
    bool shortcut = false;
    bool confirm = false;
    bool back = false;
    bool up = false;
    bool down = false;
    bool left = false;
    bool right = false;
};

// None means the packet is unrelated or truncated.
std::optional<ControllerButtons> DecodePlayStationButtons(std::uint16_t product,
                                                          std::span<const unsigned char> report);
ControllerButtons ReadPlayStationButtons();
bool PlayStationConnected();

} // namespace bulk_refine
