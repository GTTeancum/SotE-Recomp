#define SDL_MAIN_HANDLED
#include "switch_n64.hpp"
#include <cassert>

int main() {
    using namespace sote::switch_n64;
    using sote::control_bindings::PhysicalInput;
    const auto hid = identify(0x057e, 0x2019, "", false, true);
    assert(hid == Layout::Switch);
    assert(identify(0, 0, "Nintendo N64 Controller", true, true) == hid);
    assert(identify(0x057e, 0x2009, "Switch Pro", true, true) == Layout::Other);
    assert(identify(0x057e, 0x2019, "", false, false) == Layout::Other);
    PhysicalInput p{};
    p.connected = true;
    assert(buttons(hid, p) == 0);
    auto check = [&](int button, unsigned mask) {
        p.buttons[button] = 1;
        assert(buttons(hid, p) == mask);
        p.buttons[button] = 0;
    };
    check(SDL_CONTROLLER_BUTTON_X, 2);
    check(SDL_CONTROLLER_BUTTON_Y, 8);
    check(SDL_CONTROLLER_BUTTON_BACK, 1);
    check(SDL_CONTROLLER_BUTTON_LEFTSTICK, 0x2000);
    check(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, 0x10);
    check(SDL_CONTROLLER_BUTTON_LEFTSHOULDER, 0x20);
    check(SDL_CONTROLLER_BUTTON_A, 0x8000);
    check(SDL_CONTROLLER_BUTTON_B, 0x4000);
    check(SDL_CONTROLLER_BUTTON_START, 0x1000);
    p.axes[SDL_CONTROLLER_AXIS_TRIGGERRIGHT] = 32767;
    assert(buttons(hid, p) == 4);
    p.axes[SDL_CONTROLLER_AXIS_TRIGGERRIGHT] = 0;
    p.axes[SDL_CONTROLLER_AXIS_TRIGGERLEFT] = 32767;
    check(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, 0x2010);
    const auto stick = identify(0, 0, "NSO N64 Controller", true, false);
    assert(stick == Layout::Stick);
    p.axes[SDL_CONTROLLER_AXIS_TRIGGERLEFT] = 0;
    p.axes[SDL_CONTROLLER_AXIS_RIGHTY] = 32767;
    p.axes[SDL_CONTROLLER_AXIS_RIGHTX] = -32768;
    assert(buttons(stick, p) == 6);
    p.axes[SDL_CONTROLLER_AXIS_RIGHTY] = -32768;
    p.axes[SDL_CONTROLLER_AXIS_RIGHTX] = 32767;
    assert(buttons(stick, p) == 9);
    p.axes[SDL_CONTROLLER_AXIS_TRIGGERRIGHT] = 32767;
    assert(buttons(stick, p) == 0x2009);
    assert(buttons(identify(0x057e, 0x2019, "", true, false, true), p) == 0x19);
    p.connected = false;
    assert(buttons(stick, p) == 0);
}
