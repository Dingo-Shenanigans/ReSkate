#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cwchar>
#include <cwctype>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dingosdk::splitscreen {

enum class Layout : std::uint8_t {
    horizontal,    // Top / Bottom split for 2 players
    vertical,      // Left / Right split for 2 players
    multi_monitor  // Spans two distinct physical displays fullscreen
};

enum class AudioMode : std::uint8_t {
    full_both,    // Both instances output full stereo audio
    spatial_pan,  // P1 audio panned Left, P2 audio panned Right
    mute_guest    // P1 only (P2 / Guest instance audio muted)
};

inline std::string_view audio_mode_name(AudioMode mode) noexcept {
    switch (mode) {
        case AudioMode::full_both:   return "full_both";
        case AudioMode::spatial_pan: return "spatial_pan";
        case AudioMode::mute_guest:  return "mute_guest";
    }
    return "full_both";
}

inline AudioMode parse_audio_mode(std::string_view text) noexcept {
    if (text == "spatial_pan" || text == "pan" || text == "spatial") return AudioMode::spatial_pan;
    if (text == "mute_guest" || text == "mute_p2" || text == "p1_only") return AudioMode::mute_guest;
    return AudioMode::full_both;
}

struct ViewportRect {
    std::uint32_t x{};
    std::uint32_t y{};
    std::uint32_t width{};
    std::uint32_t height{};

    bool operator==(const ViewportRect& other) const noexcept {
        return x == other.x && y == other.y && width == other.width && height == other.height;
    }
};

inline std::string_view layout_name(Layout l) noexcept {
    switch (l) {
        case Layout::horizontal:    return "horizontal";
        case Layout::vertical:      return "vertical";
        case Layout::multi_monitor: return "multi_monitor";
    }
    return "horizontal";
}

inline Layout parse_layout(std::string_view text) noexcept {
    if (text == "vertical" || text == "vert" || text == "v") return Layout::vertical;
    if (text == "multi_monitor" || text == "multi" || text == "dual" || text == "dual_monitor") return Layout::multi_monitor;
    return Layout::horizontal;
}

// Computes 2-player viewports fitting inside (total_w, total_h) on a single display
inline std::array<ViewportRect, 2> compute_viewports_2p(
    std::uint32_t total_w,
    std::uint32_t total_h,
    Layout lay,
    bool preserve_aspect_ratio = true) noexcept
{
    std::array<ViewportRect, 2> rects{};
    if (total_w == 0 || total_h == 0) return rects;

    if (lay == Layout::horizontal) {
        const std::uint32_t half_h = total_h / 2;
        if (preserve_aspect_ratio) {
            // Target standard 16:9 aspect ratio without vertical squishing
            std::uint32_t w = (half_h * 16) / 9;
            std::uint32_t h = half_h;
            if (w > total_w) {
                w = total_w;
                h = (w * 9) / 16;
            }
            const std::uint32_t offset_x = (total_w - w) / 2;
            const std::uint32_t offset_y = (half_h - h) / 2;
            rects[0] = {offset_x, offset_y, w, h};
            rects[1] = {offset_x, half_h + offset_y, w, h};
        } else {
            rects[0] = {0, 0, total_w, half_h};
            rects[1] = {0, half_h, total_w, total_h - half_h};
        }
    } else if (lay == Layout::vertical) {
        const std::uint32_t half_w = total_w / 2;
        if (preserve_aspect_ratio) {
            // Target standard 16:9 aspect ratio without horizontal stretching
            std::uint32_t w = half_w;
            std::uint32_t h = (w * 9) / 16;
            if (h > total_h) {
                h = total_h;
                w = (h * 16) / 9;
            }
            const std::uint32_t offset_x = (half_w - w) / 2;
            const std::uint32_t offset_y = (total_h - h) / 2;
            rects[0] = {offset_x, offset_y, w, h};
            rects[1] = {half_w + offset_x, offset_y, w, h};
        } else {
            rects[0] = {0, 0, half_w, total_h};
            rects[1] = {half_w, 0, total_w - half_w, total_h};
        }
    } else {
        // Multi-monitor on a single display falls back to horizontal split
        const std::uint32_t half_h = total_h / 2;
        if (preserve_aspect_ratio) {
            std::uint32_t w = (half_h * 16) / 9;
            std::uint32_t h = half_h;
            if (w > total_w) {
                w = total_w;
                h = (w * 9) / 16;
            }
            const std::uint32_t offset_x = (total_w - w) / 2;
            const std::uint32_t offset_y = (half_h - h) / 2;
            rects[0] = {offset_x, offset_y, w, h};
            rects[1] = {offset_x, half_h + offset_y, w, h};
        } else {
            rects[0] = {0, 0, total_w, half_h};
            rects[1] = {0, half_h, total_w, total_h - half_h};
        }
    }
    return rects;
}

// Computes 2-player viewports across physical monitors
inline std::array<ViewportRect, 2> compute_multi_monitor_viewports(
    const std::vector<ViewportRect>& monitors) noexcept
{
    std::array<ViewportRect, 2> rects{};
    if (monitors.empty()) return rects;
    if (monitors.size() >= 2) {
        rects[0] = monitors[0];
        rects[1] = monitors[1];
    } else {
        // Fall back to horizontal split on the single available monitor
        const auto& m = monitors[0];
        const std::uint32_t half_h = m.height / 2;
        rects[0] = {m.x, m.y, m.width, half_h};
        rects[1] = {m.x, m.y + half_h, m.width, m.height - half_h};
    }
    return rects;
}

// Pure logic for XInput slot virtualization (Decision 4)
// When splitscreen is active:
// - Slot 0 queries route to assigned physical pad
// - Slots 1..3 return false (disconnected)
// When inactive:
// - Pass through query_slot 1:1
inline bool remap_pad_slot_logic(
    bool is_guest,
    bool splitscreen_active,
    std::uint32_t query_slot,
    std::uint32_t p1_pad,
    std::uint32_t guest_pad,
    std::uint32_t& out_physical_pad) noexcept
{
    if (is_guest) {
        if (query_slot == 0) {
            out_physical_pad = guest_pad;
            return true;
        }
        return false;
    }

    if (splitscreen_active) {
        if (query_slot == 0) {
            out_physical_pad = p1_pad;
            return true;
        }
        return false;
    }

    out_physical_pad = query_slot;
    return true;
}

// Monotonic clock helper in milliseconds
inline std::uint64_t current_time_ms() noexcept {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count()
    );
}

// Graphics optimization presets (Slice 1.8, Decision 56)
inline std::vector<std::string> default_graphics_presets() noexcept {
    return {"Low", "Medium", "High", "Ultra"};
}

inline std::string next_graphics_preset(
    std::string_view current,
    const std::vector<std::string>& available) noexcept
{
    if (available.empty()) return "Low";
    for (std::size_t i = 0; i < available.size(); ++i) {
        if (available[i] == current) {
            return available[(i + 1) % available.size()];
        }
    }
    return available[0];
}

// Inter-process state block shared between Host and Guest (Slice 1.8 refinement, Decision 56)
struct SplitscreenIPCState {
    std::uint32_t magic{0x53504C54}; // 'SPLT'
    std::uint32_t version{1};
    std::uint32_t sequence{0};
    char graphics_preset[64]{"Low"};
    bool optimize_graphics{true};
    bool hdr_enabled{false};
    bool show_fps{false};
};

// Two-step controller join state machine (Slice 1.7, Decision 55)
enum class JoinPromptState : std::uint8_t {
    idle,
    armed,
    spawning
};

inline std::string_view join_prompt_state_name(JoinPromptState s) noexcept {
    switch (s) {
        case JoinPromptState::idle:     return "idle";
        case JoinPromptState::armed:    return "armed";
        case JoinPromptState::spawning: return "spawning";
    }
    return "idle";
}

enum class JoinPromptEvent : std::uint8_t {
    none,
    prompt_arm,        // First START: shows "Player 2: press START again to join"
    confirmed,         // Second START within window: spawn P2
    cancelled,         // Cancelled by another button on the armed pad or disconnect
    timeout,           // 5s window expired without second START
    blocked_by_guard   // START pressed but blocked by safety guard (e.g. not singleplayer freeskate)
};

class JoinPromptStateMachine {
public:
    static constexpr std::uint64_t kConfirmWindowMs = 5000;

    JoinPromptState state() const noexcept { return state_; }
    std::uint32_t armed_slot() const noexcept { return armed_slot_; }
    std::uint64_t arm_time_ms() const noexcept { return arm_time_ms_; }
    bool is_armed() const noexcept { return state_ == JoinPromptState::armed; }
    bool is_spawning() const noexcept { return state_ == JoinPromptState::spawning; }

    void reset() noexcept {
        state_ = JoinPromptState::idle;
        armed_slot_ = 0;
        arm_time_ms_ = 0;
        for (auto& down : slot_start_down_) {
            down = false;
        }
    }

    JoinPromptEvent check_timeout(std::uint64_t now_ms) noexcept {
        if (state_ == JoinPromptState::armed) {
            if (now_ms >= arm_time_ms_ && (now_ms - arm_time_ms_) > kConfirmWindowMs) {
                reset();
                return JoinPromptEvent::timeout;
            }
        }
        return JoinPromptEvent::none;
    }

    // Process a tick for a candidate gamepad slot.
    // slot: gamepad slot index (0..3)
    // connected: whether controller is connected
    // wButtons: XInput wButtons bitmask
    // now_ms: current monotonic time in milliseconds
    // guard_passed: true if safety guards allow splitscreen (singleplayer freeskate)
    JoinPromptEvent update_slot(
        std::uint32_t slot,
        bool connected,
        std::uint16_t wButtons,
        std::uint64_t now_ms,
        bool guard_passed) noexcept
    {
        if (slot >= 4) return JoinPromptEvent::none;

        if (state_ == JoinPromptState::spawning) {
            return JoinPromptEvent::none;
        }

        constexpr std::uint16_t kStartMask = 0x0010; // XINPUT_GAMEPAD_START

        if (state_ == JoinPromptState::armed) {
            // Check timeout first
            if (now_ms >= arm_time_ms_ && (now_ms - arm_time_ms_) > kConfirmWindowMs) {
                reset();
                return JoinPromptEvent::timeout;
            }

            // Only inputs on the armed controller affect confirmation/cancellation
            if (slot == armed_slot_) {
                if (!connected) {
                    reset();
                    return JoinPromptEvent::cancelled;
                }

                const bool start_down = (wButtons & kStartMask) != 0;
                const bool other_down = (wButtons & ~kStartMask) != 0;

                if (other_down) {
                    reset();
                    return JoinPromptEvent::cancelled;
                }

                const bool prev_down = slot_start_down_[slot];
                slot_start_down_[slot] = start_down;

                // A second START press (transition from released to pressed)
                if (start_down && !prev_down) {
                    state_ = JoinPromptState::spawning;
                    return JoinPromptEvent::confirmed;
                }
            }
            return JoinPromptEvent::none;
        }

        // State is idle
        if (!connected) {
            slot_start_down_[slot] = false;
            return JoinPromptEvent::none;
        }

        const bool start_down = (wButtons & kStartMask) != 0;
        const bool prev_down = slot_start_down_[slot];
        slot_start_down_[slot] = start_down;

        if (start_down && !prev_down) {
            // Fresh START press while idle
            if (!guard_passed) {
                return JoinPromptEvent::blocked_by_guard;
            }
            state_ = JoinPromptState::armed;
            armed_slot_ = slot;
            arm_time_ms_ = now_ms;
            return JoinPromptEvent::prompt_arm;
        }

        return JoinPromptEvent::none;
    }

private:
    JoinPromptState state_{JoinPromptState::idle};
    std::uint32_t armed_slot_{0};
    std::uint64_t arm_time_ms_{0};
    std::array<bool, 4> slot_start_down_{false, false, false, false};
};

// Verifies that the resolved executable filename matches Skate.exe
inline bool is_expected_game_executable(std::wstring_view exe_path) noexcept {
    if (exe_path.empty()) return false;
    const auto last_slash = exe_path.find_last_of(L"\\/");
    const auto filename = (last_slash == std::wstring_view::npos) ? exe_path : exe_path.substr(last_slash + 1);
#ifdef _WIN32
    return _wcsicmp(std::wstring(filename).c_str(), L"Skate.exe") == 0;
#else
    if (filename.size() != 9) return false;
    constexpr wchar_t expected[] = L"skate.exe";
    for (std::size_t i = 0; i < 9; ++i) {
        if (std::towlower(filename[i]) != expected[i]) return false;
    }
    return true;
#endif
}

// Case-insensitive comparator for environment variable keys
struct CaseInsensitiveWStringCompare {
    bool operator()(const std::wstring& a, const std::wstring& b) const noexcept {
#ifdef _WIN32
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
#else
        return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(),
            [](wchar_t c1, wchar_t c2) {
                return std::towlower(c1) < std::towlower(c2);
            });
#endif
    }
};

// Parses a single environment variable string entry (e.g. "FOO=BAR" or "=C:=C:\dir").
// Preserves hidden per-drive directory variables (=C:) but rejects per-process exit codes (=ExitCode).
inline bool parse_environment_entry(
    std::wstring_view entry,
    std::wstring& key,
    std::wstring& value) noexcept
{
    if (entry.empty()) return false;
    if (entry[0] == L'=') {
        const auto eq = entry.find(L'=', 1);
        if (eq == std::wstring_view::npos) return false;
        auto k = std::wstring(entry.substr(0, eq));
#ifdef _WIN32
        if (_wcsicmp(k.c_str(), L"=ExitCode") == 0 || _wcsicmp(k.c_str(), L"=ExitCodeAscii") == 0) {
            return false;
        }
#else
        std::wstring lower_k = k;
        for (auto& ch : lower_k) ch = static_cast<wchar_t>(std::towlower(ch));
        if (lower_k == L"=exitcode" || lower_k == L"=exitcodeascii") {
            return false;
        }
#endif
        key = std::move(k);
        value = std::wstring(entry.substr(eq + 1));
        return true;
    }
    const auto eq = entry.find(L'=');
    if (eq == std::wstring_view::npos || eq == 0) return false;
    key = std::wstring(entry.substr(0, eq));
    value = std::wstring(entry.substr(eq + 1));
    return true;
}

// Parses a double-NUL-terminated environment block into a case-insensitively sorted map
inline std::map<std::wstring, std::wstring, CaseInsensitiveWStringCompare> parse_environment_block(const wchar_t* env_strings) {
    std::map<std::wstring, std::wstring, CaseInsensitiveWStringCompare> env_map;
    if (!env_strings) return env_map;
    const wchar_t* cur = env_strings;
    while (*cur) {
        std::wstring_view entry(cur);
        cur += entry.size() + 1;
        std::wstring k, v;
        if (parse_environment_entry(entry, k, v)) {
            env_map[std::move(k)] = std::move(v);
        }
    }
    return env_map;
}

} // namespace dingosdk::splitscreen
