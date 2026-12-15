#pragma once

#include "control_bindings.hpp"
#include <SDL.h>
#include <string_view>

namespace sote::switch_n64 {
enum class Layout { Other, Switch, Stick, StickTriggerR };

inline Layout identify(uint16_t vendor, uint16_t product, std::string_view name,
                       bool right_stick, bool switch_buttons, bool trigger_r = false) {
    if (!(vendor == 0x057e && product == 0x2019) &&
        name != "Nintendo N64 Controller" && name != "NSO N64 Controller")
        return Layout::Other;
    if (switch_buttons) return Layout::Switch;
    if (!right_stick) return Layout::Other;
    return trigger_r ? Layout::StickTriggerR : Layout::Stick;
}

inline Layout detect(SDL_GameController* pad) {
    // Steam Input may report the physical device IDs over a virtual layout.
#if SDL_VERSION_ATLEAST(2, 26, 0)
    Uint16 vendor = 0, product = 0, version = 0;
    SDL_GetJoystickGUIDInfo(SDL_JoystickGetGUID(SDL_GameControllerGetJoystick(pad)),
                            &vendor, &product, &version, nullptr);
    if (vendor == 0x28de && product == 0x11ff) return Layout::Other;
#ifdef __APPLE__
    if (vendor == 0x045e && product == 0x028e && version == 0) return Layout::Other;
#endif
#endif
    const char* name = SDL_GameControllerName(pad);
    return identify(SDL_GameControllerGetVendor(pad), SDL_GameControllerGetProduct(pad),
        name ? name : "",
        SDL_GameControllerHasAxis(pad, SDL_CONTROLLER_AXIS_RIGHTX) &&
        SDL_GameControllerHasAxis(pad, SDL_CONTROLLER_AXIS_RIGHTY),
        SDL_GameControllerHasButton(pad, SDL_CONTROLLER_BUTTON_X) &&
        SDL_GameControllerHasButton(pad, SDL_CONTROLLER_BUTTON_Y) &&
        SDL_GameControllerHasButton(pad, SDL_CONTROLLER_BUTTON_BACK) &&
        SDL_GameControllerHasAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT),
        !SDL_GameControllerHasButton(pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) &&
        SDL_GameControllerHasAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT));
}

// Send physical N64 buttons to the original game's per-level action table.
// SDL2 HIDAPI exposes the four C buttons as Switch Pro controls (#53).
inline uint16_t buttons(Layout layout, const control_bindings::PhysicalInput& p) {
    if (layout == Layout::Other || !p.connected) return 0;
    const auto& b = p.buttons;
    const auto& a = p.axes;
    uint16_t result = 0;
    if (b[SDL_CONTROLLER_BUTTON_A]) result |= 0x8000;
    if (b[SDL_CONTROLLER_BUTTON_B]) result |= 0x4000;
    if (b[SDL_CONTROLLER_BUTTON_START]) result |= 0x1000;
    if (b[SDL_CONTROLLER_BUTTON_DPAD_UP]) result |= 0x0800;
    if (b[SDL_CONTROLLER_BUTTON_DPAD_DOWN]) result |= 0x0400;
    if (b[SDL_CONTROLLER_BUTTON_DPAD_LEFT]) result |= 0x0200;
    if (b[SDL_CONTROLLER_BUTTON_DPAD_RIGHT]) result |= 0x0100;
    if (b[SDL_CONTROLLER_BUTTON_LEFTSHOULDER]) result |= 0x20;
    if (b[SDL_CONTROLLER_BUTTON_RIGHTSHOULDER]) result |= 0x10;
    if (a[SDL_CONTROLLER_AXIS_TRIGGERLEFT] > 8000) result |= 0x2000;
    if (layout == Layout::Switch) {
        if (b[SDL_CONTROLLER_BUTTON_Y]) result |= 8;
        if (a[SDL_CONTROLLER_AXIS_TRIGGERRIGHT] > 8000) result |= 4;
        if (b[SDL_CONTROLLER_BUTTON_X]) result |= 2;
        if (b[SDL_CONTROLLER_BUTTON_BACK]) result |= 1;
        if (b[SDL_CONTROLLER_BUTTON_LEFTSTICK]) result |= 0x2000; // ZR
    } else {
        if (a[SDL_CONTROLLER_AXIS_RIGHTY] < -16384) result |= 8;
        if (a[SDL_CONTROLLER_AXIS_RIGHTY] > 16384) result |= 4;
        if (a[SDL_CONTROLLER_AXIS_RIGHTX] < -16384) result |= 2;
        if (a[SDL_CONTROLLER_AXIS_RIGHTX] > 16384) result |= 1;
        if (a[SDL_CONTROLLER_AXIS_TRIGGERRIGHT] > 8000)
            result |= layout == Layout::StickTriggerR ? 0x10 : 0x2000;
    }
    return result;
}
}
