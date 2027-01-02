#include "splitscreen_internal.h"
#include "splitscreen_service.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <intrin.h>
#include <memory>
#include <mutex>
#include <thread>
#include <Windows.h>
#include <XInput.h>

#pragma intrinsic(_ReturnAddress)

namespace dingosdk::splitscreen {
namespace detail {

std::mutex s_focus_loop_mutex;
std::shared_ptr<std::atomic<bool>> s_focus_loop_token;

void start_protoinput_focus_loop() noexcept {
    std::lock_guard lock(s_focus_loop_mutex);
    if (s_focus_loop_token && s_focus_loop_token->load(std::memory_order_relaxed)) return;
    auto token = std::make_shared<std::atomic<bool>>(true);
    s_focus_loop_token = token;
    try {
        std::thread([token]() noexcept {
            while (token->load(std::memory_order_relaxed)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1000));
                if (!token->load(std::memory_order_relaxed)) break;
                if (!g_unfocused_render_enabled.load(std::memory_order_relaxed)) continue;
                HWND hwnd = get_effective_game_window();
                if (hwnd && IsWindow(hwnd)) {
                    const auto fg_fn = original_get_foreground_window.load(std::memory_order_acquire);
                    if (!fg_fn || fg_fn() != hwnd) {
                        PostMessageW(hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
                        PostMessageW(hwnd, WM_ACTIVATEAPP, TRUE, 0);
                        PostMessageW(hwnd, WM_NCACTIVATE, TRUE, 0);
                    }
                }
            }
        }).detach();
    } catch (...) {
        token->store(false, std::memory_order_relaxed);
        s_focus_loop_token.reset();
    }
}

void stop_protoinput_focus_loop() noexcept {
    std::lock_guard lock(s_focus_loop_mutex);
    if (s_focus_loop_token) {
        s_focus_loop_token->store(false, std::memory_order_relaxed);
        s_focus_loop_token.reset();
    }
}

HWND WINAPI hooked_get_foreground_window() {
    if (g_unfocused_render_enabled.load(std::memory_order_relaxed)) {
        if (HWND cur = get_effective_game_window()) {
            return cur;
        }
    }
    if (const auto orig = original_get_foreground_window.load(std::memory_order_acquire)) {
        return orig();
    }
    return GetDesktopWindow();
}

HWND WINAPI hooked_get_active_window() {
    if (g_unfocused_render_enabled.load(std::memory_order_relaxed)) {
        if (HWND cur = get_effective_game_window()) {
            return cur;
        }
    }
    if (const auto orig = original_get_active_window.load(std::memory_order_acquire)) {
        return orig();
    }
    return nullptr;
}

HWND WINAPI hooked_get_focus() {
    if (g_unfocused_render_enabled.load(std::memory_order_relaxed)) {
        if (HWND cur = get_effective_game_window()) {
            return cur;
        }
    }
    if (const auto orig = original_get_focus.load(std::memory_order_acquire)) {
        return orig();
    }
    return nullptr;
}

BOOL WINAPI hooked_is_iconic(HWND hwnd) {
    if (g_unfocused_render_enabled.load(std::memory_order_relaxed)) {
        return FALSE;
    }
    if (const auto orig = original_is_iconic.load(std::memory_order_acquire)) {
        return orig(hwnd);
    }
    return FALSE;
}

template<class Fn>
void install_atomic_hook(void* target, void* replacement, std::atomic<Fn>& original, const char* label) {
    if (!target || original.load(std::memory_order_acquire)) return;
    void* relay{};
    const auto prep = hook_prepare(target, replacement, &relay);
    if (prep != HookOk) {
        logging::printf(logging::Level::warning, logging::Channel::hooks,
            "[Splitscreen] Hook %s prepare failed (status=%d, target=%p)", label, static_cast<int>(prep), target);
        return;
    }
    original.store(reinterpret_cast<Fn>(relay), std::memory_order_release);
    const auto en = hook_enable(target);
    if (en == HookOk) {
        logging::printf(logging::Level::info, logging::Channel::hooks,
            "[Splitscreen] Hook %s: success (target=%p, orig=%p)", label, target, relay);
    } else {
        hook_remove(target);
        original.store(nullptr, std::memory_order_release);
        logging::printf(logging::Level::warning, logging::Channel::hooks,
            "[Splitscreen] Hook %s enable failed (status=%d, target=%p)", label, static_cast<int>(en), target);
    }
}

} // namespace detail

void install_focus_hooks() noexcept {
    using namespace detail;
    static std::mutex s_focus_hooks_mutex;
    static std::atomic<bool> s_focus_hooks_installed{false};
    if (s_focus_hooks_installed.load(std::memory_order_acquire)) return;
    std::lock_guard lock(s_focus_hooks_mutex);
    if (s_focus_hooks_installed.load(std::memory_order_relaxed)) return;

    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;

    HookBatch batch;
#pragma warning(push)
#pragma warning(disable: 4191)
    install_atomic_hook(
        reinterpret_cast<void*>(GetProcAddress(user32, "GetForegroundWindow")),
        reinterpret_cast<void*>(&hooked_get_foreground_window),
        original_get_foreground_window,
        "GetForegroundWindow");
    install_atomic_hook(
        reinterpret_cast<void*>(GetProcAddress(user32, "GetActiveWindow")),
        reinterpret_cast<void*>(&hooked_get_active_window),
        original_get_active_window,
        "GetActiveWindow");
    install_atomic_hook(
        reinterpret_cast<void*>(GetProcAddress(user32, "GetFocus")),
        reinterpret_cast<void*>(&hooked_get_focus),
        original_get_focus,
        "GetFocus");
    install_atomic_hook(
        reinterpret_cast<void*>(GetProcAddress(user32, "IsIconic")),
        reinterpret_cast<void*>(&hooked_is_iconic),
        original_is_iconic,
        "IsIconic");

    for (const auto name : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"}) {
        HMODULE mod = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!mod) continue;
        void* target = reinterpret_cast<void*>(GetProcAddress(mod, "XInputSetState"));
        if (target && !original_xinput_set_state.load(std::memory_order_acquire)) {
            install_atomic_hook(
                target,
                reinterpret_cast<void*>(&hooked_xinput_set_state),
                original_xinput_set_state,
                "XInputSetState");
            break;
        }
    }
    if (original_get_foreground_window.load(std::memory_order_acquire) != nullptr) {
        s_focus_hooks_installed.store(true, std::memory_order_release);
    }
#pragma warning(pop)
}

} // namespace dingosdk::splitscreen
