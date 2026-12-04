#include "hooks.h"
#include <detours.h>
#include <TlHelp32.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace dingosdk {
namespace {
thread_local HookFailure last_failure;
LONG failure(const char* operation, LONG error, DWORD thread = 0) {
    last_failure = {operation, error, thread}; return error;
}
struct Hook {
    void* target{};
    void* replacement{};
    void* relay{};
    void** original{};
    bool attached{}, queued{};
};
struct Registry {
    std::mutex mutex;
    bool initialized{};
    std::map<void*, Hook*> targets;
    std::vector<std::unique_ptr<Hook>> lifetime;
};
Registry& registry() {
    // Native callbacks can retain originals until process teardown. Deliberately
    // retain their tiny relays; freeing them on remove/shutdown would invalidate
    // function pointers that feature code already published.
    static auto* value = new Registry;
    return *value;
}
HookStatus status(LONG error) { return static_cast<HookStatus>(error); }
bool executable(void* address) {
    MEMORY_BASIC_INFORMATION page{};
    if (!address || !VirtualQuery(address, &page, sizeof(page)) || page.State != MEM_COMMIT ||
        (page.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
    const auto protection = page.Protect & 0xff;
    return protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ ||
        protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
}
HookStatus create_relay(Hook& hook) {
    SYSTEM_INFO system{}; GetSystemInfo(&system);
    const auto page = static_cast<std::size_t>(system.dwPageSize);
    auto* allocation = static_cast<std::byte*>(VirtualAlloc(nullptr, page * 2,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!allocation) return HookOutOfMemory;
    // jmp qword ptr [rip+disp32]. A separate writable page holds the pointer
    // managed by Detours. No register/stack changes, and no RWX code page.
    std::array<std::byte, 6> jump{std::byte{0xff}, std::byte{0x25}};
    const auto displacement = static_cast<std::int32_t>(page - jump.size());
    std::memcpy(jump.data() + 2, &displacement, sizeof(displacement));
    std::memcpy(allocation, jump.data(), jump.size());
    auto** pointer = reinterpret_cast<void**>(allocation + page);
    *pointer = hook.target;
    DWORD old{};
    if (!VirtualProtect(allocation, page, PAGE_EXECUTE_READ, &old) ||
        !FlushInstructionCache(GetCurrentProcess(), allocation, jump.size())) {
        const auto error = GetLastError(); VirtualFree(allocation, 0, MEM_RELEASE); return status(error);
    }
    hook.relay = allocation; hook.original = pointer;
    return HookOk;
}
// How long one hook operation waits in all for threads that refused suspension with access denied
// to finish ending. A thread on its way out refuses before its handle is signaled, and a transaction
// that met one failed at once. In a game launch of 2026-11-26 the runtime's own memory-line thread
// (client_tick.cpp: one detached thread a line) wrote its line 5 ms before the overlay enabled its
// swapchain hooks: the enable failed on that thread ("enlist thread", error 5), the overlay never
// drew, and the plugins' button binds, which read the pad through the overlay's window, did nothing
// in that session. A thread of this process that refuses to be opened gets the same wait. The one
// "open thread" refusal reported (review of #486) was most likely an id that had passed to another
// process's thread, which collect() now tells apart; a thread of ours that took longer to end
// than the 200 ms a wait then was is not ruled out.
// A wait runs with no thread suspended and ends as soon as the thread has, so the bound costs
// nothing unless a thread refuses and does not end; then the operation fails when the bound is
// used up. It is a bound, not what it takes: on an idle PC (Test/exiting_threads_tests.cpp as it
// was in #486, six runs, 188 hook calls that met an ending thread) the longest wait was 0.4 ms,
// and in five of the runs all waits together took under 0.01 ms. But an ending thread needs a
// CPU to finish, and with the CPUs busy it waits its turn: in that test on 8 CPUs (2026-12-03)
// the caller waited up to 163 ms for one thread beside a build of this tree, 188 ms beside a
// build and 8 busy loops, 147 ms beside 16 busy loops (226 ms in one call over two tries) and
// 407 ms beside 32. The caller's own wait for a CPU is in those figures, and no hook call failed
// in any of these runs, about half of them made while the bound was still 200 ms for each wait.
// Waits like these left that bound no room, so it is 2 s now, a margin for heavier load than
// was measured, and it is for the whole operation (ended_within()): at 200 ms for each wait, the
// 16 tries of one transaction could take 3.2 s between them.
constexpr DWORD exiting_wait_ms = 2000;
// How many times a transaction is tried when a thread it met had ended or was ending. Four were not
// enough: with threads ending without pause (Test/exiting_threads_tests.cpp) four tries in a row
// met one once or twice in 800 transactions, which puts it at about one try in five. A thread that
// refuses and has not ended after the wait above still fails the transaction on the spot.
constexpr unsigned transaction_tries = 16;
// What the operation running on this thread has met so far (hooks.h), and who is told.
thread_local HookRetries last_retries;
std::atomic<HookRetryObserver> retry_observer{};
// Whether the thread has ended, waiting for it for what is left of wait_ms: the bound is for the
// whole operation, so what its earlier waits took comes off, and once it is used up the thread is
// only asked. A wait is timed and added to the operation's account. Never called with a thread
// suspended.
bool ended_within(HANDLE thread, DWORD wait_ms, DWORD thread_id) {
    const auto spent_ms = last_retries.waited_us / 1000;
    wait_ms = spent_ms < wait_ms ? static_cast<DWORD>(wait_ms - spent_ms) : 0;
    if (!wait_ms) return WaitForSingleObject(thread, 0) == WAIT_OBJECT_0;
    LARGE_INTEGER from{}, to{}, per_second{};
    QueryPerformanceCounter(&from);
    const bool ended = WaitForSingleObject(thread, wait_ms) == WAIT_OBJECT_0;
    QueryPerformanceCounter(&to);
    QueryPerformanceFrequency(&per_second);
    const auto us = static_cast<unsigned long long>((to.QuadPart - from.QuadPart) * 1000000 / per_second.QuadPart);
    last_retries.waited_us += us;
    last_retries.longest_wait_us = std::max(last_retries.longest_wait_us, us);
    last_retries.thread_id = thread_id;
    return ended;
}
// Where a snapshot taken now lists the id: as a thread of this process, of another, or not at all.
// Of this process also when the snapshot cannot be taken or read to its end: the caller passes a
// thread over only on a clear answer. This is one more snapshot of every thread of the system for
// each id that refuses, taken with no thread suspended; such ids are rare.
enum class Listed { here, elsewhere, nowhere };
Listed listed(DWORD thread_id) {
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return Listed::here;
    THREADENTRY32 entry{}; entry.dwSize = sizeof(entry);
    auto where = Listed::here;
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32ThreadID != thread_id) continue;
            CloseHandle(snapshot);
            return entry.th32OwnerProcessID == GetCurrentProcessId() ? Listed::here : Listed::elsewhere;
        } while (Thread32Next(snapshot, &entry));
        if (GetLastError() == ERROR_NO_MORE_FILES) where = Listed::nowhere;
    }
    CloseHandle(snapshot);
    return where;
}
struct Threads {
    std::vector<HANDLE> handles;
    ~Threads() { for (const auto thread : handles) CloseHandle(thread); }
    LONG collect() {
        const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snapshot == INVALID_HANDLE_VALUE) return failure("enumerate threads", static_cast<LONG>(GetLastError()));
        THREADENTRY32 entry{}; entry.dwSize = sizeof(entry);
        LONG error = NO_ERROR;
        if (!Thread32First(snapshot, &entry)) error = static_cast<LONG>(GetLastError());
        else do {
            if (entry.th32OwnerProcessID != GetCurrentProcessId() || entry.th32ThreadID == GetCurrentThreadId()) continue;
            const auto open = [&] {
                return OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                    FALSE, entry.th32ThreadID);
            };
            auto thread = open();
            if (!thread && GetLastError() == ERROR_ACCESS_DENIED) {
                // Thread ids are shared by every process, and an id is given out again once its
                // thread has ended and the last handle to it is closed (a detached thread's is
                // closed at once). So a thread of this process that ended after the snapshot can
                // have left its id to a thread of another process, and one that this process may
                // not open (a service's, a protected process's) answers access denied here. That
                // is no thread of ours refusing, but the code below took it for one and failed
                // the transaction with "open thread", error 5: at once when that thread refuses
                // SYNCHRONIZE too, after waiting exiting_wait_ms for it when it does not.
                // Test/exiting_threads_tests.cpp forces the case and fails without this check. It
                // is the likely cause of the "open thread", error 5 refusal (the first of four)
                // that that test's loop met while a build kept the CPU busy (review of #486,
                // 2026-12-02): the longer the time between the snapshot and this open, the more
                // ids come round.
                // An id that a snapshot taken now does not list under this process names no
                // thread of ours that can run the code being patched, whether it is another
                // process's by now or a thread of ours that has left the list on its way out, so
                // it is passed over; one that is another process's is counted for whoever
                // observes (hooks.h, HookRetries), since nothing else would show it happened. One
                // that is listed here is opened once more, for the id may be back with a new
                // thread of ours; one that still refuses takes the path below, as before: it is
                // given exiting_wait_ms to end and fails the transaction if it has not.
                const auto where = listed(entry.th32ThreadID);
                if (where == Listed::elsewhere) ++last_retries.reused_ids;
                if (where != Listed::here) continue;
                thread = open();
            }
            if (!thread) {
                const auto failure = GetLastError();
                if (failure == ERROR_INVALID_PARAMETER) continue; // Thread exited during enumeration.
                // A terminating thread can reject full access while its object
                // is still in the snapshot. Skip only an independently verified
                // signaled thread; a live inaccessible thread must fail safely.
                // A thread answering access denied may be ending: it is given
                // exiting_wait_ms to end before it is called live.
                const auto check = OpenThread(SYNCHRONIZE, FALSE, entry.th32ThreadID);
                // Gone between the two opens: the same answer as above.
                if (!check && GetLastError() == ERROR_INVALID_PARAMETER) continue;
                const bool exited = check && ended_within(check,
                    failure == ERROR_ACCESS_DENIED ? exiting_wait_ms : 0, entry.th32ThreadID);
                if (check) CloseHandle(check);
                if (exited) continue;
                error = dingosdk::failure("open thread", static_cast<LONG>(failure), entry.th32ThreadID); break;
            }
            const auto owner = GetProcessIdOfThread(thread);
            if (!owner) {
                const auto query_error = GetLastError();
                const bool exited = WaitForSingleObject(thread, 0) == WAIT_OBJECT_0;
                CloseHandle(thread);
                if (exited) continue;
                error = failure("query thread owner", static_cast<LONG>(query_error), entry.th32ThreadID); break;
            }
            if (owner != GetCurrentProcessId()) { CloseHandle(thread); continue; }
            try { handles.push_back(thread); }
            catch (...) { CloseHandle(thread); CloseHandle(snapshot); throw; }
        } while (Thread32Next(snapshot, &entry));
        if (error == NO_ERROR && GetLastError() != ERROR_NO_MORE_FILES)
            error = static_cast<LONG>(GetLastError());
        CloseHandle(snapshot);
        if (error != NO_ERROR && !last_failure.error) failure("enumerate threads", error);
        return error;
    }
};
struct Change { Hook* hook; bool attach; };
HookStatus transact(const std::vector<Change>& changes) {
    if (changes.empty()) return HookOk;
    // Enumerate/open handles and allocate all project-owned storage before any
    // thread is suspended. The declared Detours vendor patch keeps its transaction
    // records off the shared heap for the same reason, including commit/abort.
    for (unsigned attempt = 0; attempt < transaction_tries; ++attempt) {
        Threads threads;
        auto error = threads.collect();
        if (error != NO_ERROR) return status(error);
        error = DetourTransactionBegin();
        if (error != NO_ERROR) return status(failure("begin transaction", error));
        for (const auto& change : changes) {
            error = change.attach ? DetourAttach(change.hook->original, change.hook->replacement)
                : DetourDetach(change.hook->original, change.hook->replacement);
            if (error != NO_ERROR) {
                DetourTransactionAbort();
                return status(failure(change.attach ? "attach target" : "detach target", error));
            }
        }
        bool retry = false;
        for (const auto thread : threads.handles) {
            if (WaitForSingleObject(thread, 0) == WAIT_OBJECT_0) continue;
            error = DetourUpdateThread(thread);
            if (error == NO_ERROR) continue;
            const auto thread_id = GetThreadId(thread);
            // UpdateThread poisons the transaction on failure. Abort/resume all
            // threads, then recollect; never commit after a failed enlistment.
            DetourTransactionAbort();
            // With every thread running again: a thread that refused suspension with
            // access denied is ending, and is given exiting_wait_ms to finish.
            const bool exited = ended_within(thread, error == ERROR_ACCESS_DENIED ? exiting_wait_ms : 0, thread_id);
            if (!exited || attempt + 1 == transaction_tries) return status(failure("enlist thread", error, thread_id));
            ++last_retries.tries; last_retries.thread_id = thread_id;
            retry = true;
            break;
        }
        if (retry) continue;
        error = DetourTransactionCommit();
        if (error != NO_ERROR) return status(failure("commit transaction", error));
        for (const auto& change : changes) change.hook->attached = change.attach;
        return HookOk;
    }
    return HookProtectionFailed;
}
template<class F> HookStatus locked(F action) {
    HookStatus result = HookOk;
    try {
        auto& r = registry(); std::lock_guard lock(r.mutex);
        last_failure = {}; last_retries = {};
        result = action(r);
    } catch (const std::bad_alloc&) { return HookOutOfMemory; }
    // The lock is released and every thread runs: the observer may write its line. HookBatch
    // ends through here in a destructor, so nothing the observer throws leaves this function.
    if (last_retries.tries || last_retries.waited_us || last_retries.reused_ids)
        if (const auto observer = retry_observer.load()) {
            const auto met = last_retries;
            try { observer(met, result); } catch (...) {}
        }
    return result;
}
Hook* find(Registry& r, void* target) {
    const auto found = r.targets.find(target);
    return found == r.targets.end() ? nullptr : found->second;
}
}

HookStatus WINAPI hook_initialize() {
    return locked([](Registry& r) {
        if (r.initialized) return HookAlreadyInitialized;
        r.initialized = true; return HookOk;
    });
}
HookStatus WINAPI hook_prepare(void* target, void* replacement, void** original) {
    if (original) *original = nullptr;
    return locked([&](Registry& r) {
        if (!r.initialized) return HookNotInitialized;
        if (!executable(target) || !executable(replacement) || target == replacement) return HookNotExecutable;
        if (r.targets.contains(target)) return HookAlreadyPrepared;
        auto hook = std::make_unique<Hook>();
        hook->target = target; hook->replacement = replacement;
        // Reserve containers before allocating the executable relay, so failure
        // cannot strand an unpublished allocation or a half-registered target.
        if (r.lifetime.size() == r.lifetime.capacity())
            r.lifetime.reserve(std::max<std::size_t>(16, r.lifetime.capacity() * 2));
        const auto [entry, inserted] = r.targets.emplace(target, hook.get());
        (void)inserted;
        const auto result = create_relay(*hook);
        if (result != HookOk) { r.targets.erase(entry); return result; }
        if (original) *original = hook->relay;
        r.lifetime.push_back(std::move(hook));
        return HookOk;
    });
}
namespace {
thread_local unsigned batch_depth{}, batch_queued{};
}
HookStatus WINAPI hook_enable(void* target) {
    return locked([&](Registry& r) {
        if (!r.initialized) return HookNotInitialized;
        auto* hook = find(r, target); if (!hook) return HookNotFound;
        if (hook->attached) return HookOk;
        if (batch_depth) {
            hook->queued = true;
            ++batch_queued;
            return HookOk;
        }
        return transact({{hook, true}});
    });
}
HookBatch::HookBatch() noexcept { ++batch_depth; }
HookBatch::~HookBatch() {
    if (--batch_depth || !std::exchange(batch_queued, 0)) return;
    (void)hook_apply_queued();
}
HookStatus WINAPI hook_disable(void* target) {
    return locked([&](Registry& r) {
        if (!r.initialized) return HookNotInitialized;
        auto* hook = find(r, target); if (!hook) return HookNotFound;
        if (!hook->attached) return HookDisabled;
        return transact({{hook, false}});
    });
}
HookStatus WINAPI hook_remove(void* target) {
    return locked([&](Registry& r) {
        if (!r.initialized) return HookNotInitialized;
        auto* hook = find(r, target); if (!hook) return HookNotFound;
        if (hook->attached) {
            const auto result = transact({{hook, false}});
            if (result != HookOk) return result;
        }
        hook->queued = false; r.targets.erase(target);
        return HookOk;
    });
}
HookStatus WINAPI hook_queue_enable(void* target) {
    return locked([&](Registry& r) {
        if (!r.initialized) return HookNotInitialized;
        auto* hook = find(r, target); if (!hook) return HookNotFound;
        hook->queued = true; return HookOk;
    });
}
HookStatus WINAPI hook_apply_queued() {
    return locked([](Registry& r) {
        if (!r.initialized) return HookNotInitialized;
        std::vector<Change> changes;
        for (const auto& [target, hook] : r.targets) {
            (void)target;
            if (hook->queued && !hook->attached) changes.push_back({hook, true});
        }
        const auto result = transact(changes);
        if (result == HookOk) for (const auto& [target, hook] : r.targets) { (void)target; hook->queued = false; }
        return result;
    });
}
HookFailure hook_last_failure() noexcept { return last_failure; }
void WINAPI hook_observe_retries(HookRetryObserver observer) noexcept { retry_observer.store(observer); }
const char* WINAPI hook_status_string(HookStatus value) {
    switch (value) {
    case HookOk: return "success";
    case HookNotInitialized: return "hook service not initialized";
    case HookAlreadyInitialized: return "hook service already initialized";
    case HookAlreadyPrepared: return "target already registered";
    case HookDisabled: return "hook already detached";
    case HookNotFound: return "target not registered";
    case HookNotExecutable: return "target or replacement is not executable";
    case HookBytesDiffer: return "patch target does not hold the expected bytes";
    case HookOutOfReach: return "jump destination is out of rel32 reach";
    case HookOutOfMemory: return "out of memory";
    case HookProtectionFailed: return "memory protection or thread access denied";
    case HookUnsupportedFunction: return "Detours cannot relocate target";
    default: return "Detours transaction failed (Win32 status)";
    }
}
}
