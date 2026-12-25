#include "Extension/Skater/drawn_over.h"
#include <array>
#include <iostream>
#include <stdexcept>

namespace {
using Bone = std::array<float, 12>;
using Over = dingosdk::skater_animation::DrawnOver<Bone>;
void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
constexpr std::uintptr_t skater = 0x1000, other = 0x2000, hips_at = 0x9000;
constexpr Bone posed{1, 1, 1, 0, 0, 0, 0, 1}, turned{1, 1, 1, 0, 0, 1, 0, 0}, newer{1, 1, 1, 0, 1, 0, 0, 0};

// The usual way: written for a render, put back when that render is drawn, once.
void put_back_when_drawn() {
    Over over;
    check(!over.take(skater), "Nothing written: nothing to put back");
    over.wrote(skater, hips_at, posed, turned);
    check(!over.take(other), "Another skater drawn: not theirs");
    check(over.held() && over.held()->still_there(hips_at, turned), "Seen, and left to be taken");
    const auto back = over.take(skater);
    check(!over.held(), "Taken: no longer held");
    check(back && back->at == hips_at && back->game == posed, "Drawn: the game's own goes back where it was");
    check(!over.take(skater), "Once only");
}
// A render never drawn: the next render takes it as it starts, so when that one is drawn, having turned nothing, there is
// nothing old to write over its pose.
void a_render_never_drawn() {
    Over over;
    over.wrote(skater, hips_at, posed, turned);
    const auto left = over.take(skater); // the next render starting
    check(left && left->still_there(hips_at, turned), "Still in the buffer: the game's own goes back");
    check(!left->still_there(hips_at, newer), "The game posed the bone since: left as it is");
    check(!left->still_there(hips_at + 0x100, turned), "Another buffer: left as it is");
    check(!over.take(skater), "That render drawn: nothing old put over it");
}
} // namespace

int main() {
    try {
        put_back_when_drawn();
        a_render_never_drawn();
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
    std::cout << "drawn over tests passed\n";
    return 0;
}
