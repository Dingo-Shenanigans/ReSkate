#include "exit_watch.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include <Windows.h>
#include <array>
#include <atomic>
#include <filesystem>
#include <format>
#include <thread>

namespace dingosdk::exit_watch {
namespace {
// How long a close may take once the window is gone or has stopped answering, and how long a
// window that still answers is watched (the game may ask before it closes, and be told no).
constexpr ULONGLONG grace_ms = 8000, watch_ms = 120000;
std::atomic<bool> watching{};
std::atomic<ULONGLONG> destroyed_at{};
std::atomic<CloseNotice> close_notice{};

void watch(HWND window) noexcept {
    const auto asked = GetTickCount64();
    if (const auto notice = close_notice.load()) notice();
    ULONGLONG stuck_since{};
    for (;;) {
        Sleep(500);
        const auto now = GetTickCount64();
        DWORD_PTR result{};
        // Gone, or not taking messages: the close is under way, or stuck.
        const bool answers = !destroyed_at.load() && IsWindow(window) &&
                             SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 1000, &result);
        if (answers) {
            stuck_since = 0;
            // Still the game as it was: the close was turned down. Watch the next one afresh.
            if (now - asked >= watch_ms) { watching = false; return; }
            continue;
        }
        if (!stuck_since) stuck_since = now;
        if (now - stuck_since < grace_ms) continue;
        logging::log(logging::Level::warning, logging::Channel::runtime,
                     "The game did not finish closing {} s after it was asked to; ending it.", (now - asked) / 1000);
        logging::flush();
        TerminateProcess(GetCurrentProcess(), 0);
    }
}

// ---------------------------------------------------------------- exit diagnostics
using ExitProcessFn = void (WINAPI*)(UINT);
using TerminateProcessFn = BOOL (WINAPI*)(HANDLE, UINT);
using RtlExitUserProcessFn = void (__stdcall*)(LONG);
using NtTerminateProcessFn = LONG (__stdcall*)(HANDLE, LONG);
using RaiseFailFastExceptionFn = void (WINAPI*)(PEXCEPTION_RECORD, PCONTEXT, DWORD);

ExitProcessFn original_exit_process_k32{};
ExitProcessFn original_exit_process_kbase{};
TerminateProcessFn original_terminate_process_k32{};
TerminateProcessFn original_terminate_process_kbase{};
RtlExitUserProcessFn original_rtl_exit_user_process{};
NtTerminateProcessFn original_nt_terminate_process{};
RaiseFailFastExceptionFn original_raise_fail_fast{};

void log_exit_stack(const char* api_name, std::uint64_t code) noexcept {
    static std::atomic<bool> inside_logging{false};
    if (inside_logging.exchange(true)) return;
    try {
        std::array<void*, 32> frames{};
        const auto count = CaptureStackBackTrace(1, static_cast<DWORD>(frames.size()), frames.data(), nullptr);
        std::string callers;
        for (DWORD i = 0; i < count; ++i) {
            const auto addr = reinterpret_cast<std::uintptr_t>(frames[i]);
            HMODULE mod{};
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(addr), &mod)) {
                wchar_t mpath[MAX_PATH]{};
                GetModuleFileNameW(mod, mpath, MAX_PATH);
                std::filesystem::path p(mpath);
                callers += std::format(" {}!{:#x}", p.filename().string(), addr - reinterpret_cast<std::uintptr_t>(mod));
            } else {
                callers += std::format(" {:#x}", addr);
            }
        }
        logging::log(logging::Level::critical, logging::Channel::runtime,
            "[ExitDiagnostics] {} called with code {:#x}, callers:{}", api_name, code, callers);
        logging::flush();
        std::string dbg = std::format("[ExitDiagnostics] {} code={:#x} callers:{}\n", api_name, code, callers);
        OutputDebugStringA(dbg.c_str());
    } catch (...) {}
    inside_logging.store(false);
}

void WINAPI hook_exit_process(UINT code) {
    log_exit_stack("ExitProcess", code);
    if (original_exit_process_k32) original_exit_process_k32(code);
    ExitProcess(code);
}

void WINAPI hook_exit_process_kbase(UINT code) {
    log_exit_stack("kernelbase!ExitProcess", code);
    if (original_exit_process_kbase) original_exit_process_kbase(code);
    ExitProcess(code);
}

BOOL WINAPI hook_terminate_process(HANDLE h, UINT code) {
    if (h == GetCurrentProcess() || GetProcessId(h) == GetCurrentProcessId()) {
        log_exit_stack("TerminateProcess", code);
    }
    if (original_terminate_process_k32) return original_terminate_process_k32(h, code);
    return TerminateProcess(h, code);
}

BOOL WINAPI hook_terminate_process_kbase(HANDLE h, UINT code) {
    if (h == GetCurrentProcess() || GetProcessId(h) == GetCurrentProcessId()) {
        log_exit_stack("kernelbase!TerminateProcess", code);
    }
    if (original_terminate_process_kbase) return original_terminate_process_kbase(h, code);
    return TerminateProcess(h, code);
}

void __stdcall hook_rtl_exit_user_process(LONG status) {
    log_exit_stack("ntdll!RtlExitUserProcess", static_cast<std::uint32_t>(status));
    if (original_rtl_exit_user_process) original_rtl_exit_user_process(status);
}

LONG __stdcall hook_nt_terminate_process(HANDLE h, LONG status) {
    if (h == GetCurrentProcess() || h == nullptr || GetProcessId(h) == GetCurrentProcessId()) {
        log_exit_stack("ntdll!NtTerminateProcess", static_cast<std::uint32_t>(status));
    }
    if (original_nt_terminate_process) return original_nt_terminate_process(h, status);
    return status;
}

void WINAPI hook_raise_fail_fast(PEXCEPTION_RECORD er, PCONTEXT cr, DWORD flags) {
    const DWORD code = er ? er->ExceptionCode : 0;
    log_exit_stack("RaiseFailFastException", code);
    if (original_raise_fail_fast) original_raise_fail_fast(er, cr, flags);
}

LONG CALLBACK vectored_exception_filter(PEXCEPTION_POINTERS ep) {
    if (!ep || !ep->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_ACCESS_VIOLATION ||
        code == EXCEPTION_ILLEGAL_INSTRUCTION ||
        code == EXCEPTION_ARRAY_BOUNDS_EXCEEDED ||
        code == EXCEPTION_IN_PAGE_ERROR ||
        code == EXCEPTION_STACK_OVERFLOW ||
        code == 0xc0000025 /* STATUS_NONCONTINUABLE_EXCEPTION */ ||
        code == 0xc0000374 /* STATUS_HEAP_CORRUPTION */ ||
        code == 0xc0000409 /* STATUS_STACK_BUFFER_OVERRUN */ ||
        code == 0x40000015 /* STATUS_FATAL_APP_EXIT */) {

        // Deduplicate by fault address (instead of a single process-wide bool) so an early
        // SEH-handled exception during boot does not silence a real crash later in the session.
        const auto fault_addr = reinterpret_cast<std::uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
        const std::uintptr_t sig = fault_addr ^ (static_cast<std::uintptr_t>(code) << 48);
        static std::array<std::atomic<std::uintptr_t>, 16> seen_sigs{};
        bool should_log = false;
        for (auto& slot : seen_sigs) {
            std::uintptr_t expected = 0;
            if (slot.compare_exchange_strong(expected, sig, std::memory_order_relaxed)) {
                should_log = true;
                break;
            }
            if (expected == sig) {
                break;
            }
        }
        if (should_log) {
            HMODULE mod{};
            std::string mod_str;
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(fault_addr), &mod)) {
                wchar_t mpath[MAX_PATH]{};
                GetModuleFileNameW(mod, mpath, MAX_PATH);
                mod_str = std::format("{}!{:#x}", std::filesystem::path(mpath).filename().string(), fault_addr - reinterpret_cast<std::uintptr_t>(mod));
            } else {
                mod_str = std::format("{:#x}", fault_addr);
            }
            logging::log(logging::Level::critical, logging::Channel::runtime,
                "[ExitDiagnostics] VEH caught fatal exception {:#x} at address {}", code, mod_str);
            log_exit_stack("VEH_FatalException", code);
            logging::flush();
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

template<class Fn>
void try_hook(HMODULE module, const char* name, void* replacement, Fn& original) {
    if (!module) return;
    const auto target = reinterpret_cast<void*>(GetProcAddress(module, name));
    if (!target) return;
    void* relay{};
#pragma warning(push)
#pragma warning(disable: 4191)
    if (hook_prepare(target, replacement, &relay) == HookOk && hook_enable(target) == HookOk) {
        original = reinterpret_cast<Fn>(relay);
    }
#pragma warning(pop)
}

} // namespace

void when_closing(CloseNotice notice) noexcept { close_notice = notice; }
void note_window_message(HWND window, UINT message, WPARAM wp) noexcept {
    const bool closing = message == WM_CLOSE || message == WM_DESTROY || (message == WM_SYSCOMMAND && (wp & 0xfff0) == SC_CLOSE) ||
                         (message == WM_ENDSESSION && wp);
    if (!closing) return;
    if (message == WM_DESTROY) destroyed_at = GetTickCount64();
    if (watching.exchange(true)) return;
    try {
        std::thread(watch, window).detach();
    } catch (...) {
        watching = false;
    }
}

void install_exit_diagnostics() noexcept {
    static std::atomic<bool> installed{false};
    if (installed.exchange(true)) return;

    AddVectoredExceptionHandler(1, &vectored_exception_filter);

    const auto k32 = GetModuleHandleW(L"kernel32.dll");
    const auto kbase = GetModuleHandleW(L"kernelbase.dll");
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");

    try_hook(k32, "ExitProcess", reinterpret_cast<void*>(&hook_exit_process), original_exit_process_k32);
    try_hook(k32, "TerminateProcess", reinterpret_cast<void*>(&hook_terminate_process), original_terminate_process_k32);

    try_hook(kbase, "ExitProcess", reinterpret_cast<void*>(&hook_exit_process_kbase), original_exit_process_kbase);
    try_hook(kbase, "TerminateProcess", reinterpret_cast<void*>(&hook_terminate_process_kbase), original_terminate_process_kbase);
    try_hook(kbase, "RaiseFailFastException", reinterpret_cast<void*>(&hook_raise_fail_fast), original_raise_fail_fast);

    try_hook(ntdll, "RtlExitUserProcess", reinterpret_cast<void*>(&hook_rtl_exit_user_process), original_rtl_exit_user_process);
    try_hook(ntdll, "NtTerminateProcess", reinterpret_cast<void*>(&hook_nt_terminate_process), original_nt_terminate_process);

    logging::log(logging::Level::info, logging::Channel::runtime, "[ExitDiagnostics] Exit interception and VEH diagnostics installed.");
}

} // namespace dingosdk::exit_watch
