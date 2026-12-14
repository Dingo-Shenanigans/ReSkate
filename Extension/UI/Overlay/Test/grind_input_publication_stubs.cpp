#include "Extension/UI/Overlay/overlay_internal.h"
#include "Extension/UI/Overlay/input_capture.h"
#include "Extension/UI/Overlay/scripted_pad.h"
#include "Extension/Throwdowns/throwdown_kit.h"
#include "Engine/Core/Log/logging.h"
#include <cstdio>
#include <cstdlib>

namespace capture_fixture {
bool hid_mode{}, menu_capture{};
}
namespace {
[[noreturn]] void unrelated_entry() {
    std::fputs("FAIL unrelated UI or hook entry reached\n", stderr);
    std::abort();
}
}
// Source inclusion still names these unrelated leaves. Keep their fail-fast
// definitions separate so optimization does not diagnose the unused UI as unreachable.
namespace dingosdk::logging {
bool enabled(Level) noexcept { unrelated_entry(); }
void write(Level, Context, Channel, std::string_view) noexcept { unrelated_entry(); }
void write(Level, Channel, std::string_view) noexcept { unrelated_entry(); }
void printf(Level, Channel, const char*, ...) noexcept {
    if (!capture_fixture::hid_mode) unrelated_entry();
}
}
namespace dingosdk::overlay::detail {
thread_local unsigned overlay_input_access{};
State& state() {
    if (!capture_fixture::hid_mode) unrelated_entry();
    static auto* value = new State;
    return *value;
}
bool install(Hook&, void*, void*) { unrelated_entry(); }
bool interactive_visible(const State&) { unrelated_entry(); }
bool owns_menu_cursor(const State&) {
    if (!capture_fixture::hid_mode) unrelated_entry();
    return capture_fixture::menu_capture;
}
}
namespace dingosdk::overlay {
bool scripted_pad_active() noexcept { unrelated_entry(); }
bool scripted_pad(DWORD, XINPUT_STATE&, bool*) noexcept { unrelated_entry(); }
bool held_stick(int&, SHORT&) noexcept { unrelated_entry(); }
bool scripted_buttons(WORD&) noexcept { unrelated_entry(); }
bool stand_in_connected() noexcept { unrelated_entry(); }
}
namespace dingosdk::multiplayer {
bool native_throwdown_gameplay_input_allowed() noexcept { unrelated_entry(); }
}
namespace dingosdk::throwdowns::kit {
Match match() noexcept {
    if (!capture_fixture::hid_mode) unrelated_entry();
    return {};
}
}
namespace dingosdk::splitscreen {
bool is_guest() noexcept { return false; }
bool is_verbose_logging() noexcept { return false; }
bool is_unfocused_render_enabled() noexcept { return false; }
bool is_pad_active() noexcept { return false; }
bool remap_pad_slot(DWORD query_user, DWORD& physical_user) noexcept { physical_user = query_user; return true; }
bool read_shared_xinput_state(DWORD, void*, DWORD&) noexcept { return false; }
bool read_shared_xinput_capabilities(DWORD, void*, DWORD&) noexcept { return false; }
void log_xinput_poll(const char*, DWORD, DWORD, DWORD, const void*) noexcept {}
}
