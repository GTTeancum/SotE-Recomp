// Link with xbox/src/blaster_pose.cpp, using the host mutex implementation.
#include "blaster_pose.h"
#include "first_person_blaster.hpp"
#include "rdram_guard.h"
#include <cassert>
#include <cstring>

unsigned xb_rdram_committed_limit = XB_RDRAM_LIVE;
static uint8_t ram[XB_RDRAM_LIVE];

int main() {
    constexpr uint32_t player = 0x80200000;
    auto word = [](uint32_t address, uint32_t value) {
        std::memcpy(ram + (address & 0x7fffff), &value, 4);
    };
    auto half = [](uint32_t address, uint16_t value) {
        std::memcpy(ram + ((address & 0x7fffff) ^ 2), &value, 2);
    };
    auto check = [&](bool visible, bool train = false) {
        xb_update_blaster(ram, player, train);
        auto pose = sote::first_person_blaster::animation.current();
        assert(pose.visible == visible);
        assert(pose.player == (visible ? player : 0));
    };

    word(0x80112B30, player);
    word(0x800DD2B0, 2);
    word(player + 0xB4, 0x42c80000); // 100 health
    for (unsigned slot = 0; slot < 6; ++slot) {
        half(player + 0xB8, slot);
        half(0x8018DDE8, 0);
        check(true);
    }
    half(0x8018DDE8, 1);
    check(false);
    half(0x8018DDE8, 0);
    half(player + 0xB8, 6);
    check(false);
    half(player + 0xB8, 0xffff);
    check(false);
    half(player + 0xB8, 1);
    word(player + 0xB4, 0);
    check(false);
    word(player + 0xB4, 0x42c80000);
    word(0x800DEB78, 0x3f800000);
    check(false);
    word(0x800DEB78, 0);
    check(true);

    // The train uses a separate actor and camera with a combined wrist mesh.
    word(player, 0x48756D54);
    word(0x800D08A8, 4);
    check(true, true);
    word(player + 0x74, 0x400);
    check(false, true);
}
