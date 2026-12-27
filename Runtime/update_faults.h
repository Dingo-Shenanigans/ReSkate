#pragma once
#include <cstdint>

namespace dingosdk::runtime {
// Whether errors in the client's update stop it for the rest of the run. One can be of the moment: no memory
// left while a map loads, or a file another program holds. The next update may not meet it, and to stop at the
// first refused every map load and every session until the game was started again. Errors that keep coming do
// stop it.
struct UpdateFaults {
    static constexpr unsigned most = 5;
    static constexpr std::uint64_t within_ms = 60000;
    // An error, at `now`: true when it is one too many.
    constexpr bool add(std::uint64_t now) noexcept {
        if (!count || now - first >= within_ms) count = 0, first = now;
        return ++count >= most;
    }
    unsigned count{};
    std::uint64_t first{}; // of those counted
};
}
