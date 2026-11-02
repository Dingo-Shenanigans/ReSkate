#include "splitscreen_internal.h"
#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "Engine/Core/Log/logging.h"
#include "Extension/UI/Overlay/input_capture.h"
#include "Extension/UI/Overlay/overlay_internal.h"
#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include <mutex>
#include <Windows.h>
#include <XInput.h>

namespace dingosdk::splitscreen {
using namespace detail;

namespace detail {

PFN_XInputGetState get_xinput_fn() noexcept {
    static const auto fn = []() -> PFN_XInputGetState {
        for (const auto name : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"}) {
            const auto mod = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!mod) continue;
            const auto proc = reinterpret_cast<PFN_XInputGetState>(GetProcAddress(mod, "XInputGetState"));
            if (proc) return proc;
        }
        return nullptr;
    }();
    return fn;
}

// Detours hook for XInputSetState: suppresses rumble bleed to non-assigned pads (Decision 18)
DWORD WINAPI hooked_xinput_set_state(DWORD dwUserIndex, XINPUT_VIBRATION* pVibration) {
    unsigned long physical_slot = dwUserIndex;
    if (!remap_pad_slot(dwUserIndex, physical_slot)) {
        return ERROR_DEVICE_NOT_CONNECTED;
    }
    if (original_xinput_set_state) {
        return original_xinput_set_state(physical_slot, pVibration);
    }
    return ERROR_SUCCESS;
}

} // namespace detail

bool is_pad_connected(std::uint32_t pad_slot) noexcept {
    if (pad_slot > 3) return false;
    const auto fn = get_xinput_fn();
    if (!fn) return false;
    XINPUT_STATE state{};
    overlay::detail::OverlayInputAccess access;
    return fn(pad_slot, &state) == ERROR_SUCCESS;
}

bool remap_pad_slot(unsigned long query_slot, unsigned long& physical_slot) noexcept {
    std::uint32_t out_pad = 0;
    const bool connected = remap_pad_slot_logic(
        g_is_guest.load(std::memory_order_relaxed),
        g_pad_active.load(std::memory_order_relaxed),
        query_slot,
        g_p1_pad.load(std::memory_order_relaxed),
        g_guest_pad.load(std::memory_order_relaxed),
        out_pad);
    if (connected) {
        physical_slot = out_pad;
        return true;
    }
    return false;
}

unsigned long query_raw_xinput(unsigned long slot, void* state) noexcept {
    const auto fn = get_xinput_fn();
    if (!fn) return ERROR_DEVICE_NOT_CONNECTED;
    return fn(slot, static_cast<XINPUT_STATE*>(state));
}

void log_xinput_poll(const char* src, unsigned long query_slot, unsigned long physical_slot, unsigned long result, const void* state_ptr) noexcept {
    auto& c = ctx();
    if (!c.verbose_logging) return;
    const auto* state = static_cast<const XINPUT_STATE*>(state_ptr);
    const unsigned long packet = (result == ERROR_SUCCESS && state) ? state->dwPacketNumber : 0;
    const unsigned short buttons = (result == ERROR_SUCCESS && state) ? state->Gamepad.wButtons : 0;
    const short lx = (result == ERROR_SUCCESS && state) ? state->Gamepad.sThumbLX : 0;
    const short ly = (result == ERROR_SUCCESS && state) ? state->Gamepad.sThumbLY : 0;
    const short rx = (result == ERROR_SUCCESS && state) ? state->Gamepad.sThumbRX : 0;
    const short ry = (result == ERROR_SUCCESS && state) ? state->Gamepad.sThumbRY : 0;
    const bool sticks_active = std::abs(int{lx}) > 8000 || std::abs(int{ly}) > 8000 ||
                               std::abs(int{rx}) > 8000 || std::abs(int{ry}) > 8000;

    static std::atomic<std::uint64_t> last_log_tick{0};
    static std::atomic<unsigned short> last_logged_buttons{0};
    const auto now = GetTickCount64();
    const bool changed = (buttons != last_logged_buttons.exchange(buttons));
    if (changed || sticks_active || (now - last_log_tick.load(std::memory_order_relaxed) > 3000)) {
        last_log_tick.store(now, std::memory_order_relaxed);
        try {
            logging::log(logging::Level::info, logging::Channel::input,
                "[Splitscreen] [Verbose] XInput poll (PID {}, src={}): virtual {} -> physical {}, res={}, packet={}, buttons={:#06x}, L=({}, {}), R=({}, {})",
                GetCurrentProcessId(), src ? src : "unknown", query_slot, physical_slot, result, packet, buttons, lx, ly, rx, ry);
        } catch (...) {}
    }
}

std::uint32_t get_player_pad(std::uint32_t player_slot) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (player_slot == 0) return c.p1_pad;
    return c.p2_pad;
}

void set_player_pad(std::uint32_t player_slot, std::uint32_t pad_slot) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (pad_slot > 3) return;
    if (player_slot == 0) {
        c.p1_pad = pad_slot;
    } else {
        c.p2_pad = pad_slot;
    }
    sync_atomics(c);
}

std::uint32_t next_connected_pad(std::uint32_t current_pad) noexcept {
    for (std::uint32_t offset = 1; offset <= 4; ++offset) {
        const std::uint32_t candidate = (current_pad + offset) % 4;
        if (is_pad_connected(candidate)) return candidate;
    }
    return current_pad;
}

JoinPromptState get_join_prompt_state() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.join_prompt.state();
}

} // namespace dingosdk::splitscreen
