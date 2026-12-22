#include "playstation_input.h"

#include <hidapi.h>
#include <chrono>
#include <cstddef>
#include <memory>
#include <vector>

namespace bulk_refine {
namespace {

constexpr unsigned short sony_vendor = 0x054c;
constexpr unsigned char both_sticks = 0xc0;
using Clock = std::chrono::steady_clock;

bool IsDualSense(std::uint16_t product) {
    return product == 0x0ce6 || product == 0x0df2;
}

bool IsDualShock4(std::uint16_t product) {
    return product == 0x05c4 || product == 0x09cc;
}

struct Controller {
    std::unique_ptr<hid_device, decltype(&hid_close)> handle;
    std::uint16_t product;
    ControllerButtons buttons;
    Clock::time_point last_input{};
};

struct ConnectedControllers {
    Clock::time_point scan_again{};
    std::vector<Controller> devices;

    void Update(Clock::time_point now) {
        if (now < scan_again) {
            return;
        }
        scan_again = now + std::chrono::seconds(2);
        if (!devices.empty()) {
            return;
        }
        std::unique_ptr<hid_device_info, decltype(&hid_free_enumeration)> list(
            hid_enumerate(sony_vendor, 0), hid_free_enumeration);
        for (auto* device = list.get(); device; device = device->next) {
            if (device->usage_page != 1 || (device->usage != 4 && device->usage != 5) ||
                (!IsDualSense(device->product_id) && !IsDualShock4(device->product_id))) {
                continue;
            }
            if (auto* handle = hid_open_path(device->path)) {
                devices.push_back({{handle, hid_close}, device->product_id});
            }
        }
    }
};

ConnectedControllers& Controllers() {
    static thread_local ConnectedControllers connected;
    return connected;
}

} // namespace

std::optional<ControllerButtons> DecodePlayStationButtons(std::uint16_t product,
                                                          std::span<const unsigned char> report) {
    if (report.empty()) {
        return std::nullopt;
    }
    // SDL's PS4/PS5 drivers document the Sony report headers and button byte
    // layouts for USB and Bluetooth. The stick clicks occupy bits 6 and 7.
    std::size_t byte = 0;
    if (IsDualSense(product)) {
        if (report[0] == 0x31 && report.size() >= 78) {
            byte = 10;
        } else if (report[0] == 0x01 && report.size() == 10) {
            byte = 6;
        } else if (report[0] == 0x01 && report.size() >= 64) {
            byte = 9;
        }
    } else if (IsDualShock4(product)) {
        if (report[0] == 0x11 && report.size() >= 78) {
            byte = 8;
        } else if (report[0] == 0x01 && report.size() >= 10) {
            byte = 6;
        }
    }
    if (byte == 0 || byte >= report.size()) {
        return std::nullopt;
    }
    const auto face = report[byte - 1];
    const auto direction = face & 0x0f;
    return ControllerButtons{
        (report[byte] & both_sticks) == both_sticks,
        (face & 0x20) != 0,
        (face & 0x40) != 0,
        direction == 0 || direction == 1 || direction == 7,
        direction >= 3 && direction <= 5,
        direction >= 5 && direction <= 7,
        direction >= 1 && direction <= 3,
    };
}

bool PlayStationConnected() {
    auto& connected = Controllers();
    connected.Update(Clock::now());
    return !connected.devices.empty();
}

ControllerButtons ReadPlayStationButtons() {
    const auto now = Clock::now();
    auto& connected = Controllers();
    connected.Update(now);
    ControllerButtons pressed;
    for (auto it = connected.devices.begin(); it != connected.devices.end();) {
        unsigned char data[128]{};
        int count = 0;
        for (unsigned packet = 0; packet < 32; ++packet) {
            count = hid_read_timeout(it->handle.get(), data, sizeof data, 0);
            if (count <= 0) {
                break;
            }
            const auto state = DecodePlayStationButtons(it->product, {data, static_cast<std::size_t>(count)});
            if (state) {
                it->buttons = *state;
                it->last_input = now;
            }
        }
        if (count < 0) {
            it = connected.devices.erase(it);
            continue;
        }
        if (now - it->last_input < std::chrono::milliseconds(250)) {
            pressed.shortcut |= it->buttons.shortcut;
            pressed.confirm |= it->buttons.confirm;
            pressed.back |= it->buttons.back;
            pressed.up |= it->buttons.up;
            pressed.down |= it->buttons.down;
            pressed.left |= it->buttons.left;
            pressed.right |= it->buttons.right;
        }
        ++it;
    }
    return pressed;
}

} // namespace bulk_refine
