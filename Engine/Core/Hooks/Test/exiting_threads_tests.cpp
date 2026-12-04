// The hook service's transactions (Engine/Core/Hooks/hooks.h) while other threads of the process
// are ending. A thread on its way out refuses to be suspended (access denied) before its handle is
// signaled. A transaction that met one failed unless that thread had ended by the time the service
// looked, and on its fourth try whatever the thread had done. In a game launch of 2026-11-26 that
// cost the overlay its swapchain hooks for the whole session. Here one thread starts short-lived
// threads as fast as it can, with at most most_unrun of them not yet run, while a hook is attached
// and detached over and over, and every transaction has to succeed. The hook service as it was
// had transactions refused in most runs of this loop; main() has the counts.
//
// Before that loop come cases that need no luck, about a thread the service cannot open.
// Thread ids are shared by every process and are given out again, so the id of a thread of this
// process that ended after the service's snapshot can by then name a thread of another process,
// and one that this process may not open answers access denied. The service took that for a
// thread of ours refusing and failed the transaction with "open thread", error 5. A review run of
// the loop met that refusal while a build kept the CPU busy (#486, 2026-12-02), and a reused id
// is its likely cause: the longer the time between the snapshot and the open, the more ids come
// round. On an idle PC the loop has not met it, so here the snapshot is made stale on purpose:
// once, it lists the id of another process's thread that refuses to be opened as a thread of
// this process, and the transaction has to go through. A thread that really is this process's
// and cannot be opened has to fail the transaction as it did before, at once when it cannot even
// be waited for and after the service's wait when it can. For this the test puts a
// hook on Thread32Next in its own process and opens threads of other processes to find one that
// refuses; it changes nothing outside this process.
#include "Engine/Core/Hooks/hooks.h"

#include <TlHelp32.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <system_error>
#include <thread>
#include <vector>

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

// What the service says its transactions met (hooks.h, HookRetries), added up, and what the last
// hook call met, which is cleared before each call. Ids that had passed to another process are
// counted apart from the calls that met an ending thread. The observer runs on the thread that
// made the hook call, which here is always the main one.
unsigned met = 0, started_over = 0, reused = 0;
unsigned long long waited_us = 0, longest_wait_us = 0;
dingosdk::HookRetries last_met{};
void observe(const dingosdk::HookRetries& retries, dingosdk::HookStatus) {
    if (retries.tries || retries.waited_us) ++met;
    reused += retries.reused_ids;
    started_over += retries.tries;
    waited_us += retries.waited_us;
    if (retries.longest_wait_us > longest_wait_us) longest_wait_us = retries.longest_wait_us;
    last_met = retries;
}

// Whether the thread answers access denied to the open the service makes (hooks.cpp, collect()).
bool refuses(DWORD thread_id) {
    const auto thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT |
        THREAD_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, thread_id);
    if (thread) { CloseHandle(thread); return false; }
    return GetLastError() == ERROR_ACCESS_DENIED;
}

// The ids of up to `most` threads of other processes that refuse. Every account finds some: the
// System process is a protected one, whose threads give their context to no ordinary process
// whatever its privileges, and its threads come early in a snapshot (after the Idle process's,
// which have no id and are passed over).
std::vector<DWORD> strangers(std::size_t most) {
    std::vector<DWORD> found;
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return found;
    THREADENTRY32 entry{}; entry.dwSize = sizeof(entry);
    if (Thread32First(snapshot, &entry)) do {
        if (entry.th32OwnerProcessID != GetCurrentProcessId() && entry.th32ThreadID && refuses(entry.th32ThreadID))
            found.push_back(entry.th32ThreadID);
    } while (found.size() < most && Thread32Next(snapshot, &entry));
    CloseHandle(snapshot);
    return found;
}

// The stale snapshot. While `stale` holds an id, the next entry Thread32Next gives this thread
// for that id says the thread is this process's, once: what the service's snapshot says of an id
// that was ours when it was taken. The snapshot the service takes after that tells the truth.
using Next = BOOL (WINAPI*)(HANDLE, LPTHREADENTRY32);
std::atomic<Next> real_next{};
std::atomic<DWORD> stale{}, stale_for{};
BOOL WINAPI stale_next(HANDLE snapshot, LPTHREADENTRY32 entry) {
    const auto more = real_next.load()(snapshot, entry);
    auto id = more && stale_for.load() == GetCurrentThreadId() ? entry->th32ThreadID : 0;
    if (id && stale.compare_exchange_strong(id, 0)) entry->th32OwnerProcessID = GetCurrentProcessId();
    return more;
}

// A thread that is this process's and cannot be opened fails the transaction, as it did before.
// There are two kinds. One grants nothing to anybody: the service cannot even wait for it and
// fails at once. The other grants only waiting for it (`waitable`), which is all the service can
// tell of a thread that is ending: it is waited for until the service's bound is used up
// (hooks.cpp, exiting_wait_ms), and since it lives on, the transaction fails then.
void own_thread_refuses(void* at, bool waitable) {
    using namespace dingosdk;
    SECURITY_DESCRIPTOR descriptor{};
    // An empty list, with room for the one entry of the second kind: everybody may wait.
    alignas(DWORD) unsigned char room[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE]{};
    const auto list = reinterpret_cast<ACL*>(room);
    alignas(DWORD) unsigned char everybody[SECURITY_MAX_SID_SIZE]{};
    DWORD everybody_size = sizeof(everybody);
    const auto leave = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    expect(leave && InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) &&
        InitializeAcl(list, sizeof(room), ACL_REVISION) &&
        (!waitable || (CreateWellKnownSid(WinWorldSid, nullptr, everybody, &everybody_size) &&
            AddAccessAllowedAce(list, ACL_REVISION, SYNCHRONIZE, everybody))) &&
        SetSecurityDescriptorDacl(&descriptor, TRUE, list, FALSE),
        "a security descriptor that grants nothing, or only waiting, is made");
    SECURITY_ATTRIBUTES closed{sizeof(closed), &descriptor, FALSE};
    DWORD own_id{};
    const auto own = failures ? nullptr : CreateThread(&closed, 0,
        [](void* event) -> DWORD { WaitForSingleObject(event, INFINITE); return 0; }, leave, 0, &own_id);
    if (!failures) expect(own != nullptr, "a thread of this process that may not be opened starts");
    if (!own) { if (leave) CloseHandle(leave); return; }
    if (!refuses(own_id))
        // The debug privilege opens a thread whatever its security descriptor says.
        std::printf("a thread of ours that %s: not tested, this account opens it (debug privilege)\n",
            waitable ? "can only be waited for" : "cannot be opened");
    else {
        last_met = {};
        const auto refused = hook_enable(at);
        const auto why = hook_last_failure();
        expect(refused != HookOk, waitable ? "a thread of this process that can only be waited for fails the transaction"
            : "a thread of this process that cannot be opened fails the transaction");
        expect(std::strcmp(why.operation, "open thread") == 0 && why.error == ERROR_ACCESS_DENIED && why.thread_id == own_id,
            "the failure names that thread, \"open thread\" and access denied");
        expect((last_met.waited_us != 0) == waitable, waitable ? "the service waited for that thread before it failed"
            : "the service did not wait for a thread it cannot wait for");
        expect(target(2) == 7, "the refused hook is not attached");
        if (refused == HookOk) hook_disable(at);
    }
    SetEvent(leave);
    WaitForSingleObject(own, INFINITE);
    CloseHandle(own);
    CloseHandle(leave);
}

// An id that the service's snapshot lists here and that by now names a thread of another process
// which refuses to be opened does not fail the transaction.
void stale_snapshot(void* at) {
    using namespace dingosdk;
    // The stale snapshot goes in through the service itself: a hook on Thread32Next.
    void* relay{};
    const auto next_at = reinterpret_cast<void*>(&Thread32Next);
    expect(hook_prepare(next_at, reinterpret_cast<void*>(&stale_next), &relay) == HookOk && relay, "the hook on Thread32Next is prepared");
    if (failures) return;
    real_next.store(reinterpret_cast<Next>(relay));
    expect(hook_enable(next_at) == HookOk, "the hook on Thread32Next is attached");
    stale_for.store(GetCurrentThreadId());
    // A stranger can end before the service lists it, so the case counts with the first one that
    // the service was shown and that still refuses afterwards.
    bool tested = false;
    if (!failures) for (const auto id : strangers(5)) {
        stale.store(id);
        last_met = {};
        const auto through = hook_enable(at);
        const auto failed = hook_last_failure();
        const auto passed_over = last_met.reused_ids;
        const bool shown = stale.exchange(0) == 0;
        if (through == HookOk) expect(target(2) == 1007 && hook_disable(at) == HookOk, "the hook attaches and detaches past the stale id");
        // Said whichever stranger it was with: a refusal does not go by without a line.
        else
            std::printf("refused: status=%ld (%s), operation=%s error=%ld thread=%lu\n", static_cast<long>(through),
                hook_status_string(through), failed.operation, static_cast<long>(failed.error),
                static_cast<unsigned long>(failed.thread_id));
        if (!shown || !refuses(id)) continue;
        tested = true;
        expect(through == HookOk, "an id that passed to a thread of another process does not fail the transaction");
        // At least: beside a busy PC another id can have come round in the same call.
        if (through == HookOk) expect(passed_over >= 1, "the service says it passed that id over");
        break;
    }
    expect(tested, "a thread of another process that refuses to be opened was shown to the service");
    expect(hook_remove(next_at) == HookOk, "the hook on Thread32Next is taken away");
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
    own_thread_refuses(at, false);
    if (!failures) own_thread_refuses(at, true);
    if (!failures) stale_snapshot(at);
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    // The loop's sums are its own: the stale id above was put there by this test.
    met = started_over = reused = 0;
    waited_us = longest_wait_us = 0;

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
        // threads on the idle PC, and under load the process stays small: counted every 3 s, it
        // held 1,778 threads at most beside 16 busy loops, 1,939 beside 32 and 2,937 beside a
        // build.
        // The bound has not cost the loop what it catches (idle PC, 2026-12-03, of the 200
        // transactions of a run). The service as it was when this test was written (upstream
        // 086fb03e: up to four tries, and it gave up at once unless the thread that refused had
        // ended by the time it looked) had 3, 4, 1 and 1 refused with the bound and 1, 2, 0 and 5
        // without. A service set to one try and no wait, which fails at every refusal, had 19 to
        // 30 in four runs with the bound and 24 in one without. Held to 64 (about 133 threads
        // listed), the one-try service had none refused in a run, so the loop would no longer
        // test anything; hence 1024.
        // What this loop tests is the thread that is ending. It is not what tests the reused id:
        // in 57 runs beside a build, beside 8, 16 and 32 busy loops and beside a build and 8 busy
        // loops (2026-12-03) it met none, by the count printed below, which is why that case is
        // forced before the loop.
        while (!stop.load()) {
            if (unrun.load() >= most_unrun) { std::this_thread::yield(); continue; }
            ++unrun;
            // A thread that cannot be made is not this test's failure: try again.
            try { std::thread([] { --unrun; }).detach(); started.fetch_add(1); }
            catch (const std::system_error&) { --unrun; std::this_thread::yield(); }
        }
    });

    // 100 rounds are 200 transactions: about 30 s and a million threads on an idle PC with 8
    // CPUs, about 40 s (63 at most) and three to twenty-two thousand threads beside 16 busy
    // loops, about 90 s (129 at most) beside 32. What the service as it was had refused of the
    // 200 is with the starter above. Its first runs under this loop, without the bound
    // (2026-11-27), had 12 to 21 refused in each of six; the same PC did not come near that on
    // 2026-12-03, and why is not known.
    constexpr int rounds = 100;
    unsigned refused = 0, wrong = 0;
    HookStatus first_status = HookOk;
    HookFailure first{};
    // Every kind of refusal with how often it came, and how many of them came after the service
    // had waited for a thread to end: the first alone does not say what the rest were.
    struct Kind { HookFailure why; unsigned count, after_wait; unsigned long long longest_wait_us; };
    std::vector<Kind> kinds;
    const auto note = [&](HookStatus status) {
        const auto why = hook_last_failure();
        if (!refused++) { first_status = status; first = why; }
        auto kind = kinds.begin();
        while (kind != kinds.end() && (kind->why.error != why.error || std::strcmp(kind->why.operation, why.operation) != 0)) ++kind;
        if (kind == kinds.end()) kind = kinds.insert(kind, {why, 0, 0, 0});
        ++kind->count;
        if (last_met.waited_us) ++kind->after_wait;
        if (last_met.longest_wait_us > kind->longest_wait_us) kind->longest_wait_us = last_met.longest_wait_us;
    };
    const auto before = started.load();
    const auto began = std::chrono::steady_clock::now();
    for (int round = 0; round < rounds; ++round) {
        last_met = {};
        const auto on = hook_enable(at);
        if (on != HookOk) { note(on); continue; }
        if (target(2) != 1007) ++wrong;
        // A refused detach leaves the hook attached; the next round's attach then answers at once.
        last_met = {};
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
    std::printf("%u thread id(s) had passed to a thread of another process that refused to be opened, and were passed over\n", reused);
    if (refused)
        std::printf("first refusal: status=%ld (%s), operation=%s error=%ld thread=%lu\n", static_cast<long>(first_status),
            hook_status_string(first_status), first.operation, static_cast<long>(first.error),
            static_cast<unsigned long>(first.thread_id));
    for (const auto& kind : kinds)
        std::printf("refused %u time(s): operation=%s error=%ld; %u of them after waiting for a thread to end, %.3f ms at the longest\n",
            kind.count, kind.why.operation, static_cast<long>(kind.why.error), kind.after_wait,
            static_cast<double>(kind.longest_wait_us) / 1000.0);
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
