// The hook service's transactions (Engine/Core/Hooks/hooks.h) while other threads of the process
// are ending. A thread on its way out refuses to be suspended (access denied) before its handle is
// signaled. A transaction that met one failed at once, and in a game launch of 2026-11-26 that
// cost the overlay its swapchain hooks for the whole session. Here one thread starts short-lived
// threads as fast as it can, with at most most_unrun of them not yet run, while a hook is attached
// and detached over and over, and every transaction has to succeed. With the hook service as it
// was, 6 to 15 transactions in a hundred were refused on the PC this was written on.
#include "Engine/Core/Hooks/hooks.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <system_error>
#include <thread>

namespace {
int failures = 0;

void expect(bool condition, const char* what) {
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}

using Function = int (*)(int);
std::atomic<Function> original{};

// Not inlined, and long enough for Detours to place its jump.
__declspec(noinline) int target(int value) {
    volatile int a = value;
    volatile int b = 3;
    return a * b + 1;
}

int replacement(int value) { return original.load()(value) + 1000; }

// The loop's threads that have been started and have not run yet, and how many of them there may
// be (main() says why). Not main()'s own: a thread can still be on its way when main() returns.
std::atomic<int> unrun{};
constexpr int most_unrun = 1024;

// What the service says its transactions met (hooks.h, HookRetries), added up. The observer runs
// on the thread that made the hook call, which here is always the main one.
unsigned met = 0, started_over = 0;
unsigned long long waited_us = 0, longest_wait_us = 0;
void observe(const dingosdk::HookRetries& retries, dingosdk::HookStatus) {
    ++met;
    started_over += retries.tries;
    waited_us += retries.waited_us;
    if (retries.longest_wait_us > longest_wait_us) longest_wait_us = retries.longest_wait_us;
}
} // namespace

int main() {
    using namespace dingosdk;
    const auto ready = hook_initialize();
    expect(ready == HookOk || ready == HookAlreadyInitialized, "the hook service starts");
    void* relay{};
    const auto at = reinterpret_cast<void*>(&target);
    expect(hook_prepare(at, reinterpret_cast<void*>(&replacement), &relay) == HookOk && relay, "the hook is prepared");
    if (failures) return 1;
    original.store(reinterpret_cast<Function>(relay));
    hook_observe_retries(&observe);

    std::atomic<bool> stop{false};
    std::atomic<unsigned> started{};
    std::thread starter([&] {
        // The starter is held to most_unrun threads that have not run yet. Left alone it outruns
        // its threads even on an idle PC, and that backlog is what the loop lives on: a snapshot
        // then lists about 2,800 threads of this process (7,861 at most), a transaction has to
        // suspend every one, and some of them are ending. With every CPU busy the backlog kept
        // growing: beside 16 busy loops on 8 CPUs (2026-12-02) the test process held 873
        // thousand threads ten minutes in, and the PC answered almost nothing for an hour and a
        // half, until the process had been ended. Held to 1024, a snapshot lists about 2,000
        // threads on the idle PC; the service set back to one try and no wait, which is how it
        // was, still has 19 to 30 of the 200 transactions refused; and beside 16 busy loops no
        // snapshot listed more than 1,601 threads of the process and the loop took about a
        // minute. Held to 64 (about 133 threads listed), the service as it was had none of 200
        // transactions refused, so the loop would no longer test anything; hence 1024.
        while (!stop.load()) {
            if (unrun.load() >= most_unrun) { std::this_thread::yield(); continue; }
            ++unrun;
            // A thread that cannot be made is not this test's failure: try again.
            try { std::thread([] { --unrun; }).detach(); started.fetch_add(1); }
            catch (const std::system_error&) { --unrun; std::this_thread::yield(); }
        }
    });

    // 100 rounds are 200 transactions: about 30 s and a million threads on an idle PC with 8
    // CPUs, about a minute and ten thousand threads beside 16 busy loops, about two minutes
    // beside 32. The service as it was had 19 to 30 of them refused in four runs with this bound
    // (12 to 24 in seven runs without it).
    constexpr int rounds = 100;
    unsigned refused = 0, wrong = 0;
    HookStatus first_status = HookOk;
    HookFailure first{};
    const auto note = [&](HookStatus status) {
        if (!refused++) { first_status = status; first = hook_last_failure(); }
    };
    const auto before = started.load();
    const auto began = std::chrono::steady_clock::now();
    for (int round = 0; round < rounds; ++round) {
        const auto on = hook_enable(at);
        if (on != HookOk) { note(on); continue; }
        if (target(2) != 1007) ++wrong;
        // A refused detach leaves the hook attached; the next round's attach then answers at once.
        const auto off = hook_disable(at);
        if (off != HookOk) note(off);
        else if (target(2) != 7) ++wrong;
    }
    const auto during = started.load() - before;
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
    stop.store(true);
    starter.join();

    std::printf("%d rounds in %lld ms while %u threads started and ended: %u transaction(s) refused\n", rounds,
        static_cast<long long>(took), during, refused);
    // Printed, not judged: how often a transaction meets an ending thread depends on the PC.
    std::printf("%u hook call(s) met a thread that was ending: %u tries started over; waited %.3f ms in all, %.3f ms at the longest\n",
        met, started_over, static_cast<double>(waited_us) / 1000.0, static_cast<double>(longest_wait_us) / 1000.0);
    if (refused)
        std::printf("first refusal: status=%ld (%s), operation=%s error=%ld thread=%lu\n", static_cast<long>(first_status),
            hook_status_string(first_status), first.operation, static_cast<long>(first.error),
            static_cast<unsigned long>(first.thread_id));
    // About ten thousand a round on an idle PC, about a hundred with every CPU busy; ten a round
    // is the least that still tests anything.
    expect(during >= 10u * static_cast<unsigned>(rounds), "threads kept starting and ending during the transactions");
    expect(refused == 0, "no transaction is refused by a thread that is ending");
    expect(wrong == 0, "the hook runs while attached and the original while detached");
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("hooks while threads end: all passed\n");
    return 0;
}
