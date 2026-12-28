#include "Extension/World/still_side.h"
#include <iostream>
#include <stdexcept>

namespace {
using namespace dingosdk::world_holes;
void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
constexpr int dynamic = motion(true, false), keyframed = motion(false, true), fixed = motion(false, false);

// The moving body against the level, a moving level piece or a guarded collision copy: the other is the still side, the
// one the holes and guards look at, whichever of the two the contact names first.
void the_one_that_moves_more_is_the_mover() {
    check(motion(true, true) == dynamic, "A body that is both is dynamic");
    check(still_side(dynamic, fixed) == Still::second && still_side(fixed, dynamic) == Still::first, "A board against the level");
    check(still_side(keyframed, fixed) == Still::second && still_side(fixed, keyframed) == Still::first,
          "The skater on foot against the level");
    // (Both taken for moving, these two were left solid in a hole.)
    check(still_side(dynamic, keyframed) == Still::second && still_side(keyframed, dynamic) == Still::first,
          "A board against a moving level piece or a guarded copy");
    check(still_side(dynamic, keyframed, false, true) == Still::second, "A board against a guarded copy");
}
// Two that move alike: nothing to the pass, but for a guarded one of two keyframed.
void two_alike() {
    check(still_side(fixed, fixed) == Still::neither, "Two pieces of the level");
    check(still_side(dynamic, dynamic) == Still::neither, "Two boards");
    check(still_side(keyframed, keyframed) == Still::neither, "Two keyframed bodies, neither guarded");
    check(still_side(keyframed, keyframed, false, true) == Still::second && still_side(keyframed, keyframed, true, false) == Still::first,
          "The skater on foot against a guarded copy: the copy is the still side");
    check(still_side(keyframed, keyframed, true, true) == Still::neither, "Two guarded copies");
    check(still_side(fixed, fixed, true, false) == Still::neither, "Guarded matters only between keyframed ones");
}
}

int main() {
    try {
        the_one_that_moves_more_is_the_mover();
        two_alike();
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
    std::cout << "still side tests passed\n";
    return 0;
}
