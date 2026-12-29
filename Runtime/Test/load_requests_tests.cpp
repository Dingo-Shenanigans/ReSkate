// When a load that was asked for counts as failed (load_completion.h, ArrivalWait), what an error in the
// client's update does to the loads and commands asked for (request_scheduler.h), and when errors stop the
// update for good (update_faults.h).
#include "Runtime/request_scheduler.h"
#include "Runtime/update_faults.h"
#include "Engine/Game/World/load_completion.h"
#include <cstdio>
#include <stdexcept>

namespace {
using namespace dingosdk::runtime;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

constexpr unsigned level_active = 13, sublevel_active = 21, starting_server = 5, waiting_for_objects = 12;

void arrivals() {
    constexpr auto limit = dingosdk::ArrivalWait::limit_ms;
    {
        // A slow PC: the load alone takes longer than the limit.
        dingosdk::ArrivalWait w;
        check(!w.over(1000, level_active), "the level it was asked from");
        for (std::uint64_t t = 1500; t < 1500 + 4 * limit; t += 500)
            check(!w.over(t, t < 60000 ? starting_server : waiting_for_objects), "loading is not arriving late");
        const auto there = 1500 + 4 * limit;
        check(!w.over(there, level_active), "just there: its content may still come");
        check(!w.over(there + limit - 1, level_active), "and has the whole limit to");
        check(w.over(there + limit, level_active), "after that it has failed");
    }
    {
        dingosdk::ArrivalWait w;
        check(!w.over(0, level_active) && w.over(limit, level_active), "a client that never leaves its level: counted from the request");
    }
    {
        // A custom map: its root level is up for a moment before the map itself loads.
        dingosdk::ArrivalWait w;
        check(!w.over(0, level_active) && !w.over(100, starting_server) && !w.over(limit, level_active), "the root level");
        check(!w.over(limit + 500, 15) && !w.over(3 * limit, sublevel_active), "then the map, which starts over");
        check(w.over(4 * limit, sublevel_active), "and has the limit too");
    }
}

void errors() {
    using Result = UpdateFaults::Result;
    UpdateFaults f;
    for (std::uint64_t i = 0; i < 100; ++i)
        check(f.add(i * (UpdateFaults::within_ms / 2)) == Result::retry, "one now and then never stops it");

    f = {};
    check(f.add(0) == Result::retry, "the first error is reported");
    for (std::uint64_t ms = 1; ms < UpdateFaults::apart_ms; ++ms)
        check(f.add(ms) == Result::repeat, "a burst of errors counts and logs once");
    for (unsigned i = 1; i < UpdateFaults::most; ++i) {
        const auto at = i * UpdateFaults::apart_ms;
        check(f.add(at) == (i + 1 == UpdateFaults::most ? Result::stop : Result::retry), "a lasting error still stops the update");
        if (i + 1 < UpdateFaults::most) check(f.add(at + 1) == Result::repeat, "the next frame is the same error");
    }
    f = {};
    for (unsigned i = 0; i + 1 < UpdateFaults::most; ++i)
        check(f.add(i * UpdateFaults::apart_ms) == Result::retry, "below the limit");
    check(f.add(UpdateFaults::within_ms) == Result::retry, "a new minute starts the count over");
}

void requests() {
    const RequestContext ready{true, true, true, true};
    constexpr std::uint32_t thread = 7;
    {
        // An error while a command runs: the next one still does.
        RequestScheduler s;
        check(s.enqueue(ConsoleRequest{"one"}, ready, thread) && s.enqueue(ConsoleRequest{"two"}, ready, thread), "two commands");
        check(s.take<ConsoleRequest>(thread)->text == "one", "the first begins");
        s.interrupted();
        const auto next = s.take<ConsoleRequest>(thread);
        check(next && next->text == "two", "the second is still to do");
    }
    {
        // An error while the game loads what it was asked for.
        RequestScheduler s;
        check(s.enqueue(LoadRequest{"map"}, ready, thread), "a load");
        s.interrupted();
        check(s.pending_load(), "one that waits still waits");
        check(s.take_load()->asset == "map", "taken");
        s.submitted_load();
        s.interrupted();
        check(s.inflight(), "one on its way is still watched");
        check(!s.enqueue(LoadRequest{"other"}, ready, thread), "so no other is asked for over it");
        s.finish_load();
        check(s.idle(), "until it is there");
    }
    {
        // An error between the two: the game was never asked, so nothing would ever finish it.
        RequestScheduler s;
        check(s.enqueue(LoadRequest{"map"}, ready, thread) && s.take_load(), "a load being prepared");
        s.interrupted();
        check(s.idle() && s.enqueue(LoadRequest{"map"}, ready, thread), "it can be asked for again");
        s.fault();
        check(s.idle(), "and an update that stops for good drops everything");
    }
}
}

int main() {
    try {
        arrivals();
        errors();
        requests();
        std::puts("load request tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "load request test failed: %s\n", error.what());
        return 1;
    }
}
