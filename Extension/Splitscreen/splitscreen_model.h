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
#include <optional>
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

// Computes per-instance master channel volume multipliers (Decisions 7, 53, 77)
// slot: 0 for Player 1 (Host), 1 for Player 2, 2 for Player 3, 3 for Player 4
// active_slots: Bitmask/array of active player slots
inline ChannelVolumes compute_channel_volumes(
    AudioMode mode,
    std::uint32_t slot,
    const std::array<bool, 4>& active_slots,
    Layout layout = Layout::horizontal,
    bool inverted = false) noexcept
{
    (void)layout;
    std::uint32_t active_count = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        if (active_slots[i]) ++active_count;
    }

    if (mode == AudioMode::full_both || active_count <= 1) {
        return {1.0f, 1.0f};
    }

    if (mode == AudioMode::mute_guest) {
        if (slot > 0) {
            return {0.0f, 0.0f};
        }
        return {1.0f, 1.0f};
    }

    // mode == AudioMode::spatial_pan (Separated Audio)
    ChannelVolumes vols{1.0f, 1.0f};

    if (active_count == 3) {
        // 3 Players: Top Host T-Split (Decision 77)
        // Host (slot 0) is top half: Combined (1.0, 1.0)
        // First active guest (bottom-left quadrant): Left (1.0, 0.0)
        // Second active guest (bottom-right quadrant): Right (0.0, 1.0)
        if (slot == 0) {
            vols = {1.0f, 1.0f};
        } else {
            std::uint32_t guest_ordinal = 0;
            for (std::uint32_t s = 1; s < slot && s < 4; ++s) {
                if (active_slots[s]) ++guest_ordinal;
            }
            if (guest_ordinal == 0) {
                vols = {1.0f, 0.0f}; // Bottom-Left quadrant
            } else {
                vols = {0.0f, 1.0f}; // Bottom-Right quadrant
            }
        }
    } else if (active_count >= 4) {
        // 4 Players: 2x2 Quadrant Grid (Decision 77)
        // Left-side players (P1 Top-Left & P3 Bottom-Left) = Left (1.0, 0.0)
        // Right-side players (P2 Top-Right & P4 Bottom-Right) = Right (0.0, 1.0)
        if (slot == 0 || slot == 2) {
            vols = {1.0f, 0.0f};
        } else {
            vols = {0.0f, 1.0f};
        }
    } else {
        // 2 Players: P1 = Left (1.0, 0.0), Guest = Right (0.0, 1.0)
        if (slot == 0) {
            vols = {1.0f, 0.0f};
        } else {
            vols = {0.0f, 1.0f};
        }
    }

    if (inverted) {
        std::swap(vols.left, vols.right);
    }

    return vols;
}

// Backwards-compatible overload for player_index and active_players_count
inline ChannelVolumes compute_channel_volumes(
    AudioMode mode,
    std::uint32_t player_index,
    std::uint32_t active_players_count = 2,
    Layout layout = Layout::horizontal,
    bool inverted = false) noexcept
{
    std::array<bool, 4> active_slots{true, false, false, false};
    for (std::uint32_t i = 1; i < active_players_count && i < 4; ++i) {
        active_slots[i] = true;
    }
    return compute_channel_volumes(mode, player_index, active_slots, layout, inverted);
}

// Backwards-compatible overload for 2-player calls
inline ChannelVolumes compute_channel_volumes(
    AudioMode mode,
    bool is_guest,
    Layout layout = Layout::horizontal,
    bool inverted = false) noexcept
{
    return compute_channel_volumes(mode, is_guest ? 1u : 0u, 2u, layout, inverted);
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

// Computes viewports for any count of players (1..4) inside (total_w, total_h) (Decisions 1, 75)
// - 1 Player: Fullscreen (0, 0, W, H)
// - 2 Players: Horizontal (Top/Bottom) or Vertical (Left/Right)
// - 3 Players (Top Host T-Split): Host (P1) top half, Guest 1 (P2) bottom-left, Guest 2 (P3) bottom-right
// - 4 Players (2x2 Quadrant Grid): Top-Left (P1), Top-Right (P2), Bottom-Left (P3), Bottom-Right (P4)
inline std::vector<ViewportRect> compute_viewports(
    std::uint32_t player_count,
    std::uint32_t total_w,
    std::uint32_t total_h,
    Layout lay,
    [[maybe_unused]] bool preserve_aspect_ratio = false) noexcept
{
    std::vector<ViewportRect> rects;
    if (total_w == 0 || total_h == 0 || player_count == 0) return rects;

    if (player_count == 1) {
        rects.push_back({0, 0, total_w, total_h});
        return rects;
    }

    if (player_count == 2) {
        if (lay == Layout::horizontal || lay == Layout::multi_monitor) {
            const std::uint32_t half_h = total_h / 2;
            rects.push_back({0, 0, total_w, half_h});
            rects.push_back({0, half_h, total_w, total_h - half_h});
        } else { // Layout::vertical
            const std::uint32_t half_w = total_w / 2;
            rects.push_back({0, 0, half_w, total_h});
            rects.push_back({half_w, 0, total_w - half_w, total_h});
        }
        return rects;
    }

    if (player_count == 3) {
        // 3 Players: Top Host T-Split (Decision 75)
        // Host (P1) receives full top half (0, 0, W, H/2)
        // Guest 1 (P2) receives bottom-left quarter (0, H/2, W/2, H/2)
        // Guest 2 (P3) receives bottom-right quarter (W/2, H/2, W/2, H/2)
        const std::uint32_t half_w = total_w / 2;
        const std::uint32_t half_h = total_h / 2;
        const std::uint32_t rem_w = total_w - half_w;
        const std::uint32_t rem_h = total_h - half_h;

        rects.push_back({0, 0, total_w, half_h});
        rects.push_back({0, half_h, half_w, rem_h});
        rects.push_back({half_w, half_h, rem_w, rem_h});
        return rects;
    }

    // 4 Players: 2x2 Quadrant Grid (Decision 75)
    // Viewport 1 (Top-Left): (0, 0, W/2, H/2)
    // Viewport 2 (Top-Right): (W/2, 0, W/2, H/2)
    // Viewport 3 (Bottom-Left): (0, H/2, W/2, H/2)
    // Viewport 4 (Bottom-Right): (W/2, H/2, W/2, H/2)
    const std::uint32_t half_w = total_w / 2;
    const std::uint32_t half_h = total_h / 2;
    const std::uint32_t rem_w = total_w - half_w;
    const std::uint32_t rem_h = total_h - half_h;

    rects.push_back({0, 0, half_w, half_h});
    rects.push_back({half_w, 0, rem_w, half_h});
    rects.push_back({0, half_h, half_w, rem_h});
    rects.push_back({half_w, half_h, rem_w, rem_h});
    return rects;
}

// Computes 2-player viewports fitting inside (total_w, total_h) on a single display
inline std::array<ViewportRect, 2> compute_viewports_2p(
    std::uint32_t total_w,
    std::uint32_t total_h,
    Layout lay,
    bool preserve_aspect_ratio = false) noexcept
{
    const auto v = compute_viewports(2, total_w, total_h, lay, preserve_aspect_ratio);
    if (v.size() >= 2) {
        return {v[0], v[1]};
    }
    return {};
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

struct ScreenRect {
    int left{};
    int top{};
    int right{};
    int bottom{};

    bool operator==(const ScreenRect& other) const noexcept {
        return left == other.left && top == other.top && right == other.right && bottom == other.bottom;
    }
};

template <typename Win32Rect>
inline ScreenRect from_win32_rect(const Win32Rect& r) noexcept {
    return {static_cast<int>(r.left), static_cast<int>(r.top), static_cast<int>(r.right), static_cast<int>(r.bottom)};
}

template <typename Win32Rect>
inline Win32Rect to_win32_rect(const ScreenRect& r) noexcept {
    Win32Rect res{};
    res.left = static_cast<decltype(res.left)>(r.left);
    res.top = static_cast<decltype(res.top)>(r.top);
    res.right = static_cast<decltype(res.right)>(r.right);
    res.bottom = static_cast<decltype(res.bottom)>(r.bottom);
    return res;
}

struct AssignedPlayerViewport {
    std::uint32_t slot{0}; // 0 = P1 (Host), 1 = P2, 2 = P3, 3 = P4
    std::size_t monitor_idx{0};
    std::size_t ordinal_on_monitor{0};
    std::size_t total_on_monitor{0};
    ViewportRect local_rect{};
    ScreenRect global_rect{};

    bool operator==(const AssignedPlayerViewport& other) const noexcept {
        return slot == other.slot &&
               monitor_idx == other.monitor_idx &&
               ordinal_on_monitor == other.ordinal_on_monitor &&
               total_on_monitor == other.total_on_monitor &&
               local_rect == other.local_rect &&
               global_rect == other.global_rect;
    }
};

// Generalized Layout & Viewport Geometry Engine (Decisions 1, 75)
// Computes local & global desktop coordinates for any combination of active players (1..4)
// distributed across any monitor configuration (1..4 physical displays).
inline std::vector<AssignedPlayerViewport> compute_assigned_viewports(
    const std::vector<ScreenRect>& monitors,
    const std::array<bool, 4>& active_slots,
    const std::array<std::uint32_t, 4>& player_monitors,
    Layout layout,
    bool preserve_aspect_ratio = false,
    const std::array<Layout, 4>& monitor_layouts = {Layout::horizontal, Layout::horizontal, Layout::horizontal, Layout::horizontal}) noexcept
{
    std::vector<AssignedPlayerViewport> result;
    const std::vector<ScreenRect> effective_monitors = monitors.empty()
        ? std::vector<ScreenRect>{{0, 0, 1920, 1080}}
        : monitors;
    const std::size_t mon_count = effective_monitors.size();

    // Group active players by target monitor index.
    // If layout != Layout::multi_monitor or mon_count < 2, all active players are routed to player_monitors[0].
    std::vector<std::vector<std::uint32_t>> players_per_monitor(mon_count);
    for (std::uint32_t slot = 0; slot < 4; ++slot) {
        if (!active_slots[slot]) continue;
        std::size_t target_m = 0;
        if (layout == Layout::multi_monitor && mon_count >= 2) {
            target_m = std::min<std::size_t>(player_monitors[slot], mon_count - 1);
        } else {
            target_m = std::min<std::size_t>(player_monitors[0], mon_count - 1);
        }
        players_per_monitor[target_m].push_back(slot);
    }

    // Compute viewports per monitor
    for (std::size_t m_idx = 0; m_idx < mon_count; ++m_idx) {
        const auto& players_on_m = players_per_monitor[m_idx];
        if (players_on_m.empty()) continue;

        const auto& mon_rect = effective_monitors[m_idx];
        const int mon_w = mon_rect.right - mon_rect.left;
        const int mon_h = mon_rect.bottom - mon_rect.top;
        if (mon_w <= 0 || mon_h <= 0) continue;

        const Layout m_layout = (layout == Layout::multi_monitor)
            ? (m_idx < 4 ? monitor_layouts[m_idx] : Layout::horizontal)
            : layout;

        const auto vps = compute_viewports(
            static_cast<std::uint32_t>(players_on_m.size()),
            static_cast<std::uint32_t>(mon_w),
            static_cast<std::uint32_t>(mon_h),
            m_layout,
            preserve_aspect_ratio);

        for (std::size_t ord = 0; ord < players_on_m.size() && ord < vps.size(); ++ord) {
            const std::uint32_t slot = players_on_m[ord];
            const auto& vp = vps[ord];
            AssignedPlayerViewport avp{};
            avp.slot = slot;
            avp.monitor_idx = m_idx;
            avp.ordinal_on_monitor = ord;
            avp.total_on_monitor = players_on_m.size();
            avp.local_rect = vp;
            avp.global_rect.left = mon_rect.left + static_cast<int>(vp.x);
            avp.global_rect.top = mon_rect.top + static_cast<int>(vp.y);
            avp.global_rect.right = avp.global_rect.left + static_cast<int>(vp.width);
            avp.global_rect.bottom = avp.global_rect.top + static_cast<int>(vp.height);
            result.push_back(avp);
        }
    }

    // Sort by player slot for predictable indexing
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a.slot < b.slot;
    });

    return result;
}

inline const AssignedPlayerViewport* find_viewport_for_slot(
    const std::vector<AssignedPlayerViewport>& viewports,
    std::uint32_t slot) noexcept
{
    for (const auto& vp : viewports) {
        if (vp.slot == slot) return &vp;
    }
    return nullptr;
}

template <typename Win32Rect>
inline std::vector<AssignedPlayerViewport> compute_assigned_viewports_win32(
    const std::vector<Win32Rect>& win32_monitors,
    const bool active_slots[4],
    const std::uint32_t player_monitors[4],
    Layout layout,
    bool preserve_aspect_ratio = false,
    const Layout monitor_layouts[4] = nullptr) noexcept
{
    std::vector<ScreenRect> monitors;
    monitors.reserve(win32_monitors.size());
    for (const auto& r : win32_monitors) {
        monitors.push_back(from_win32_rect(r));
    }
    std::array<bool, 4> slots_arr{active_slots[0], active_slots[1], active_slots[2], active_slots[3]};
    std::array<std::uint32_t, 4> mons_arr{player_monitors[0], player_monitors[1], player_monitors[2], player_monitors[3]};
    std::array<Layout, 4> lay_arr{
        monitor_layouts ? monitor_layouts[0] : Layout::horizontal,
        monitor_layouts ? monitor_layouts[1] : Layout::horizontal,
        monitor_layouts ? monitor_layouts[2] : Layout::horizontal,
        monitor_layouts ? monitor_layouts[3] : Layout::horizontal
    };
    return compute_assigned_viewports(monitors, slots_arr, mons_arr, layout, preserve_aspect_ratio, lay_arr);
}

// Sentinel indicating a player's controller is currently disconnected / unassigned
inline constexpr std::uint32_t kUnassignedPad = 0xFFu;

// Pure logic for XInput slot virtualization (Decision 4)
// When splitscreen is active:
// - Slot 0 queries route to assigned physical pad (if < 4)
// - Slots 1..3 (or unassigned pad >= 4) return false (disconnected)
// When inactive:
// - Pass through query_slot 1:1 (if < 4)
inline bool remap_pad_slot_logic(
    bool is_guest,
    bool splitscreen_active,
    std::uint32_t query_slot,
    std::uint32_t p1_pad,
    std::uint32_t guest_pad,
    std::uint32_t& out_physical_pad) noexcept
{
    if (is_guest) {
        if (query_slot == 0 && guest_pad < 4) {
            out_physical_pad = guest_pad;
            return true;
        }
        return false;
    }

    if (splitscreen_active) {
        if (query_slot == 0 && p1_pad < 4) {
            out_physical_pad = p1_pad;
            return true;
        }
        return false;
    }

    if (query_slot < 4) {
        out_physical_pad = query_slot;
        return true;
    }
    return false;
}

struct RawGamepadSample {
    bool connected{false};
    std::uint32_t packet{0};
    std::uint16_t buttons{0};
    std::uint8_t left_trigger{0};
    std::uint8_t right_trigger{0};
    std::int16_t thumb_lx{0};
    std::int16_t thumb_ly{0};
    std::int16_t thumb_rx{0};
    std::int16_t thumb_ry{0};
};

// Filters ghost/mirrored controller states where a higher XInput slot reports the exact same
// non-zero packet and active non-neutral analog/button state as an earlier connected slot.
inline void deduplicate_xinput_samples(std::array<RawGamepadSample, 4>& samples) noexcept {
    for (std::size_t k = 1; k < 4; ++k) {
        if (!samples[k].connected || samples[k].packet == 0) continue;
        const bool has_active_input =
            samples[k].buttons != 0 ||
            samples[k].left_trigger > 10 ||
            samples[k].right_trigger > 10 ||
            std::abs(int{samples[k].thumb_lx}) > 4000 ||
            std::abs(int{samples[k].thumb_ly}) > 4000 ||
            std::abs(int{samples[k].thumb_rx}) > 4000 ||
            std::abs(int{samples[k].thumb_ry}) > 4000;
        if (!has_active_input) continue;

        for (std::size_t j = 0; j < k; ++j) {
            if (!samples[j].connected) continue;
            if (samples[j].packet == samples[k].packet &&
                samples[j].buttons == samples[k].buttons &&
                samples[j].left_trigger == samples[k].left_trigger &&
                samples[j].right_trigger == samples[k].right_trigger &&
                samples[j].thumb_lx == samples[k].thumb_lx &&
                samples[j].thumb_ly == samples[k].thumb_ly &&
                samples[j].thumb_rx == samples[k].thumb_rx &&
                samples[j].thumb_ry == samples[k].thumb_ry)
            {
                samples[k].connected = false;
                break;
            }
        }
    }
}

struct ControllerTransition {
    enum class Type : std::uint8_t {
        disconnected,
        reconnected,
        swapped,
        assigned
    };
    Type type{Type::disconnected};
    std::uint32_t player_slot{0};           // 0..3 (P1..P4)
    std::uint32_t pad_slot{kUnassignedPad}; // 0..3 or kUnassignedPad
    std::uint32_t other_player_slot{0};
    std::uint32_t other_pad_slot{kUnassignedPad};
};

// Host-authoritative controller assignment and reconnection state machine.
// Guarantees:
// 1. No two active connected players ever share the same physical pad.
// 2. When an active player's pad disconnects, that player transitions to kUnassignedPad (disconnected).
// 3. When any physical pad connects (and is not already owned by a connected active player), it is
//    assigned strictly to the lowest-numbered disconnected active player (P1 -> P2 -> P3 -> P4).
// 4. Higher disconnected active players remain kUnassignedPad until another physical pad connects.
class ControllerAssignmentManager {
public:
    ControllerAssignmentManager() noexcept = default;

    const std::array<std::uint32_t, 4>& player_pads() const noexcept { return player_pads_; }
    const std::array<bool, 4>& player_connected() const noexcept { return player_connected_; }

    std::uint32_t get_player_pad(std::uint32_t player_slot) const noexcept {
        if (player_slot >= 4) return kUnassignedPad;
        return player_pads_[player_slot];
    }

    bool is_player_connected(std::uint32_t player_slot) const noexcept {
        if (player_slot >= 4) return false;
        return player_connected_[player_slot];
    }

    bool all_active_players_connected(const std::array<bool, 4>& active_players) const noexcept {
        for (std::size_t p = 0; p < 4; ++p) {
            if (active_players[p] && !player_connected_[p]) {
                return false;
            }
        }
        return true;
    }

    bool is_pad_assigned_to_active_player(const std::array<bool, 4>& active_players, std::uint32_t pad) const noexcept {
        if (pad >= 4) return false;
        for (std::size_t p = 0; p < 4; ++p) {
            if (active_players[p] && player_connected_[p] && player_pads_[p] == pad) {
                return true;
            }
        }
        return false;
    }

    void on_guest_spawned(
        std::uint32_t guest_slot,
        std::uint32_t requested_pad,
        const std::array<bool, 4>& active_players,
        const std::array<bool, 4>& physical_connected) noexcept
    {
        if (guest_slot < 1 || guest_slot > 3) return;

        bool can_use_requested = (requested_pad < 4) && physical_connected[requested_pad];
        if (can_use_requested) {
            for (std::size_t p = 0; p < 4; ++p) {
                if (p != guest_slot && active_players[p] && player_connected_[p] && player_pads_[p] == requested_pad) {
                    can_use_requested = false;
                    break;
                }
            }
        }

        if (can_use_requested) {
            player_pads_[guest_slot] = requested_pad;
            player_connected_[guest_slot] = true;
            normalize_inactive_players(active_players, physical_connected);
        } else {
            player_pads_[guest_slot] = kUnassignedPad;
            player_connected_[guest_slot] = false;
            update(active_players, physical_connected, nullptr);
        }
    }

    bool set_player_pad_manual(
        std::uint32_t player_slot,
        std::uint32_t target_pad,
        const std::array<bool, 4>& active_players,
        const std::array<bool, 4>& physical_connected,
        std::uint32_t* out_swapped_player = nullptr,
        std::uint32_t* out_swapped_pad = nullptr) noexcept
    {
        if (player_slot >= 4 || target_pad >= 4) return false;
        if (out_swapped_player) *out_swapped_player = kUnassignedPad;
        if (out_swapped_pad) *out_swapped_pad = kUnassignedPad;

        const std::uint32_t old_pad = player_pads_[player_slot];
        if (old_pad == target_pad && player_connected_[player_slot] == physical_connected[target_pad]) {
            return true;
        }

        for (std::uint32_t other = 0; other < 4; ++other) {
            if (other == player_slot) continue;
            if (player_pads_[other] == target_pad) {
                player_pads_[other] = old_pad;
                player_connected_[other] = (old_pad < 4) && physical_connected[old_pad];
                if (out_swapped_player) *out_swapped_player = other;
                if (out_swapped_pad) *out_swapped_pad = old_pad;
                break;
            }
        }

        player_pads_[player_slot] = target_pad;
        player_connected_[player_slot] = physical_connected[target_pad];
        normalize_inactive_players(active_players, physical_connected);
        return true;
    }

    bool update(
        const std::array<bool, 4>& active_players,
        const std::array<bool, 4>& physical_connected,
        std::vector<ControllerTransition>* out_transitions = nullptr) noexcept
    {
        const auto before_pads = player_pads_;
        const auto before_conn = player_connected_;

        // Step 1: Detect disconnections and enforce strict 1:1 pad ownership among active players
        std::array<bool, 4> pad_claimed{false, false, false, false};
        for (std::uint32_t p = 0; p < 4; ++p) {
            if (!active_players[p]) continue;
            const std::uint32_t pad = player_pads_[p];
            if (pad < 4 && physical_connected[pad] && !pad_claimed[pad]) {
                pad_claimed[pad] = true;
                player_connected_[p] = true;
            } else {
                const bool was_connected = player_connected_[p];
                player_pads_[p] = kUnassignedPad;
                player_connected_[p] = false;
                if (initialized_ && was_connected && out_transitions) {
                    out_transitions->push_back({
                        ControllerTransition::Type::disconnected,
                        p,
                        pad,
                        0,
                        kUnassignedPad
                    });
                }
            }
        }

        // Step 2: Assign any unclaimed connected physical pad strictly to the lowest disconnected active player (P1 -> P2 -> P3 -> P4)
        for (std::uint32_t pad = 0; pad < 4; ++pad) {
            if (!physical_connected[pad] || pad_claimed[pad]) continue;

            for (std::uint32_t p = 0; p < 4; ++p) {
                if (active_players[p] && !player_connected_[p]) {
                    player_pads_[p] = pad;
                    player_connected_[p] = true;
                    pad_claimed[pad] = true;
                    if (out_transitions) {
                        out_transitions->push_back({
                            ControllerTransition::Type::reconnected,
                            p,
                            pad,
                            0,
                            kUnassignedPad
                        });
                    }
                    break;
                }
            }
        }

        // Step 3: Ensure inactive players hold non-conflicting default pad slots for menu readiness
        normalize_inactive_players(active_players, physical_connected);

        initialized_ = true;
        return (player_pads_ != before_pads) || (player_connected_ != before_conn);
    }

private:
    void normalize_inactive_players(
        const std::array<bool, 4>& active_players,
        const std::array<bool, 4>& physical_connected) noexcept
    {
        std::array<bool, 4> used_pads{false, false, false, false};
        for (std::uint32_t p = 0; p < 4; ++p) {
            if (active_players[p] && player_pads_[p] < 4) {
                used_pads[player_pads_[p]] = true;
            }
        }
        for (std::uint32_t p = 0; p < 4; ++p) {
            if (active_players[p]) continue;
            const std::uint32_t cur = player_pads_[p];
            if (cur < 4 && !used_pads[cur]) {
                used_pads[cur] = true;
                player_connected_[p] = physical_connected[cur];
            } else {
                std::uint32_t assigned = kUnassignedPad;
                for (std::uint32_t cand = 0; cand < 4; ++cand) {
                    if (!used_pads[cand]) {
                        assigned = cand;
                        used_pads[cand] = true;
                        break;
                    }
                }
                player_pads_[p] = assigned;
                player_connected_[p] = (assigned < 4) && physical_connected[assigned];
            }
        }
    }

    std::array<std::uint32_t, 4> player_pads_{0, 1, 2, 3};
    std::array<bool, 4> player_connected_{false, false, false, false};
    bool initialized_{false};
};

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

// Resolves which physical monitor index (0..kMaxMonitors-1) a player slot (0..3) occupies
// for a given layout, total monitor count, and per-player monitor assignments.
// - In Multi-Monitor mode with 2+ displays: slot k occupies player_monitors[k].
// - In Horizontal or Vertical splitscreen (or single-display fallback): all slots occupy player_monitors[0].
inline std::size_t resolve_monitor_index_for_slot(
    Layout lay,
    std::size_t monitor_count,
    const std::array<std::uint32_t, 4>& player_monitors,
    std::uint32_t slot) noexcept
{
    if (monitor_count == 0) return 0;
    const std::size_t max_idx = std::min<std::size_t>(monitor_count - 1, kMaxMonitors - 1);
    const std::uint32_t safe_slot = (slot < 4u) ? slot : 0u;
    if (lay == Layout::multi_monitor && monitor_count >= 2) {
        const std::size_t target = player_monitors[safe_slot];
        if (target < monitor_count) {
            return std::min<std::size_t>(target, max_idx);
        }
        return (safe_slot > 0u) ? std::min<std::size_t>(safe_slot, max_idx) : 0u;
    }
    const std::size_t p1_mon = player_monitors[0];
    if (p1_mon < monitor_count) {
        return std::min<std::size_t>(p1_mon, max_idx);
    }
    return 0;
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
// In horizontal or vertical split mode, both players are forced onto the same monitor.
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
        return {clamped, clamped};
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
    Layout /*layout*/ = Layout::horizontal) noexcept
{
    if (monitor_count == 0) {
        return {0, 0};
    }
    const std::uint32_t clamped_p1 = std::min(p1, monitor_count - 1);
    const std::uint32_t clamped_p2 = std::min(p2, monitor_count - 1);
    return {clamped_p1, clamped_p2};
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
    std::uint32_t p2_monitor{0};
    bool show_fps{false};
    bool splitscreen_profile_active{false};
    Layout layout{Layout::horizontal};
    bool preserve_aspect_ratio{false};
    AudioMode audio_mode{AudioMode::full_both};
    bool audio_inverted{false};
    float master_volume{1.0f};

    // Multiplayer Session Sync (Phase 2, Decision 3)
    std::uint64_t host_steam_id{0};
    std::uint64_t host_secret{0};
    std::uint16_t host_port{25200};
    bool host_session_active{false};

    // Customization / CAS Maximize (Phase 4, Slice 4.3, Decision 45)
    bool p1_cas_maximized{false};
    bool p2_cas_maximized{false};

    // 3-4 Player Multi-Instance Expansion (Phase 6, Decisions 9, 74)
    std::uint32_t player_count{2};
    std::uint32_t p3_monitor{0};
    std::uint32_t p4_monitor{0};
    bool p3_cas_maximized{false};
    bool p4_cas_maximized{false};
    bool active_slots[4]{true, false, false, false}; // slot 0=P1, 1=P2, 2=P3, 3=P4
    Layout monitor_layouts[kMaxMonitors]{Layout::horizontal, Layout::horizontal, Layout::horizontal, Layout::horizontal};

    // Host-Authoritative Controller State & XInput Synchronization
    bool xinput_authoritative{false};
    std::uint32_t player_pads[4]{0, 1, 2, 3}; // 0..3 or kUnassignedPad (0xFF)
    bool player_pad_connected[4]{false, false, false, false};
    bool physical_pad_connected[4]{false, false, false, false};
    RawGamepadSample physical_pad_states[4]{};
    std::uint32_t guest_vibration_seq[4]{0, 0, 0, 0};
    std::uint16_t guest_vibration_left[4]{0, 0, 0, 0};
    std::uint16_t guest_vibration_right[4]{0, 0, 0, 0};

    // Environmental Music Grab Synchronization (Phase 6, Slice 6.5)
    std::uint32_t grab_playlist_id{0};
    std::uint32_t grab_sequence{0};

    // Performance Telemetry & Verbose Logging Sync (Phase 8, Slice 8.1)
    bool verbose_logging{false};

    // Phase-staggered DXGI frame pacer shared QPC clock epoch (Phase 8, Slice 8.2)
    std::int64_t pacer_epoch_qpc{0};

    // Sequential one-at-a-time splitscreen map switch coordination (BUG-006)
    bool map_switch_active{false};
    std::int32_t map_switch_active_slot{-1}; // 0=P1 (host), 1=P2, 2=P3, 3=P4, -1=idle/complete
    std::uint64_t map_switch_world{0};
    char map_switch_destination[128]{};

    // Dynamic Fair-Share Equalization Pacer telemetry (Phase 8, Slice 8.2)
    // Single-writer per slot (0=P1, 1=P2, 2=P3, 3=P4).
    std::uint32_t peer_present_fps_x100[4]{0, 0, 0, 0};
    std::uint32_t peer_work_ms_x100[4]{0, 0, 0, 0};
    std::uint32_t peer_in_world[4]{0, 0, 0, 0};
    std::uint64_t peer_heartbeat_ms[4]{0, 0, 0, 0};
    std::uint8_t peer_dropout_requested[4]{0, 0, 0, 0};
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

// Computes per-guest drop-in placement offset relative to P1's heading in degrees (BUG-009):
//   slot 1 (P2): P1's left  (+lateral)
//   slot 2 (P3): P1's right (-lateral)
//   slot 3 (P4): behind P1  (-forward)
// Heading convention: 0 deg = +Z, 90 deg = +X (right-handed Y-up; +X is left when facing +Z).
[[nodiscard]] inline LateralOffset compute_slot_spawn_offset(float heading_deg, std::uint32_t slot, float distance = 2.0f) noexcept {
    const float rad = heading_deg * (3.14159265358979323846f / 180.0f);
    if (slot == 1) {
        return { distance * std::cos(rad), -distance * std::sin(rad) };
    }
    if (slot == 2) {
        return { -distance * std::cos(rad), distance * std::sin(rad) };
    }
    // slot 3 (P4) or fallback: behind P1 (-forward)
    return { -distance * std::sin(rad), -distance * std::cos(rad) };
}

// Evaluates whether a specific guest slot is ready for initial drop-in placement (BUG-009).
// Prevents firing initial placement for P3/P4 merely because P2 is already connected.
[[nodiscard]] inline bool is_guest_slot_ready_for_initial_teleport(
    bool has_process,
    bool already_teleported,
    bool peer_in_world,
    bool slot_connected_in_roster) noexcept {
    return has_process && !already_teleported && peer_in_world && slot_connected_in_roster;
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
        const auto port_res = std::from_chars(port_str.data(), port_str.data() + port_str.size(), parsed_port);
        if (port_res.ec != std::errc{} || port_res.ptr != port_str.data() + port_str.size() ||
            parsed_port < 1 || parsed_port > 65535) {
            return std::nullopt;
        }
        port = static_cast<std::uint16_t>(parsed_port);
    }

    auto is_localhost = [](std::string_view host) noexcept {
        constexpr std::string_view target = "localhost";
        if (host.size() != target.size()) return false;
        for (std::size_t i = 0; i < target.size(); ++i) {
            const char c = host[i];
            const char lower = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
            if (lower != target[i]) return false;
        }
        return true;
    };

    std::uint32_t ip = 0;
    if (ip_str == "127.0.0.1" || is_localhost(ip_str)) {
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
        const auto oct_res = std::from_chars(part.data(), part.data() + part.size(), val);
        if (oct_res.ec != std::errc{} || oct_res.ptr != part.data() + part.size() || val > 255) {
            return std::nullopt;
        }
        octets[octet_idx++] = val;
        if (dot == std::string_view::npos) {
            remaining = {};
            break;
        }
        if (octet_idx == 4) {
            return std::nullopt;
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

inline constexpr std::uint16_t kLoopbackPort = 25200;
inline constexpr std::string_view kExternalSessionBlockedMessage =
    "[Error] Cannot host or join external sessions while splitscreen is active. Despawn guests first.";

// True when `argument` targets local splitscreen loopback (127.0.0.1 or localhost, optionally :25200).
inline bool is_loopback_address(std::string_view argument) noexcept {
    const auto parsed = parse_direct_address(argument);
    return parsed.has_value() && parsed->ip == 0x7F000001u &&
           (parsed->port == 0 || parsed->port == kLoopbackPort);
}

// True when `host` arguments target the local loopback port (25200 [capacity]) rather than a Steam lobby.
inline bool is_loopback_host_argument(std::string_view argument) noexcept {
    while (!argument.empty() && (argument.front() == ' ' || argument.front() == '\t')) argument.remove_prefix(1);
    while (!argument.empty() && (argument.back() == ' ' || argument.back() == '\t')) argument.remove_suffix(1);
    if (argument.empty()) return false;
    unsigned port = 0;
    const auto [ptr, ec] = std::from_chars(argument.data(), argument.data() + argument.size(), port);
    if (ec != std::errc{} || port != kLoopbackPort) return false;
    std::string_view rest(ptr, static_cast<std::size_t>(argument.data() + argument.size() - ptr));
    if (rest.empty()) return true;
    if (rest.front() != ' ' && rest.front() != '\t') return false;
    while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.remove_prefix(1);
    if (rest.empty()) return true;
    unsigned capacity = 0;
    const auto [cap_ptr, cap_ec] = std::from_chars(rest.data(), rest.data() + rest.size(), capacity);
    return cap_ec == std::errc{} && cap_ptr == rest.data() + rest.size() && capacity >= 2 && capacity <= 32;
}

// Session isolation guard (Decisions 22, 89 - Slice 7.1):
// While 1+ splitscreen guests are active (or running as a guest), only local loopback host/join actions are allowed.
inline bool is_session_command_allowed(
    std::string_view action,
    std::string_view argument,
    std::uint32_t active_guests,
    bool is_guest = false) noexcept
{
    if (active_guests == 0 && !is_guest) return true;
    if (action == "host") return !is_guest && is_loopback_host_argument(argument);
    if (action == "join") return is_loopback_address(argument);
    if (action == "host-config" || action == "rejoin" ||
        action == "join-lobby" || action == "join-friend-lobby") {
        return false;
    }
    return true;
}

inline constexpr std::string_view kOnlineBlocksSplitscreenToast =
    "Cannot start splitscreen while connected online. Disconnect to start couch co-op.";
inline constexpr std::string_view kMultiplayerDisabledBySplitscreenTooltip =
    "Disabled while splitscreen is active. Despawn guests to play online.";
inline constexpr std::string_view kSteamInviteBlockedToast =
    "Cannot join online lobby while splitscreen is active.";

// Online-to-splitscreen launch guard (Decision 89 - Slice 7.2):
// True when P1 is connected to, hosting, or joining an external (non-loopback) multiplayer session.
// P1's own splitscreen loopback host session is only valid while 1+ guests are active/spawning
// (active_guests > 0) and loopback_host_active is true and !mp_lobby_joining.
inline bool is_online_multiplayer_blocking_splitscreen(
    bool mp_active,
    bool mp_lobby_joining,
    bool loopback_host_active,
    std::uint32_t active_guests,
    bool is_guest = false) noexcept
{
    if (is_guest) return true;
    if (mp_lobby_joining) return true;
    if (!mp_active) return false;
    if (loopback_host_active && active_guests > 0) return false;
    return true;
}

// Multiplayer UI lock state (Decisions 22, 89 - Slice 7.3):
struct MultiplayerUiLockState {
    bool tabs_browsable{true};
    bool actions_disabled{false};
    std::string_view disabled_reason{};
};

inline MultiplayerUiLockState compute_multiplayer_ui_lock_state(
    std::uint32_t active_guests,
    bool is_guest = false) noexcept
{
    const bool locked = (active_guests > 0) || is_guest;
    return {
        true,
        locked,
        locked ? kMultiplayerDisabledBySplitscreenTooltip : std::string_view{}
    };
}

// Presence suppression & incoming invite guard (Decisions 22, 89 - Slice 7.4):
inline bool should_suppress_online_presence(std::uint32_t active_guests, bool is_guest = false) noexcept {
    return (active_guests > 0) || is_guest;
}

inline bool should_allow_incoming_online_invite(std::uint32_t active_guests, bool is_guest = false) noexcept {
    return (active_guests == 0) && !is_guest;
}

// Loopback teardown check on guest dropout (Decision 89 - Slice 7.5):
inline bool should_teardown_loopback_session_on_dropout(
    std::uint32_t previous_active_guests,
    std::uint32_t current_active_guests,
    bool any_guest_spawning,
    bool loopback_host_active,
    bool is_guest = false) noexcept
{
    if (is_guest) return false;
    if (current_active_guests > 0 || any_guest_spawning) return false;
    return previous_active_guests > 0 || loopback_host_active;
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
    std::uint32_t target_guest_slot() const noexcept { return target_guest_slot_; }
    void set_target_guest_slot(std::uint32_t slot) noexcept { target_guest_slot_ = slot; }
    std::uint64_t arm_time_ms() const noexcept { return arm_time_ms_; }
    bool is_armed() const noexcept { return state_ == JoinPromptState::armed; }
    bool is_spawning() const noexcept { return state_ == JoinPromptState::spawning; }

    void reset() noexcept {
        state_ = JoinPromptState::idle;
        armed_slot_ = 0;
        target_guest_slot_ = 1;
        arm_time_ms_ = 0;
        for (auto& down : slot_start_down_) {
            down = false;
        }
    }

    // Returns to idle immediately after dispatching a guest spawn so another unassigned
    // controller can press START while the previous guest is still launching, while
    // preserving slot_start_down_ so a held START button does not re-arm on the next tick.
    void complete_spawn_dispatch() noexcept {
        state_ = JoinPromptState::idle;
        armed_slot_ = 0;
        target_guest_slot_ = 1;
        arm_time_ms_ = 0;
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
    // target_guest_slot: 1 for Player 2, 2 for Player 3, 3 for Player 4
    JoinPromptEvent update_slot(
        std::uint32_t slot,
        bool connected,
        std::uint16_t wButtons,
        std::uint64_t now_ms,
        bool guard_passed,
        std::uint32_t target_guest_slot = 1) noexcept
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
                    if (!guard_passed) {
                        reset();
                        return JoinPromptEvent::blocked_by_guard;
                    }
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
            target_guest_slot_ = (target_guest_slot >= 1 && target_guest_slot <= 3) ? target_guest_slot : 1;
            arm_time_ms_ = now_ms;
            return JoinPromptEvent::prompt_arm;
        }

        return JoinPromptEvent::none;
    }

private:
    JoinPromptState state_{JoinPromptState::idle};
    std::uint32_t armed_slot_{0};
    std::uint32_t target_guest_slot_{1};
    std::uint64_t arm_time_ms_{0};
    std::array<bool, 4> slot_start_down_{false, false, false, false};
};

// Determines whether the Host should poll unassigned controllers for START-to-join.
// Intentionally independent of whether another guest is currently launching so P3/P4
// can arm and join while an earlier guest is still booting.
inline bool should_poll_start_to_join(
    bool enabled,
    bool ready,
    std::size_t active_guests,
    bool any_active_disconnected) noexcept
{
    return enabled && ready && !any_active_disconnected && (active_guests < 3u);
}

// Redirects a singleplayer profile container path (\skate.™ or \skate.T) to \splitscreen.T
// when splitscreen profile redirection is active on the Host, unless explicitly bypassed
// (e.g. when ReSkate itself reads the true singleplayer container via std::ifstream / ucrtbase).
inline std::wstring redirect_splitscreen_profile_path(
    std::wstring_view path,
    bool redirect_active,
    bool is_guest,
    bool bypass_active)
{
    if (path.empty() || is_guest || !redirect_active || bypass_active) {
        return {};
    }
    constexpr std::wstring_view kSkateTm = L"\\skate.\u2122";
    constexpr std::wstring_view kSkateT = L"\\skate.T";
    std::size_t pos = path.find(kSkateTm);
    std::size_t len = kSkateTm.size();
    if (pos == std::wstring_view::npos) {
        pos = path.find(kSkateT);
        len = kSkateT.size();
    }
    if (pos == std::wstring_view::npos) {
        return {};
    }
    std::wstring result(path);
    result.replace(pos, len, L"\\splitscreen.T");
    return result;
}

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

inline const char* get_player_badge_color_hex(bool is_guest, std::uint32_t slot = 1) noexcept {
    // Decisions 51, 58, 79: Player 1 = Cyan (#00d2ff), Player 2 = Orange (#ff9900), Player 3 = Lime Green (#00ff66), Player 4 = Magenta (#ff00aa)
    if (!is_guest || slot == 0) return "#00d2ff";
    switch (slot) {
        case 1: return "#ff9900";
        case 2: return "#00ff66";
        case 3: return "#ff00aa";
        default: return "#ff9900";
    }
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
    std::size_t pos = 0;
    while (pos < fps_str.size() && (fps_str[pos] < '0' || fps_str[pos] > '9')) {
        ++pos;
    }
    if (pos >= fps_str.size()) return 60.0f;
    std::size_t end = pos;
    while (end < fps_str.size() && fps_str[end] >= '0' && fps_str[end] <= '9') {
        ++end;
    }
    std::uint32_t parsed = 0u;
    const auto res = std::from_chars(fps_str.data() + pos, fps_str.data() + end, parsed);
    if (res.ec != std::errc{} || res.ptr == fps_str.data() + pos) {
        return 60.0f;
    }
    return static_cast<float>(std::clamp(parsed, 30u, 240u));
}

// Frostbite state 24 (ShuttingDown) and 25 (Shutdown) are entered exclusively on native
// Quit / Pause -> Drop Out (normal level loads transition 13 -> 14). Guests sometimes stall
// in state 24 waiting on frontend teardown, so they must immediately trigger dropout cleanup.
[[nodiscard]] constexpr bool should_guest_exit_on_level_transition(
    bool is_guest,
    unsigned next_state) noexcept
{
    return is_guest && (next_state == 24u || next_state == 25u);
}

// Two Frostbite instances each start a job worker per core and the workers spin, so on a shared
// Frostbite job workers require sufficient parallel hardware threads to maintain 60 ticks/s.
// On systems with fewer than 16 logical threads (e.g. 6-core Ryzen or 8-core CPUs), hard partitioning
// affinity restricts each instance to 3 or 4 cores, choking Frostbite's worker thread pool and
// causing game simulation tick drops (slow motion). On such systems, both instances share the full
// CPU topology dynamically with Elevated Process Priority and disabled Power Throttling.
// On 16+ logical processor systems (8 cores / 16 threads or more), disjoint halves are assigned.
inline std::uintptr_t half_affinity_mask(std::uintptr_t system_mask, bool upper_half) noexcept {
    std::vector<unsigned> bits;
    for (unsigned i = 0; i < sizeof(std::uintptr_t) * 8; ++i)
        if (system_mask & (std::uintptr_t{1} << i)) bits.push_back(i);
    if (bits.size() < 16) return 0;
    const std::size_t split = bits.size() / 2;
    std::uintptr_t mask = 0;
    for (std::size_t i = upper_half ? split : 0; i < (upper_half ? bits.size() : split); ++i)
        mask |= std::uintptr_t{1} << bits[i];
    return mask;
}

enum class RemoteWaitStatus : std::uint8_t {
    completed = 0,
    timed_out = 1,
    process_exited = 2,
    wait_failed = 3
};

inline constexpr std::uint32_t kGuestLoaderWaitMs = 60000u;
inline constexpr std::uint32_t kGuestInitWaitMs = 120000u;
inline constexpr std::uint32_t kGuestWaitPollMs = 250u;

struct RemoteInitEvaluation {
    bool ok{false};
    const char* failure_reason{""};
};

inline RemoteInitEvaluation evaluate_remote_init_result(
    RemoteWaitStatus status,
    std::uint32_t thread_exit_code) noexcept
{
    switch (status) {
    case RemoteWaitStatus::completed:
        if (thread_exit_code != 0u) {
            return {true, ""};
        }
        return {false, "DingoSDKDebugInitialize returned FALSE"};
    case RemoteWaitStatus::timed_out:
        return {false, "DingoSDKDebugInitialize timed out"};
    case RemoteWaitStatus::process_exited:
        return {false, "Guest process exited during DingoSDKDebugInitialize"};
    case RemoteWaitStatus::wait_failed:
    default:
        return {false, "Waiting on DingoSDKDebugInitialize failed"};
    }
}

inline std::string_view select_singleplayer_options_source(
    std::string_view live_profile_options,
    std::string_view disk_profile_options) noexcept
{
    if (!live_profile_options.empty()) {
        return live_profile_options;
    }
    return disk_profile_options;
}

inline std::string strip_splitscreen_only_options(std::string_view options_str) {
    std::string out;
    std::size_t at = 0;
    while (at <= options_str.size()) {
        const std::size_t sep = options_str.find('|', at);
        const std::size_t end = (sep == std::string_view::npos) ? options_str.size() : sep;
        const std::string_view part = options_str.substr(at, end - at);
        at = end + 1;
        if (part.empty()) continue;
        const std::size_t semi = part.find(';');
        const std::string_view name = (semi == std::string_view::npos) ? part : part.substr(0, semi);
        if (name == "SplitscreenTargetFPS" || name.starts_with("SplitscreenHDR_")) {
            continue;
        }
        if (!out.empty()) out.push_back('|');
        out.append(part);
    }
    return out;
}

[[nodiscard]] constexpr bool should_apply_guest_stock_mesh_pool(
    bool has_explicit_mesh_override,
    bool is_custom_map) noexcept
{
    return !has_explicit_mesh_override && !is_custom_map;
}

[[nodiscard]] constexpr bool is_virtual_loopback_guest_id(std::uint64_t steam_id) noexcept {
    return steam_id >= 0x0110000100000001ull && steam_id <= 0x011000010000000full;
}

[[nodiscard]] constexpr bool should_reapply_display_for_swapchain_drift(
    bool splitscreen_active,
    bool ready,
    std::uint32_t target_w,
    std::uint32_t target_h,
    std::uint32_t swapchain_w,
    std::uint32_t swapchain_h,
    std::uint64_t now_ms,
    std::uint64_t last_attempt_ms,
    std::uint64_t cooldown_ms = 2000u,
    std::uint64_t ready_since_ms = 0u,
    std::uint64_t settle_ms = 4000u) noexcept
{
    if (!splitscreen_active || !ready) return false;
    if (ready_since_ms != 0u && now_ms < ready_since_ms + settle_ms) return false;
    if (target_w == 0u || target_h == 0u) return false;
    if (swapchain_w == 0u || swapchain_h == 0u) return false;
    if (swapchain_w == target_w && swapchain_h == target_h) return false;
    if (last_attempt_ms != 0u && now_ms < last_attempt_ms + cooldown_ms) return false;
    return true;
}

// Prevents P1 from triggering a redundant full native reload when selecting the map already
// loaded during an active splitscreen session (which otherwise loops/stalls travel state).
[[nodiscard]] inline bool should_skip_redundant_splitscreen_map_load(
    bool splitscreen_active,
    bool current_ready,
    std::string_view current_level,
    std::string_view current_lm_level,
    std::string_view req_level,
    std::string_view req_lm_level) noexcept
{
    if (!splitscreen_active || !current_ready) return false;
    auto eq_ci = [](std::string_view a, std::string_view b) noexcept {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            const char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
            const char cb = (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
            if (ca != cb) return false;
        }
        return true;
    };
    return !current_level.empty() && eq_ci(current_level, req_level) && eq_ci(current_lm_level, req_lm_level);
}

// Selects the next single player slot (0=Host P1, 1=P2, 2=P3, 3=P4) that should load during
// a splitscreen map switch, or -1 once the host and all connected splitscreen guests are ready.
[[nodiscard]] constexpr std::int32_t next_sequential_map_switch_slot(
    bool host_world_ready,
    const std::array<bool, 4>& slot_present,
    const std::array<bool, 4>& slot_world_ready) noexcept
{
    if (!host_world_ready) return 0;
    for (std::int32_t slot = 1; slot < 4; ++slot) {
        if (slot_present[static_cast<std::size_t>(slot)] &&
            !slot_world_ready[static_cast<std::size_t>(slot)]) {
            return slot;
        }
    }
    return -1;
}

// Serializes splitscreen guest map switches strictly one player at a time (P1 -> P2 -> P3 -> P4)
// using the host-published active slot in SplitscreenIPCState, so no two Skate.exe instances
// ever unload a live world and enter Frostbite's Starting server [5] concurrently.
[[nodiscard]] constexpr bool should_defer_guest_map_switch(
    bool is_guest,
    bool travelling,
    bool map_load_submitted,
    std::uint32_t guest_slot,
    bool ipc_map_switch_active,
    std::int32_t ipc_active_slot,
    std::uint64_t ipc_world,
    std::uint64_t session_world,
    bool host_world_ready,
    std::uint64_t now_us,
    std::uint64_t travel_started_us) noexcept
{
    if (!is_guest || !travelling || map_load_submitted) return false;
    if (ipc_map_switch_active && ipc_world == session_world) {
        if (ipc_active_slot < 0) return false;
        return static_cast<std::uint32_t>(ipc_active_slot) != guest_slot;
    }
    if (!host_world_ready) {
        const std::uint64_t since_travel = (travel_started_us && now_us >= travel_started_us)
            ? (now_us - travel_started_us) : 0ull;
        return since_travel < 45000000ull;
    }
    return false;
}

// Evaluates whether splitscreen's stuck-loading-screen safety net should inspect RimeLoadScreen
// once the local skater entity has been continuously live for `settle_ms` (default 15s, giving
// WorldPartitionLoadStateProvider and TransitionManager ample time to transition in naturally first).
[[nodiscard]] constexpr bool should_check_stuck_loading_screen(
    bool splitscreen_active,
    bool world_live,
    std::uint64_t now_ms,
    std::uint64_t skater_live_since_ms,
    std::uint64_t last_check_ms,
    std::uint64_t settle_ms = 15000u,
    std::uint64_t retry_interval_ms = 2000u) noexcept
{
    if (!splitscreen_active || !world_live || skater_live_since_ms == 0) return false;
    if (now_ms < skater_live_since_ms || (now_ms - skater_live_since_ms) < settle_ms) return false;
    if (last_check_ms != 0 && now_ms >= last_check_ms && (now_ms - last_check_ms) < retry_interval_ms) return false;
    return true;
}

inline constexpr std::uint64_t kCustomMapWorldPartitionMinSettleMs = 3500u;
inline constexpr std::uint64_t kCustomMapWorldPartitionMaxSettleMs = 7000u;
inline constexpr std::uint64_t kRetailMapWorldPartitionMinSettleMs = 8000u;
inline constexpr std::uint64_t kRetailMapWorldPartitionMaxSettleMs = 12000u;

// Determines when WorldPartitionLoadStateProvider::getState() should report FullyLoaded (3) in
// splitscreen when its native state stays 0 after Level active [13]. WorldPartitionEntity::update
// requires 100% of a quadrant's streamable render textures/meshes to fit in the streaming pools
// before advancing the quadrant to state 3; under 3P/4P per-instance pool caps on dense custom-map
// root quadrants, the streamable count never reaches 100%, stalling TeleportManager for 30s and
// holding TransitionManager ("transitionManagerIsWorldCurrentlyLoading", timeout = 0.0f) forever.
[[nodiscard]] constexpr bool should_unblock_world_partition_load_state(
    std::uint32_t native_state,
    bool splitscreen_active,
    bool level_content_active,
    bool is_custom_map,
    bool any_subworld_loading,
    std::uint64_t now_ms,
    std::uint64_t level_active_since_ms) noexcept
{
    if (native_state >= 3u) return false;
    if (!splitscreen_active || !level_content_active || level_active_since_ms == 0u) return false;
    if (now_ms < level_active_since_ms) return false;
    const std::uint64_t elapsed_ms = now_ms - level_active_since_ms;
    const std::uint64_t min_ms = is_custom_map
        ? kCustomMapWorldPartitionMinSettleMs
        : kRetailMapWorldPartitionMinSettleMs;
    const std::uint64_t max_ms = is_custom_map
        ? kCustomMapWorldPartitionMaxSettleMs
        : kRetailMapWorldPartitionMaxSettleMs;
    if (elapsed_ms < min_ms) return false;
    if (any_subworld_loading && elapsed_ms < max_ms) return false;
    return true;
}

// Prevents unilaterally hiding RimeLoadScreen while TransitionManager is still transitioned out
// (3 = TransitionedOut) or waiting for world quality (4 = WaitingForWorldQuality), which would
// otherwise uncover TransitionManager's black "skate. EARLY ACCESS" curtain underneath.
[[nodiscard]] constexpr bool can_dismiss_loading_screen_for_transition_state(
    bool transition_manager_present,
    std::uint32_t transition_manager_state) noexcept
{
    if (!transition_manager_present) return true;
    return transition_manager_state <= 2u;
}

namespace detail {
    using dingosdk::splitscreen::half_affinity_mask;
    using dingosdk::splitscreen::RemoteWaitStatus;
    using dingosdk::splitscreen::kGuestLoaderWaitMs;
    using dingosdk::splitscreen::kGuestInitWaitMs;
    using dingosdk::splitscreen::kGuestWaitPollMs;
    using dingosdk::splitscreen::RemoteInitEvaluation;
    using dingosdk::splitscreen::evaluate_remote_init_result;
    using dingosdk::splitscreen::select_singleplayer_options_source;
    using dingosdk::splitscreen::strip_splitscreen_only_options;
    using dingosdk::splitscreen::should_apply_guest_stock_mesh_pool;
    using dingosdk::splitscreen::is_virtual_loopback_guest_id;
    using dingosdk::splitscreen::should_reapply_display_for_swapchain_drift;
    using dingosdk::splitscreen::should_skip_redundant_splitscreen_map_load;
    using dingosdk::splitscreen::next_sequential_map_switch_slot;
    using dingosdk::splitscreen::should_defer_guest_map_switch;
    using dingosdk::splitscreen::should_check_stuck_loading_screen;
    using dingosdk::splitscreen::kCustomMapWorldPartitionMinSettleMs;
    using dingosdk::splitscreen::kCustomMapWorldPartitionMaxSettleMs;
    using dingosdk::splitscreen::kRetailMapWorldPartitionMinSettleMs;
    using dingosdk::splitscreen::kRetailMapWorldPartitionMaxSettleMs;
    using dingosdk::splitscreen::should_unblock_world_partition_load_state;
    using dingosdk::splitscreen::can_dismiss_loading_screen_for_transition_state;
}

} // namespace dingosdk::splitscreen
