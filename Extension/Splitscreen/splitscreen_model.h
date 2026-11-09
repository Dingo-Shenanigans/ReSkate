#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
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
    if (text == "spatial_pan" || text == "pan" || text == "spatial" || text == "separated") return AudioMode::spatial_pan;
    if (text == "mute_guest" || text == "mute_p2" || text == "p1_only" || text == "mute") return AudioMode::mute_guest;
    return AudioMode::full_both;
}

struct ChannelVolumes {
    float left{1.0f};
    float right{1.0f};

    bool operator==(const ChannelVolumes& other) const noexcept {
        return std::fabs(left - other.left) < 0.001f && std::fabs(right - other.right) < 0.001f;
    }
};

// Computes per-instance master channel volume multipliers (Decisions 7, 53)
inline ChannelVolumes compute_channel_volumes(
    AudioMode mode,
    bool is_guest,
    Layout layout = Layout::horizontal,
    bool inverted = false) noexcept
{
    if (mode == AudioMode::full_both) {
        return {1.0f, 1.0f};
    }

    if (mode == AudioMode::mute_guest) {
        if (is_guest) {
            return {0.0f, 0.0f};
        }
        return {1.0f, 1.0f};
    }

    // mode == AudioMode::spatial_pan (Separated Audio)
    // Vertical split: Left viewport (P1) routes to Left channel, Right viewport (P2) routes to Right channel
    // Horizontal split / Multi-Monitor: Default P1 -> Left, P2 -> Right
    (void)layout;
    bool route_left = !is_guest;
    if (inverted) {
        route_left = !route_left;
    }

    if (route_left) {
        return {1.0f, 0.0f};
    } else {
        return {0.0f, 1.0f};
    }
}

// Downmixes stereo PCM audio frames to center-mixed mono across channels 0 and 1 (Decisions 7, 16)
inline void downmix_stereo_to_mono(float* left, float* right, std::size_t frames) noexcept {
    if (!left || !right || frames == 0) return;
    for (std::size_t i = 0; i < frames; ++i) {
        const float mid = 0.5f * (left[i] + right[i]);
        left[i] = mid;
        right[i] = mid;
    }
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

// Computes the full-monitor backing layer rectangles for active splitscreen (Slice 1.9, Decision 57).
// - In Multi-Monitor mode with 2+ displays, each monitor with a tile (monitors 0 and 1) is covered.
// - In Single-Display mode (Horizontal, Vertical, or Multi-Monitor fallback), the active monitor is covered.
inline std::vector<ViewportRect> compute_backing_rects(
    const ViewportRect& active_monitor,
    const std::vector<ViewportRect>& all_monitors,
    Layout lay) noexcept
{
    std::vector<ViewportRect> rects;
    if (lay == Layout::multi_monitor && all_monitors.size() >= 2) {
        if (all_monitors[0].width > 0 && all_monitors[0].height > 0) {
            rects.push_back(all_monitors[0]);
        }
        if (all_monitors[1].width > 0 && all_monitors[1].height > 0) {
            rects.push_back(all_monitors[1]);
        }
        return rects;
    }
    if (active_monitor.width > 0 && active_monitor.height > 0) {
        rects.push_back(active_monitor);
    } else if (!all_monitors.empty() && all_monitors[0].width > 0 && all_monitors[0].height > 0) {
        rects.push_back(all_monitors[0]);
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

inline int preset_to_level(std::string_view preset) noexcept {
    std::string lower(preset);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.find("ultra") != std::string_view::npos || lower.find("max") != std::string_view::npos) return 3;
    if (lower.find("high") != std::string_view::npos || lower.find("quality") != std::string_view::npos) return 2;
    if (lower.find("medium") != std::string_view::npos || lower.find("balanced") != std::string_view::npos) return 1;
    return 0; // Low / Minimum / Performance
}

inline constexpr std::size_t kMaxMonitors = 4;

// The graphics options written into a guest's settings container. The host's current splitscreen
// options always win; the preset-derived fallback only fills in when the host has none. (Before,
// the guest container's own options won whenever they were non-empty, so a guest booted with stale
// graphics instead of the splitscreen profile.)
inline std::string guest_options_to_write(std::string_view host_options, std::string_view fallback) {
    return std::string(host_options.empty() ? fallback : host_options);
}

// Resolves which physical monitor index (0..kMaxMonitors-1) an instance occupies
// for a given layout, total monitor count, and per-player monitor indices.
// - In Multi-Monitor mode with 2+ displays: Host occupies p1_monitor, Guest occupies p2_monitor.
// - In Horizontal or Vertical splitscreen (or single-display fallback): both Host and Guest
//   occupy p1_monitor.
inline std::size_t resolve_monitor_index_for_layout(
    Layout lay,
    std::size_t monitor_count,
    std::size_t p1_monitor,
    std::size_t p2_monitor,
    bool for_guest) noexcept
{
    if (monitor_count == 0) return 0;
    const std::size_t max_idx = std::min<std::size_t>(monitor_count - 1, kMaxMonitors - 1);
    if (lay == Layout::multi_monitor && monitor_count >= 2) {
        const std::size_t target = for_guest ? p2_monitor : p1_monitor;
        if (target < monitor_count) {
            return std::min<std::size_t>(target, max_idx);
        }
        return for_guest ? 1 : 0;
    }
    if (p1_monitor < monitor_count) {
        return std::min<std::size_t>(p1_monitor, max_idx);
    }
    return 0;
}

inline std::size_t resolve_monitor_index_for_layout(
    Layout lay,
    std::size_t monitor_count,
    std::size_t host_monitor_index,
    bool for_guest) noexcept
{
    return resolve_monitor_index_for_layout(lay, monitor_count, host_monitor_index, 1, for_guest);
}

struct PlayerMonitorAssignment {
    std::uint32_t p1_monitor{};
    std::uint32_t p2_monitor{};

    bool operator==(const PlayerMonitorAssignment& other) const noexcept {
        return p1_monitor == other.p1_monitor && p2_monitor == other.p2_monitor;
    }
};

// In multi-monitor mode, instances must not occupy the same monitor.
// If monitor_count equals the number of players (2), rotate them upon selection.
inline PlayerMonitorAssignment resolve_player_monitors_on_change(
    std::uint32_t current_p1,
    std::uint32_t current_p2,
    std::uint32_t changing_player_slot,
    std::uint32_t selected_monitor,
    std::uint32_t monitor_count,
    Layout layout) noexcept
{
    if (monitor_count == 0) {
        return {0, 0};
    }
    const std::uint32_t clamped = std::min(selected_monitor, monitor_count - 1);
    if (layout != Layout::multi_monitor || monitor_count < 2) {
        if (changing_player_slot == 0) {
            return {clamped, current_p2};
        } else {
            return {current_p1, clamped};
        }
    }

    if (monitor_count == 2) {
        if (changing_player_slot == 0) {
            return {clamped, 1 - clamped};
        } else {
            return {1 - clamped, clamped};
        }
    }

    if (changing_player_slot == 0) {
        std::uint32_t new_p2 = current_p2;
        if (new_p2 == clamped) {
            new_p2 = (clamped + 1) % monitor_count;
        }
        return {clamped, new_p2};
    } else {
        std::uint32_t new_p1 = current_p1;
        if (new_p1 == clamped) {
            new_p1 = (clamped + 1) % monitor_count;
        }
        return {new_p1, clamped};
    }
}

inline PlayerMonitorAssignment ensure_distinct_monitors_for_layout(
    std::uint32_t p1,
    std::uint32_t p2,
    std::uint32_t monitor_count,
    Layout layout) noexcept
{
    if (layout == Layout::multi_monitor && monitor_count >= 2 && p1 == p2) {
        if (monitor_count == 2) {
            return {p1, 1 - p1};
        }
        return {p1, (p1 + 1) % monitor_count};
    }
    return {p1, p2};
}

// Inter-process state block shared between Host and Guest (Slice 1.8 refinement, Decision 56)
struct SplitscreenIPCState {
    std::uint32_t magic{0x53504C54}; // 'SPLT'
    std::uint32_t version{1};
    std::uint32_t sequence{0};
    char graphics_preset[64]{"Low"};
    char target_framerate[32]{"60 FPS"};
    char options_str[2048]{};
    bool optimize_graphics{true};
    bool monitor_hdr[kMaxMonitors]{false, false, false, false};
    std::uint32_t host_monitor_index{0};
    std::uint32_t p1_monitor{0};
    std::uint32_t p2_monitor{1};
    bool show_fps{false};
    bool splitscreen_profile_active{false};
    Layout layout{Layout::horizontal};
    bool preserve_aspect_ratio{true};
    AudioMode audio_mode{AudioMode::full_both};
    bool audio_inverted{false};

    // Multiplayer Session Sync (Phase 2, Decision 3)
    std::uint64_t host_steam_id{0};
    std::uint64_t host_secret{0};
    std::uint16_t host_port{25200};
    bool host_session_active{false};
};

struct LateralOffset {
    float x{0.0f};
    float z{0.0f};
};

// Computes lateral perpendicular offset from a skater heading in degrees (Decision 44).
// 0 deg = +Z, 90 deg = +X (clockwise seen from above, trainer telemetry). Perpendicular to skater's right side.
inline LateralOffset compute_lateral_offset(float heading_deg, float distance = 2.0f) noexcept {
    const float rad = heading_deg * (3.14159265358979323846f / 180.0f);
    return { distance * std::cos(rad), -distance * std::sin(rad) };
}

inline void compute_lateral_offset(float heading_rad, float distance, float& out_dx, float& out_dz) noexcept {
    out_dx = distance * std::cos(heading_rad);
    out_dz = -distance * std::sin(heading_rad);
}

struct ParsedDirectAddress {
    std::uint32_t ip{0};
    std::uint16_t port{0};
};

// Parses IP address and port from text (e.g. "127.0.0.1:25200" or "localhost:25200").
inline std::optional<ParsedDirectAddress> parse_direct_address(std::string_view text) noexcept {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    if (text.empty()) return std::nullopt;

    const auto colon = text.find(':');
    std::string_view ip_str = text;
    std::uint16_t port = 0;
    if (colon != std::string_view::npos) {
        ip_str = text.substr(0, colon);
        const auto port_str = text.substr(colon + 1);
        unsigned parsed_port = 0;
        if (std::from_chars(port_str.data(), port_str.data() + port_str.size(), parsed_port).ec != std::errc{} ||
            parsed_port < 1 || parsed_port > 65535) {
            return std::nullopt;
        }
        port = static_cast<std::uint16_t>(parsed_port);
    }

    std::uint32_t ip = 0;
    if (ip_str == "127.0.0.1" || ip_str == "localhost") {
        ip = 0x7F000001;
        return ParsedDirectAddress{ip, port};
    }

    unsigned octets[4]{};
    int octet_idx = 0;
    std::string_view remaining = ip_str;
    while (!remaining.empty() && octet_idx < 4) {
        const auto dot = remaining.find('.');
        const auto part = (dot == std::string_view::npos) ? remaining : remaining.substr(0, dot);
        unsigned val = 0;
        if (std::from_chars(part.data(), part.data() + part.size(), val).ec != std::errc{} || val > 255) {
            return std::nullopt;
        }
        octets[octet_idx++] = val;
        if (dot == std::string_view::npos) {
            remaining = {};
            break;
        }
        remaining.remove_prefix(dot + 1);
    }
    if (octet_idx == 4 && remaining.empty()) {
        ip = (octets[0] << 24) | (octets[1] << 16) | (octets[2] << 8) | octets[3];
        return ParsedDirectAddress{ip, port};
    }
    return std::nullopt;
}

inline bool parse_direct_address(std::string_view text, std::uint32_t& out_ip, std::uint16_t& out_port) noexcept {
    const auto parsed = parse_direct_address(text);
    if (!parsed) return false;
    out_ip = parsed->ip;
    out_port = parsed->port;
    return true;
}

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

// Player badge layout calculation for top-right viewport positioning (Decision 58)
// Badges are larger and show only the number ("1", "2", ...), with no "P" prefix (Decision 58).
// Positioned in top-left, scaled with viewport height, rendered with drop shadow without any backing box.
struct PlayerBadgeGeometry {
    float x{0.0f};           // Left coordinate (top-left placement)
    float y{0.0f};           // Top coordinate
    float font_size{0.0f};   // Font size for the number
};

inline PlayerBadgeGeometry compute_player_badge_geometry(float screen_w, float screen_h) noexcept {
    PlayerBadgeGeometry g{};
    if (screen_w <= 0.0f || screen_h <= 0.0f) return g;

    // Viewport height scale: reference 1080p full height has scale 1.0, 540p half height has scale ~0.7
    // Clamped between 0.55 and 1.4 for readability across any custom or ultra-wide resolution
    const float scale = std::clamp(std::sqrt(screen_h / 1080.0f), 0.55f, 1.4f);

    g.font_size = std::round(36.0f * scale);
    const float margin = std::round(24.0f * scale);
    g.x = margin;
    g.y = margin;

    return g;
}

inline const char* get_player_badge_number(bool is_guest, std::uint32_t slot = 0) noexcept {
    if (is_guest) {
        if (slot >= 1) {
            switch (slot) {
                case 1: return "2";
                case 2: return "3";
                case 3: return "4";
                default: return "2";
            }
        }
        return "2";
    }
    return "1";
}

inline const char* get_player_badge_color_hex(bool is_guest) noexcept {
    // Decision 51 & 58: Player 1 = Cyan (#00d2ff), Player 2 = Orange (#ff9900)
    return is_guest ? "#ff9900" : "#00d2ff";
}

// Decision 59: Pause menu tab filter for guest (only Map, Splitscreen, and Skater Customization)
inline bool is_tab_allowed_for_guest(std::string_view tab_name, bool is_reskate_splitscreen_tab = false) noexcept {
    if (is_reskate_splitscreen_tab) return true;
    std::string lower(tab_name);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.find("map") != std::string_view::npos || lower.find("world") != std::string_view::npos) return true;
    if (lower.find("skater") != std::string_view::npos || lower.find("customiz") != std::string_view::npos ||
        lower.find("character") != std::string_view::npos || lower.find("cas") != std::string_view::npos ||
        lower.find("style") != std::string_view::npos || lower == "me" || lower == "id_menu_me" ||
        lower.find("appearance") != std::string_view::npos || lower.find("look") != std::string_view::npos) return true;
    return false;
}

// Decision 59: Additional settings menu row filter for guest (only Skatepedia and Drop Out)
inline bool is_settings_row_allowed_for_guest(std::string_view row_name) noexcept {
    std::string lower(row_name);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.find("skatepedia") != std::string_view::npos) return true;
    if (lower.find("drop out") != std::string_view::npos || lower.find("dropout") != std::string_view::npos ||
        lower.find("quit") != std::string_view::npos) return true;
    return false;
}

// Decision 62: Chat slash commands validation
inline bool is_valid_splitscreen_command(std::string_view cmd) noexcept {
    return cmd == "splitscreen" || cmd == "ss" || cmd == "tp" || cmd == "dropout";
}

// Decision 66: Dynamic Auto-Optimization Target Framerate Scaler
struct AutoOptimizerConfig {
    float target_fps{60.0f};          // 30.0f, 60.0f, 120.0f
    float budget_ms{16.6667f};        // 1000.0f / target_fps
    float step_down_threshold_ms{17.54f}; // budget / 0.95 (falling below 95% target FPS)
    float headroom_threshold_ms{14.16f};  // budget * 0.85 (more than 15% headroom)
    float eval_window_sec{1.5f};      // 1.5s evaluation window
    float headroom_required_sec{5.0f};// sustained headroom for 5+ seconds
};

inline AutoOptimizerConfig make_auto_optimizer_config(float target_fps) noexcept {
    AutoOptimizerConfig cfg{};
    cfg.target_fps = (target_fps > 0.0f) ? target_fps : 60.0f;
    cfg.budget_ms = 1000.0f / cfg.target_fps;
    cfg.step_down_threshold_ms = cfg.budget_ms / 0.95f; // < 95% target FPS
    cfg.headroom_threshold_ms = cfg.budget_ms * 0.85f;  // > 15% headroom
    cfg.eval_window_sec = 1.5f;
    cfg.headroom_required_sec = 5.0f;
    return cfg;
}

enum class ScalerAction {
    none,
    step_down,
    step_up
};

inline ScalerAction evaluate_performance_scaler(
    float avg_frame_time_ms,
    float p1_low_frame_time_ms,
    float sustained_headroom_sec,
    const AutoOptimizerConfig& cfg) noexcept
{
    // Step-Down: if average frametime exceeds threshold or 1% low drops significantly (>1.3x budget)
    if (avg_frame_time_ms > cfg.step_down_threshold_ms || p1_low_frame_time_ms > (cfg.budget_ms * 1.30f)) {
        return ScalerAction::step_down;
    }
    // Step-Up: if sustained headroom > 15% for more than 5s without 1% low spikes
    if (avg_frame_time_ms < cfg.headroom_threshold_ms &&
        p1_low_frame_time_ms <= (cfg.budget_ms * 1.05f) &&
        sustained_headroom_sec >= cfg.headroom_required_sec) {
        return ScalerAction::step_up;
    }
    return ScalerAction::none;
}

inline float parse_target_fps_value(std::string_view fps_str) noexcept {
    if (fps_str.find("30") != std::string_view::npos) return 30.0f;
    if (fps_str.find("120") != std::string_view::npos) return 120.0f;
    return 60.0f;
}

// Two Frostbite instances each start a job worker per core and the workers spin, so on a shared
// CPU the one that is not the foreground process (which Windows gives longer time slices) is
// starved. Each instance gets its own half of the logical processors instead. Halves are split
// by index, which keeps hyper-thread siblings together.
inline std::uintptr_t half_affinity_mask(std::uintptr_t system_mask, bool upper_half) noexcept {
    std::vector<unsigned> bits;
    for (unsigned i = 0; i < sizeof(std::uintptr_t) * 8; ++i)
        if (system_mask & (std::uintptr_t{1} << i)) bits.push_back(i);
    if (bits.size() < 4) return 0;
    const std::size_t split = bits.size() / 2;
    std::uintptr_t mask = 0;
    for (std::size_t i = upper_half ? split : 0; i < (upper_half ? bits.size() : split); ++i)
        mask |= std::uintptr_t{1} << bits[i];
    return mask;
}

namespace detail {
    using dingosdk::splitscreen::half_affinity_mask;
}

} // namespace dingosdk::splitscreen
