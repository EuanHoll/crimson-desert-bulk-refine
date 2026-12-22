#include "playstation_input.h"

#include <array>
#include <cstdlib>
#include <iostream>

int main(int argc, char**) {
    using bulk_refine::DecodePlayStationButtons;
    if (argc > 1) {
        if (bulk_refine::PlayStationConnected()) {
            std::cout << "Native PlayStation controller opened via HID.\n";
            return EXIT_SUCCESS;
        }
        return EXIT_FAILURE;
    }
    std::array<unsigned char, 64> usb{};
    usb[0] = 1;
    usb[9] = 0xc0;
    std::array<unsigned char, 78> bluetooth{};
    bluetooth[0] = 0x31;
    bluetooth[10] = 0xc0;
    std::array<unsigned char, 10> simple{};
    simple[0] = 1;
    simple[6] = 0xc0;
    const auto stick_clicks = [](std::uint16_t product, std::span<const unsigned char> report) {
        const auto decoded = DecodePlayStationButtons(product, report);
        return decoded && decoded->shortcut && !decoded->back;
    };
    if (!stick_clicks(0x0ce6, usb) || !stick_clicks(0x0df2, bluetooth) ||
        !stick_clicks(0x0ce6, simple) || !stick_clicks(0x09cc, simple)) {
        return EXIT_FAILURE;
    }
    simple[6] = 0x80;
    simple[5] = 0x48;
    const auto cancel = DecodePlayStationButtons(0x0ce6, simple);
    usb[8] = 0x25;
    const auto confirm = DecodePlayStationButtons(0x0ce6, usb);
    usb[8] = 0x02;
    const auto right = DecodePlayStationButtons(0x0ce6, usb);
    if (!right || !right->right || right->left || right->up || right->down) {
        return EXIT_FAILURE;
    }
    if (!cancel || cancel->shortcut || !cancel->back || cancel->confirm || cancel->up || cancel->down ||
        !confirm || !confirm->confirm || !confirm->down || confirm->back ||
        !confirm->left || confirm->right || cancel->left || cancel->right ||
        DecodePlayStationButtons(0x1234, simple).has_value() ||
        DecodePlayStationButtons(0x0ce6, std::span(simple).first(6)).has_value()) {
        return EXIT_FAILURE;
    }
}
