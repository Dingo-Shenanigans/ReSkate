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
    if (g_is_guest.load(std::memory_order_relaxed) && !is_guest_rumble()) {
        XINPUT_VIBRATION zero{0, 0};
        if (original_xinput_set_state) {
            return original_xinput_set_state(physical_slot, &zero);
        }
        return ERROR_SUCCESS;
    }
    if (original_xinput_set_state) {
        return original_xinput_set_state(physical_slot, pVibration);
    }
    return ERROR_SUCCESS;
}

} // namespace detail

bool is_pad_connected(std::uint32_t pad_slot) noexcept {
    if (pad_slot > 3) return false;
    auto& c = ctx();
    if (c.ipc_state && c.ipc_state->xinput_authoritative) {
        return c.ipc_state->physical_pad_connected[pad_slot];
    }
    const auto fn = get_xinput_fn();
    if (!fn) return false;
    XINPUT_STATE state{};
    overlay::detail::OverlayInputAccess access;
    return fn(pad_slot, &state) == ERROR_SUCCESS;
}

bool read_shared_xinput_state(unsigned long physical_slot, void* out_state, unsigned long& out_result) noexcept {
    auto& c = ctx();
    if (physical_slot >= 4) {
        if (out_state) *static_cast<XINPUT_STATE*>(out_state) = {};
        out_result = ERROR_DEVICE_NOT_CONNECTED;
        return true;
    }
    if (!c.is_guest) {
        return false;
    }
    if (c.ipc_state && c.ipc_state->xinput_authoritative) {
        if (!c.ipc_state->physical_pad_connected[physical_slot]) {
            if (out_state) *static_cast<XINPUT_STATE*>(out_state) = {};
            out_result = ERROR_DEVICE_NOT_CONNECTED;
            return true;
        }
        if (out_state) {
            auto* s = static_cast<XINPUT_STATE*>(out_state);
            const auto& sample = c.ipc_state->physical_pad_states[physical_slot];
            s->dwPacketNumber = sample.packet;
            s->Gamepad.wButtons = sample.buttons;
            s->Gamepad.bLeftTrigger = sample.left_trigger;
            s->Gamepad.bRightTrigger = sample.right_trigger;
            s->Gamepad.sThumbLX = sample.thumb_lx;
            s->Gamepad.sThumbLY = sample.thumb_ly;
            s->Gamepad.sThumbRX = sample.thumb_rx;
            s->Gamepad.sThumbRY = sample.thumb_ry;
        }
        out_result = ERROR_SUCCESS;
        return true;
    }
    return false;
}

bool read_shared_xinput_capabilities(unsigned long physical_slot, void* out_caps, unsigned long& out_result) noexcept {
    auto& c = ctx();
    if (physical_slot >= 4) {
        if (out_caps) *static_cast<XINPUT_CAPABILITIES*>(out_caps) = {};
        out_result = ERROR_DEVICE_NOT_CONNECTED;
        return true;
    }
    if (!c.is_guest) {
        return false;
    }
    if (c.ipc_state && c.ipc_state->xinput_authoritative) {
        if (!c.ipc_state->physical_pad_connected[physical_slot]) {
            if (out_caps) *static_cast<XINPUT_CAPABILITIES*>(out_caps) = {};
            out_result = ERROR_DEVICE_NOT_CONNECTED;
            return true;
        }
        if (out_caps) {
            auto* caps = static_cast<XINPUT_CAPABILITIES*>(out_caps);
            *caps = {};
            caps->Type = XINPUT_DEVTYPE_GAMEPAD;
            caps->SubType = XINPUT_DEVSUBTYPE_GAMEPAD;
            caps->Flags = 0;
            caps->Gamepad.wButtons = 0xFFFF;
            caps->Gamepad.bLeftTrigger = 255;
            caps->Gamepad.bRightTrigger = 255;
            caps->Gamepad.sThumbLX = static_cast<SHORT>(-32768);
            caps->Gamepad.sThumbLY = static_cast<SHORT>(-32768);
            caps->Gamepad.sThumbRX = static_cast<SHORT>(-32768);
            caps->Gamepad.sThumbRY = static_cast<SHORT>(-32768);
            caps->Vibration.wLeftMotorSpeed = 65535;
            caps->Vibration.wRightMotorSpeed = 65535;
        }
        out_result = ERROR_SUCCESS;
        return true;
    }
    return false;
}

namespace detail {

void poll_host_xinput_authoritative(bool force_probe_empty) noexcept {
    (void)force_probe_empty;
    auto& c = ctx();
    if (c.is_guest) return;
    const auto fn = get_xinput_fn();
    if (!fn) return;

    std::array<RawGamepadSample, 4> samples{};
    std::array<bool, 4> connected{false, false, false, false};

    for (DWORD slot = 0; slot < 4; ++slot) {
        XINPUT_STATE st{};
        DWORD res = ERROR_DEVICE_NOT_CONNECTED;
        {
            overlay::detail::OverlayInputAccess access;
            res = fn(slot, &st);
        }
        if (res == ERROR_SUCCESS) {
            samples[slot].connected = true;
            samples[slot].packet = st.dwPacketNumber;
            samples[slot].buttons = st.Gamepad.wButtons;
            samples[slot].left_trigger = st.Gamepad.bLeftTrigger;
            samples[slot].right_trigger = st.Gamepad.bRightTrigger;
            samples[slot].thumb_lx = st.Gamepad.sThumbLX;
            samples[slot].thumb_ly = st.Gamepad.sThumbLY;
            samples[slot].thumb_rx = st.Gamepad.sThumbRX;
            samples[slot].thumb_ry = st.Gamepad.sThumbRY;
        }
    }

    deduplicate_xinput_samples(samples);

    for (std::size_t slot = 0; slot < 4; ++slot) {
        connected[slot] = samples[slot].connected;
    }

    std::vector<ControllerTransition> transitions;
    bool changed = false;
    {
        std::lock_guard lock(c.mutex);
        const auto active_mask = active_players_mask(c);
        changed = c.controller_mgr.update(active_mask, connected, &transitions);

        c.p1_pad = c.controller_mgr.get_player_pad(0);
        c.p2_pad = c.controller_mgr.get_player_pad(1);
        c.p3_pad = c.controller_mgr.get_player_pad(2);
        c.p4_pad = c.controller_mgr.get_player_pad(3);
        c.guests[0].pad_slot = c.p2_pad;
        c.guests[1].pad_slot = c.p3_pad;
        c.guests[2].pad_slot = c.p4_pad;

        if (c.ipc_state) {
            c.ipc_state->xinput_authoritative = true;
            for (std::size_t s = 0; s < 4; ++s) {
                c.ipc_state->player_pads[s] = c.controller_mgr.get_player_pad(static_cast<std::uint32_t>(s));
                c.ipc_state->player_pad_connected[s] = c.controller_mgr.is_player_connected(static_cast<std::uint32_t>(s));
                c.ipc_state->physical_pad_connected[s] = connected[s];
                c.ipc_state->physical_pad_states[s] = samples[s];
            }
            if (changed) {
                ++c.ipc_state->sequence;
            }
        }
        sync_atomics(c);
    }

    for (const auto& trans : transitions) {
        if (trans.type == ControllerTransition::Type::disconnected) {
            logging::log(logging::Level::info, logging::Channel::input,
                "[Splitscreen] Controller disconnected: Player {} (was physical Pad {})",
                trans.player_slot + 1, trans.pad_slot);
        } else if (trans.type == ControllerTransition::Type::reconnected) {
            logging::log(logging::Level::info, logging::Channel::input,
                "[Splitscreen] Controller connected: Physical Pad {} assigned to lowest disconnected Player {}",
                trans.pad_slot, trans.player_slot + 1);
        }
    }
}

} // namespace detail

using detail::poll_host_xinput_authoritative;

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
    if (player_slot >= 4) return kUnassignedPad;
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) {
        if (c.ipc_state && c.ipc_state->xinput_authoritative) {
            return c.ipc_state->player_pads[player_slot];
        }
        if (player_slot == c.guest_slot) return c.guest_pad_slot;
        return kUnassignedPad;
    }
    return c.controller_mgr.get_player_pad(player_slot);
}

void set_player_pad(std::uint32_t player_slot, std::uint32_t pad_slot) noexcept {
    if (player_slot >= 4 || pad_slot >= 4) return;
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) {
        if (player_slot == c.guest_slot) {
            c.guest_pad_slot = pad_slot;
            sync_atomics(c);
        }
        return;
    }

    std::array<bool, 4> phys_conn{false, false, false, false};
    for (std::size_t s = 0; s < 4; ++s) {
        phys_conn[s] = is_pad_connected(static_cast<std::uint32_t>(s));
    }

    std::uint32_t swapped_p = kUnassignedPad;
    std::uint32_t swapped_pad = kUnassignedPad;
    const bool ok = c.controller_mgr.set_player_pad_manual(
        player_slot, pad_slot, active_players_mask(c), phys_conn, &swapped_p, &swapped_pad);

    if (ok) {
        c.p1_pad = c.controller_mgr.get_player_pad(0);
        c.p2_pad = c.controller_mgr.get_player_pad(1);
        c.p3_pad = c.controller_mgr.get_player_pad(2);
        c.p4_pad = c.controller_mgr.get_player_pad(3);
        c.guests[0].pad_slot = c.p2_pad;
        c.guests[1].pad_slot = c.p3_pad;
        c.guests[2].pad_slot = c.p4_pad;

        if (c.ipc_state) {
            for (std::size_t s = 0; s < 4; ++s) {
                c.ipc_state->player_pads[s] = c.controller_mgr.get_player_pad(static_cast<std::uint32_t>(s));
                c.ipc_state->player_pad_connected[s] = c.controller_mgr.is_player_connected(static_cast<std::uint32_t>(s));
            }
            ++c.ipc_state->sequence;
        }
        sync_atomics(c);

        if (swapped_p < 4) {
            logging::log(logging::Level::info, logging::Channel::input,
                "[Splitscreen] Controller swapped: Player {} assigned to Pad {}, Player {} assigned to Pad {}",
                player_slot + 1, pad_slot, swapped_p + 1, swapped_pad);
        } else {
            logging::log(logging::Level::info, logging::Channel::input,
                "[Splitscreen] Controller assigned: Player {} assigned to Pad {}",
                player_slot + 1, pad_slot);
        }
    }
}

void set_guest_pad(std::uint32_t pad_slot) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (pad_slot >= 4) return;
    c.guest_pad_slot = pad_slot;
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
