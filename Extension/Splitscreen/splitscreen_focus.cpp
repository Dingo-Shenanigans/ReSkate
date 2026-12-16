#include "splitscreen_internal.h"
#include "splitscreen_service.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <intrin.h>
#include <thread>
#include <Windows.h>
#include <XInput.h>

#pragma intrinsic(_ReturnAddress)

namespace dingosdk::splitscreen {
namespace detail {

static std::atomic<bool> s_focus_loop_running{false};
static std::thread s_focus_loop_thread;

void start_protoinput_focus_loop() noexcept {
    if (s_focus_loop_running.exchange(true)) return;
    if (s_focus_loop_thread.joinable()) {
        try { s_focus_loop_thread.join(); } catch (...) {}
    }
    s_focus_loop_thread = std::thread([] {
        while (s_focus_loop_running.load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
            HWND hwnd = get_effective_game_window();
            if (hwnd && IsWindow(hwnd)) {
                if (!original_get_foreground_window || original_get_foreground_window() != hwnd) {
                    PostMessageW(hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
                    PostMessageW(hwnd, WM_ACTIVATEAPP, TRUE, 0);
                    PostMessageW(hwnd, WM_NCACTIVATE, TRUE, 0);
                }
            }
        }
    });
}

void stop_protoinput_focus_loop() noexcept {
    if (!s_focus_loop_running.exchange(false)) return;
    if (s_focus_loop_thread.joinable()) {
        try { s_focus_loop_thread.join(); } catch (...) {}
    }
}

// Detours hook for GetForegroundWindow: returns host or guest HWND when splitscreen is active for all modules (Skate, XInput, Audio, DXGI)
HWND WINAPI hooked_get_foreground_window() {
    if (g_unfocused_render_enabled.load(std::memory_order_relaxed)) {
        HWND cur = get_effective_game_window();
        if (cur) {
            if (is_verbose_logging()) {
                static std::atomic<std::uint64_t> last_fg_log{0};
                const auto now = GetTickCount64();
                if (now - last_fg_log.load(std::memory_order_relaxed) > 3000) {
                    last_fg_log.store(now, std::memory_order_relaxed);
                    void* caller = _ReturnAddress();
                    logging::printf(logging::Level::info, logging::Channel::input,
                        "[Splitscreen] [Verbose] Focus spoofed: GetForegroundWindow returning HWND %p to caller %p",
                        cur, caller);
                }
            }
            return cur;
        }
    }
    if (original_get_foreground_window) {
        return original_get_foreground_window();
    }
    return GetDesktopWindow();
}

// Detours hook for GetActiveWindow: returns host or guest HWND so Frostbite/XInput/Audio never treats instance as inactive
HWND WINAPI hooked_get_active_window() {
    if (g_unfocused_render_enabled.load(std::memory_order_relaxed)) {
        HWND cur = get_effective_game_window();
        if (cur) {
            if (is_verbose_logging()) {
                static std::atomic<std::uint64_t> last_act_log{0};
                const auto now = GetTickCount64();
                if (now - last_act_log.load(std::memory_order_relaxed) > 3000) {
                    last_act_log.store(now, std::memory_order_relaxed);
                    void* caller = _ReturnAddress();
                    logging::printf(logging::Level::info, logging::Channel::input,
                        "[Splitscreen] [Verbose] Focus spoofed: GetActiveWindow returning HWND %p to caller %p",
                        cur, caller);
                }
            }
            return cur;
        }
    }
    if (original_get_active_window) {
        return original_get_active_window();
    }
    return nullptr;
}

// Detours hook for GetFocus: returns host or guest HWND to keep keyboard/gamepad focus active
HWND WINAPI hooked_get_focus() {
    if (g_unfocused_render_enabled.load(std::memory_order_relaxed)) {
        HWND cur = get_effective_game_window();
        if (cur) return cur;
    }
    if (original_get_focus) {
        return original_get_focus();
    }
    return nullptr;
}

// Detours hook for IsIconic: returns FALSE so Frostbite/DXGI/Audio never treats instance as minimized
BOOL WINAPI hooked_is_iconic(HWND hwnd) {
    if (g_unfocused_render_enabled.load(std::memory_order_relaxed)) {
        return FALSE;
    }
    if (original_is_iconic) {
        return original_is_iconic(hwnd);
    }
    return FALSE;
}

} // namespace detail

void install_focus_hooks() noexcept {
    using namespace detail;
    static std::atomic<bool> s_focus_hooks_installed{false};
    if (s_focus_hooks_installed.load(std::memory_order_relaxed)) return;

    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;

    HookBatch batch;

    void* fg_target = reinterpret_cast<void*>(GetProcAddress(user32, "GetForegroundWindow"));
    if (fg_target && !original_get_foreground_window) {
        const auto prep = hook_prepare(fg_target, reinterpret_cast<void*>(&detail::hooked_get_foreground_window),
            reinterpret_cast<void**>(&original_get_foreground_window));
        if (prep == HookOk) {
            hook_enable(fg_target);
            logging::printf(logging::Level::info, logging::Channel::hooks,
                "[Splitscreen] Hook GetForegroundWindow: success (target=%p, orig=%p)",
                fg_target, original_get_foreground_window);
        } else {
            return; // Detours not initialized yet, will retry on frame tick
        }
    }

    void* act_target = reinterpret_cast<void*>(GetProcAddress(user32, "GetActiveWindow"));
    if (act_target && !original_get_active_window) {
        const auto prep = hook_prepare(act_target, reinterpret_cast<void*>(&detail::hooked_get_active_window),
            reinterpret_cast<void**>(&original_get_active_window));
        if (prep == HookOk) {
            hook_enable(act_target);
            logging::printf(logging::Level::info, logging::Channel::hooks,
                "[Splitscreen] Hook GetActiveWindow: success (target=%p, orig=%p)",
                act_target, original_get_active_window);
        }
    }

    void* focus_target = reinterpret_cast<void*>(GetProcAddress(user32, "GetFocus"));
    if (focus_target && !original_get_focus) {
        const auto prep = hook_prepare(focus_target, reinterpret_cast<void*>(&detail::hooked_get_focus),
            reinterpret_cast<void**>(&original_get_focus));
        if (prep == HookOk) {
            hook_enable(focus_target);
            logging::printf(logging::Level::info, logging::Channel::hooks,
                "[Splitscreen] Hook GetFocus: success (target=%p, orig=%p)",
                focus_target, original_get_focus);
        }
    }

    void* iconic_target = reinterpret_cast<void*>(GetProcAddress(user32, "IsIconic"));
    if (iconic_target && !original_is_iconic) {
        const auto prep = hook_prepare(iconic_target, reinterpret_cast<void*>(&detail::hooked_is_iconic),
            reinterpret_cast<void**>(&original_is_iconic));
        if (prep == HookOk) {
            hook_enable(iconic_target);
            logging::printf(logging::Level::info, logging::Channel::hooks,
                "[Splitscreen] Hook IsIconic: success (target=%p, orig=%p)",
                iconic_target, original_is_iconic);
        }
    }

    for (const auto name : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"}) {
        HMODULE mod = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!mod) continue;
        void* target = reinterpret_cast<void*>(GetProcAddress(mod, "XInputSetState"));
        if (target && !original_xinput_set_state) {
            const auto prep = hook_prepare(target, reinterpret_cast<void*>(&detail::hooked_xinput_set_state),
                reinterpret_cast<void**>(&original_xinput_set_state));
            if (prep == HookOk) {
                hook_enable(target);
                logging::printf(logging::Level::info, logging::Channel::hooks,
                    "[Splitscreen] Hook XInputSetState: success (target=%p, orig=%p)",
                    target, original_xinput_set_state);
                break;
            }
        }
    }

    s_focus_hooks_installed.store(true, std::memory_order_relaxed);
}

} // namespace dingosdk::splitscreen
