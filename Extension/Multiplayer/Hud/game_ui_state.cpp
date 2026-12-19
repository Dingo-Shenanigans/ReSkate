#include "game_ui_state.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Game/Abi/native_data.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/engine.h"
#include "Engine/Game/Build/20260929/placement_tool.h"
#include "Engine/Game/Build/20260929/replay_activity.h"
#include "Engine/Core/Platform/memory.h"
#include "Extension/UI/NativeMenu/native_menu_data.h"
#include <chrono>
#include <cmath>
#include <mutex>

namespace dingosdk::multiplayer {
namespace {
using menu_data::Context;
using Clock = std::chrono::steady_clock;
using Address = std::uintptr_t;

// UI/Foundations/State/DelMar_UI_ScreenData: the game's own menu and HUD visibility state.
constexpr std::uint32_t screen_data_hash = 0x2c5645a1;
constexpr std::uint32_t in_menu_offset = 20, hide_indicators_offset = 40, hide_nametags_offset = 56, hide_ui_offset = 80;

struct State {
    std::mutex mutex;
    menu_data::Value screen; // DelMar_UI_ScreenData's root, once found
    menu_data::Value tool;   // the placement tool's (placement_tool.h), once a menu was up
    Address screen_manager{};
    Clock::time_point next_scan, next_tool_scan, next_sample;
    bool logged{};
    GameUiState latest;
};
State &state() {
    static auto *value = new State;
    return *value;
}

// Whether the placement tool is up. Its model is looked for only while a menu is up (the scan walks the whole
// registry), and one that is not there leaves the menu a plain menu.
bool placing(const Context &context, State &s) noexcept {
    namespace tool = addr::placement_tool;
    try {
        if (!s.tool.handle || context.type_of(s.tool.handle) != s.tool.type) {
            s.tool = {};
            const auto now = Clock::now();
            if (now < s.next_tool_scan) return false;
            s.next_tool_scan = now + std::chrono::seconds(2);
            const auto roots = context.roots({tool::model});
            if (roots.empty()) return false;
            s.tool = roots.front().model;
        }
        return menu_data::read<std::uint8_t>(context.address(context.field(s.tool, tool::active))) != 0;
    } catch (...) {
        s.tool = {};
        return false;
    }
}

GameUiState read(Address base, State &s) {
    const auto ui = menu_data::read<Address>(base + addr::engine::ui_manager);
    if (!ui) return {};
    const auto manager = menu_data::read<Address>(ui + 0x140);
    if (!manager) return {};
    const Context context(base, manager);
    game::ModelWriteLock lock(manager);
    if (s.screen_manager != manager || !s.screen.handle || context.type_of(s.screen.handle) != s.screen.type) {
        s.screen = s.tool = {};
        s.screen_manager = manager;
        const auto now = Clock::now();
        if (now < s.next_scan) return {};
        s.next_scan = now + std::chrono::seconds(2);
        for (const auto &root : context.roots({screen_data_hash})) {
            s.screen = root.model;
            break;
        }
        if (!s.logged) {
            s.logged = true;
            logging::log(logging::Level::info, logging::Channel::ui, "Game UI state: {}.",
                         s.screen.handle ? "found" : "not found yet (nametags and chat show in menus until it is)");
        }
        if (!s.screen.handle) return {};
    }
    const auto at = context.address(s.screen);
    if (!at) return {};
    const auto flag = [&](std::uint32_t offset) { return menu_data::read<std::uint8_t>(at + offset) != 0; };
    const bool in_menu = flag(in_menu_offset);
    return {in_menu, in_menu && placing(context, s), flag(hide_ui_offset), flag(hide_nametags_offset),
            flag(hide_indicators_offset), true};
}
} // namespace

GameUiState sample_game_ui_state(std::uintptr_t base) noexcept {
    auto &s = state();
    std::lock_guard lock(s.mutex);
    if (!base) return s.latest = {};
    if (const auto now = Clock::now(); now >= s.next_sample) {
        s.next_sample = now + std::chrono::milliseconds(100);
        try { s.latest = read(base, s); } catch (...) { s.screen = s.tool = {}; s.latest = {}; }
    }
    return s.latest;
}

bool replay_editor_open(std::uintptr_t base) noexcept {
    namespace r = addr::replay_activity;
    if (!base) return false;
    const auto pointer = [](Address at) { Address value{}; memory::peek(at, value); return value; };
    const auto client = pointer(base + r::client);
    const auto manager = client ? pointer(client + r::manager) : 0;
    const auto lease = manager ? pointer(manager + r::lease) : 0;
    return lease && pointer(lease) == base + r::lease_vtable && pointer(lease + r::lease_manager) == manager;
}

std::optional<double> replay_playhead(std::uintptr_t base) noexcept {
    namespace r = addr::replay_activity;
    if (!base || !replay_editor_open(base)) return std::nullopt;
    double seconds = 0;
    if (!memory::peek(base + r::playhead, seconds)) return std::nullopt;
    // A double in seconds (read in the game, 2026-11-28: 35.055 while the editor showed a clip of that length, then
    // counting down and up by a second a second as it was scrubbed and played). Anything else is not a time.
    if (!std::isfinite(seconds) || seconds < 0.0 || seconds > 7200.0) return std::nullopt;
    return seconds;
}
} // namespace dingosdk::multiplayer
