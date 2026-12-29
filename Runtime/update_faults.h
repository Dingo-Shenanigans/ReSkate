#pragma once
#include <cstdint>

namespace dingosdk::runtime {
// Whether errors in the client's update stop it for the rest of the run. One can be of the moment: no memory
// left while a map loads, or a file another program holds. The next update may not meet it, and to stop at the
// first refused every map load and every session until the game was started again. Errors that keep coming do
// stop it.
struct UpdateFaults {
    static constexpr unsigned most = 5;
    static constexpr std::uint64_t within_ms = 60000, apart_ms = 2000;
    enum class Result { repeat, retry, stop };
    // A load or a state change can bring the same error back every frame. Count and log it at most
    // once every two seconds, measured from the last one counted so a lasting fault still stops us.
    constexpr Result add(std::uint64_t now) noexcept {
        if (count && now - last < apart_ms) return Result::repeat;
        if (!count || now - first >= within_ms) count = 0, first = now;
        last = now;
        return ++count >= most ? Result::stop : Result::retry;
    }
    unsigned count{};
    std::uint64_t first{}, last{}; // of those counted
};
}
