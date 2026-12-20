#pragma once
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <cwctype>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dingosdk::splitscreen {

enum class Layout : std::uint8_t {
    horizontal,    // Top / Bottom split for 2 players
    vertical,      // Left / Right split for 2 players
    multi_monitor  // Spans multiple distinct physical displays
};

enum class AudioMode : std::uint8_t {
    full_both,    // All instances output full stereo audio
    spatial_pan,  // Separated Left/Right panning per player
    mute_guest    // Host only (guest instance audio muted)
};

inline constexpr std::size_t kMaxMonitors = 4;
inline constexpr std::uint32_t kUnassignedPad = 0xFFu;
inline constexpr std::uint32_t kIpcMagic = 0x53504C54u; // 'SPLT'
inline constexpr std::uint32_t kIpcVersion = 2u;

[[nodiscard]] inline std::string_view audio_mode_name(AudioMode mode) noexcept {
    switch (mode) {
        case AudioMode::full_both:   return "full_both";
        case AudioMode::spatial_pan: return "spatial_pan";
        case AudioMode::mute_guest:  return "mute_guest";
    }
    return "full_both";
}

[[nodiscard]] inline std::optional<AudioMode> parse_audio_mode_strict(std::string_view text) noexcept {
    if (text == "full_both") return AudioMode::full_both;
    if (text == "spatial_pan") return AudioMode::spatial_pan;
    if (text == "mute_guest") return AudioMode::mute_guest;
    return std::nullopt;
}

[[nodiscard]] inline AudioMode parse_audio_mode(std::string_view text) noexcept {
    if (text == "spatial_pan" || text == "pan" || text == "spatial" || text == "separated") return AudioMode::spatial_pan;
    if (text == "mute_guest" || text == "p1_only" || text == "mute") return AudioMode::mute_guest;
    return AudioMode::full_both;
}

[[nodiscard]] inline std::string_view canonical_audio_mode(AudioMode mode) noexcept {
    return audio_mode_name(mode);
}

[[nodiscard]] inline std::string_view canonical_audio_mode(std::string_view text) noexcept {
    return audio_mode_name(parse_audio_mode(text));
}

[[nodiscard]] inline std::string_view layout_name(Layout l) noexcept {
    switch (l) {
        case Layout::horizontal:    return "horizontal";
        case Layout::vertical:      return "vertical";
        case Layout::multi_monitor: return "multi_monitor";
    }
    return "horizontal";
}

[[nodiscard]] inline std::optional<Layout> parse_layout_strict(std::string_view text) noexcept {
    if (text == "horizontal") return Layout::horizontal;
    if (text == "vertical") return Layout::vertical;
    if (text == "multi_monitor") return Layout::multi_monitor;
    return std::nullopt;
}

[[nodiscard]] inline Layout parse_layout(std::string_view text) noexcept {
    if (text == "vertical" || text == "vert" || text == "v") return Layout::vertical;
    if (text == "multi_monitor" || text == "multi" || text == "dual" || text == "dual_monitor") return Layout::multi_monitor;
    return Layout::horizontal;
}

[[nodiscard]] inline std::string_view canonical_layout(Layout l) noexcept {
    return layout_name(l);
}

[[nodiscard]] inline std::string_view canonical_layout(std::string_view text) noexcept {
    return layout_name(parse_layout(text));
}

// Strict allowlist for graphics preset names passed across process boundaries.
[[nodiscard]] inline bool is_valid_graphics_preset(std::string_view text) noexcept {
    return text == "Low" || text == "Medium" || text == "High" || text == "Ultra" || text == "Custom";
}

[[nodiscard]] inline std::string_view canonical_graphics_preset(std::string_view text) noexcept {
    if (is_valid_graphics_preset(text)) return text;
    return "Low";
}

struct ChannelVolumes {
    float left{1.0f};
    float right{1.0f};

    bool operator==(const ChannelVolumes& other) const noexcept {
        return std::fabs(left - other.left) < 0.001f && std::fabs(right - other.right) < 0.001f;
    }
};

inline ChannelVolumes compute_channel_volumes(
    AudioMode mode,
    std::uint32_t slot,
    const std::array<bool, 4>& active_slots,
    Layout layout = Layout::horizontal,
    bool inverted = false) noexcept
{
    (void)layout;
    std::uint32_t active_count = 0;
    for (bool active : active_slots) {
        if (active) ++active_count;
    }

    if (mode == AudioMode::full_both || active_count <= 1) {
        return {1.0f, 1.0f};
    }

    if (mode == AudioMode::mute_guest) {
        return (slot > 0) ? ChannelVolumes{0.0f, 0.0f} : ChannelVolumes{1.0f, 1.0f};
    }

    ChannelVolumes vols{1.0f, 1.0f};
    if (active_count == 3) {
        if (slot == 0) {
            vols = {1.0f, 1.0f};
        } else {
            std::uint32_t guest_ordinal = 0;
            for (std::uint32_t s = 1; s < slot && s < 4; ++s) {
                if (active_slots[s]) ++guest_ordinal;
            }
            vols = (guest_ordinal == 0) ? ChannelVolumes{1.0f, 0.0f} : ChannelVolumes{0.0f, 1.0f};
        }
    } else if (active_count >= 4) {
        vols = (slot == 0 || slot == 2) ? ChannelVolumes{1.0f, 0.0f} : ChannelVolumes{0.0f, 1.0f};
    } else {
        vols = (slot == 0) ? ChannelVolumes{1.0f, 0.0f} : ChannelVolumes{0.0f, 1.0f};
    }

    if (inverted) {
        std::swap(vols.left, vols.right);
    }
    return vols;
}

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

inline std::vector<ViewportRect> compute_viewports(
    std::uint32_t player_count,
    std::uint32_t total_w,
    std::uint32_t total_h,
    Layout lay) noexcept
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
        } else {
            const std::uint32_t half_w = total_w / 2;
            rects.push_back({0, 0, half_w, total_h});
            rects.push_back({half_w, 0, total_w - half_w, total_h});
        }
        return rects;
    }

    const std::uint32_t half_w = total_w / 2;
    const std::uint32_t half_h = total_h / 2;
    const std::uint32_t rem_w = total_w - half_w;
    const std::uint32_t rem_h = total_h - half_h;

    if (player_count == 3) {
        rects.push_back({0, 0, total_w, half_h});
        rects.push_back({0, half_h, half_w, rem_h});
        rects.push_back({half_w, half_h, rem_w, rem_h});
        return rects;
    }

    rects.push_back({0, 0, half_w, half_h});
    rects.push_back({half_w, 0, rem_w, half_h});
    rects.push_back({0, half_h, half_w, rem_h});
    rects.push_back({half_w, half_h, rem_w, rem_h});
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

struct AssignedPlayerViewport {
    std::uint32_t slot{0};
    std::size_t monitor_idx{0};
    std::size_t ordinal_on_monitor{0};
    std::size_t total_on_monitor{0};
    ViewportRect local_rect{};
    ScreenRect global_rect{};

    bool operator==(const AssignedPlayerViewport& other) const noexcept = default;
};

inline std::vector<AssignedPlayerViewport> compute_assigned_viewports(
    const std::vector<ScreenRect>& monitors,
    const std::array<bool, 4>& active_slots,
    const std::array<std::uint32_t, 4>& player_monitors,
    Layout layout,
    const std::array<Layout, 4>& monitor_layouts = {Layout::horizontal, Layout::horizontal, Layout::horizontal, Layout::horizontal}) noexcept
{
    std::vector<AssignedPlayerViewport> result;
    const std::vector<ScreenRect> effective_monitors = monitors.empty()
        ? std::vector<ScreenRect>{{0, 0, 1920, 1080}}
        : monitors;
    const std::size_t mon_count = effective_monitors.size();

    std::vector<std::vector<std::uint32_t>> players_per_monitor(mon_count);
    for (std::uint32_t slot = 0; slot < 4; ++slot) {
        if (!active_slots[slot]) continue;
        const std::size_t target_m = (layout == Layout::multi_monitor && mon_count >= 2)
            ? std::min<std::size_t>(player_monitors[slot], mon_count - 1)
            : std::min<std::size_t>(player_monitors[0], mon_count - 1);
        players_per_monitor[target_m].push_back(slot);
    }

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
            m_layout);

        for (std::size_t ord = 0; ord < players_on_m.size() && ord < vps.size(); ++ord) {
            const auto& vp = vps[ord];
            AssignedPlayerViewport avp{};
            avp.slot = players_on_m[ord];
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
    const Layout monitor_layouts[4] = nullptr) noexcept
{
    std::vector<ScreenRect> monitors;
    monitors.reserve(win32_monitors.size());
    for (const auto& r : win32_monitors) {
        monitors.push_back(from_win32_rect(r));
    }
    const std::array<bool, 4> slots_arr{active_slots[0], active_slots[1], active_slots[2], active_slots[3]};
    const std::array<std::uint32_t, 4> mons_arr{player_monitors[0], player_monitors[1], player_monitors[2], player_monitors[3]};
    const std::array<Layout, 4> lay_arr{
        monitor_layouts ? monitor_layouts[0] : Layout::horizontal,
        monitor_layouts ? monitor_layouts[1] : Layout::horizontal,
        monitor_layouts ? monitor_layouts[2] : Layout::horizontal,
        monitor_layouts ? monitor_layouts[3] : Layout::horizontal
    };
    return compute_assigned_viewports(monitors, slots_arr, mons_arr, layout, lay_arr);
}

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

// Filters ghost/mirrored controller states reporting the exact same active sample as an earlier slot.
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
    std::uint32_t player_slot{0};
    std::uint32_t pad_slot{kUnassignedPad};
    std::uint32_t other_player_slot{0};
    std::uint32_t other_pad_slot{kUnassignedPad};
};

class ControllerAssignmentManager {
public:
    ControllerAssignmentManager() noexcept = default;

    const std::array<std::uint32_t, 4>& player_pads() const noexcept { return player_pads_; }
    const std::array<bool, 4>& player_connected() const noexcept { return player_connected_; }

    std::uint32_t get_player_pad(std::uint32_t player_slot) const noexcept {
        return (player_slot < 4) ? player_pads_[player_slot] : kUnassignedPad;
    }

    bool is_player_connected(std::uint32_t player_slot) const noexcept {
        return (player_slot < 4) && player_connected_[player_slot];
    }

    bool all_active_players_connected(const std::array<bool, 4>& active_players) const noexcept {
        for (std::size_t p = 0; p < 4; ++p) {
            if (active_players[p] && !player_connected_[p]) return false;
        }
        return true;
    }

    bool is_pad_assigned_to_active_player(const std::array<bool, 4>& active_players, std::uint32_t pad) const noexcept {
        if (pad >= 4) return false;
        for (std::size_t p = 0; p < 4; ++p) {
            if (active_players[p] && player_connected_[p] && player_pads_[p] == pad) return true;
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
                    out_transitions->push_back({ControllerTransition::Type::disconnected, p, pad, 0, kUnassignedPad});
                }
            }
        }

        for (std::uint32_t pad = 0; pad < 4; ++pad) {
            if (!physical_connected[pad] || pad_claimed[pad]) continue;
            for (std::uint32_t p = 0; p < 4; ++p) {
                if (active_players[p] && !player_connected_[p]) {
                    player_pads_[p] = pad;
                    player_connected_[p] = true;
                    pad_claimed[pad] = true;
                    if (out_transitions) {
                        out_transitions->push_back({ControllerTransition::Type::reconnected, p, pad, 0, kUnassignedPad});
                    }
                    break;
                }
            }
        }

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
            if (active_players[p] && player_pads_[p] < 4) used_pads[player_pads_[p]] = true;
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

inline std::uint64_t current_time_ms() noexcept {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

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
        if (target < monitor_count) return std::min<std::size_t>(target, max_idx);
        return (safe_slot > 0u) ? std::min<std::size_t>(safe_slot, max_idx) : 0u;
    }
    const std::size_t p1_mon = player_monitors[0];
    return (p1_mon < monitor_count) ? std::min<std::size_t>(p1_mon, max_idx) : 0;
}

// Inter-process state shared between Host and Guests via Local\ReSkateSplitscreenIPC.
// Loopback port and 128-bit session token travel here, never on command lines or env vars.
struct SplitscreenIPCState {
    std::uint32_t magic{kIpcMagic};
    std::uint32_t version{kIpcVersion};
    std::uint32_t sequence{0};
    Layout layout{Layout::horizontal};
    AudioMode audio_mode{AudioMode::full_both};
    bool audio_inverted{false};
    float master_volume{1.0f};
    bool verbose_logging{false};

    // Authenticated local loopback session sync (127.0.0.1 ephemeral port + 128-bit token)
    std::uint64_t host_steam_id{0};
    std::uint64_t host_secret{0};
    std::uint16_t host_loopback_port{0};
    std::uint8_t host_loopback_token[16]{};
    bool host_session_active{false};

    // Multi-instance player & monitor layout
    std::uint32_t player_count{1};
    std::uint32_t host_monitor_index{0};
    std::uint32_t player_monitors[4]{0, 0, 0, 0};
    bool active_slots[4]{true, false, false, false};
    Layout monitor_layouts[kMaxMonitors]{Layout::horizontal, Layout::horizontal, Layout::horizontal, Layout::horizontal};

    // Host-authoritative controller state & XInput synchronization
    bool xinput_authoritative{false};
    std::uint32_t player_pads[4]{0, 1, 2, 3};
    bool player_pad_connected[4]{false, false, false, false};
    bool physical_pad_connected[4]{false, false, false, false};
    RawGamepadSample physical_pad_states[4]{};

    // Environmental music grab sync
    std::uint32_t grab_playlist_id{0};
    std::uint32_t grab_sequence{0};

    // Guest dropout signal
    std::uint8_t peer_dropout_requested[4]{0, 0, 0, 0};
    std::uint32_t peer_in_world[4]{0, 0, 0, 0};
};

struct LateralOffset {
    float x{0.0f};
    float z{0.0f};
};

// Computes per-guest drop-in placement offset relative to P1's heading in degrees:
// slot 1 (P2): left (+lateral), slot 2 (P3): right (-lateral), slot 3 (P4): behind (-forward).
[[nodiscard]] inline LateralOffset compute_slot_spawn_offset(float heading_deg, std::uint32_t slot, float distance = 2.0f) noexcept {
    const float rad = heading_deg * (3.14159265358979323846f / 180.0f);
    if (slot == 1) return {distance * std::cos(rad), -distance * std::sin(rad)};
    if (slot == 2) return {-distance * std::cos(rad), distance * std::sin(rad)};
    return {-distance * std::sin(rad), -distance * std::cos(rad)};
}

[[nodiscard]] inline bool is_guest_slot_ready_for_initial_teleport(
    bool has_process,
    bool already_teleported,
    bool peer_in_world,
    bool slot_connected_in_roster) noexcept
{
    return has_process && !already_teleported && peer_in_world && slot_connected_in_roster;
}

inline constexpr std::string_view kOnlineBlocksSplitscreenToast =
    "Cannot start splitscreen while connected online. Disconnect to start couch co-op.";

[[nodiscard]] inline bool is_online_multiplayer_blocking_splitscreen(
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

[[nodiscard]] inline bool should_teardown_loopback_session_on_dropout(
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

enum class JoinPromptState : std::uint8_t { idle, armed, spawning };
enum class JoinPromptEvent : std::uint8_t { none, prompt_arm, confirmed, cancelled, timeout, blocked_by_guard };

class JoinPromptStateMachine {
public:
    static constexpr std::uint64_t kConfirmWindowMs = 5000;

    JoinPromptState state() const noexcept { return state_; }
    std::uint32_t armed_slot() const noexcept { return armed_slot_; }
    std::uint32_t target_guest_slot() const noexcept { return target_guest_slot_; }
    bool is_armed() const noexcept { return state_ == JoinPromptState::armed; }
    bool is_spawning() const noexcept { return state_ == JoinPromptState::spawning; }

    void reset() noexcept {
        state_ = JoinPromptState::idle;
        armed_slot_ = 0;
        target_guest_slot_ = 1;
        arm_time_ms_ = 0;
        slot_start_down_.fill(false);
    }

    void complete_spawn_dispatch() noexcept {
        state_ = JoinPromptState::idle;
        armed_slot_ = 0;
        target_guest_slot_ = 1;
        arm_time_ms_ = 0;
    }

    JoinPromptEvent check_timeout(std::uint64_t now_ms) noexcept {
        if (state_ == JoinPromptState::armed && now_ms >= arm_time_ms_ && (now_ms - arm_time_ms_) > kConfirmWindowMs) {
            reset();
            return JoinPromptEvent::timeout;
        }
        return JoinPromptEvent::none;
    }

    JoinPromptEvent update_slot(
        std::uint32_t slot,
        bool connected,
        std::uint16_t wButtons,
        std::uint64_t now_ms,
        bool guard_passed,
        std::uint32_t target_guest_slot = 1) noexcept
    {
        if (slot >= 4 || state_ == JoinPromptState::spawning) return JoinPromptEvent::none;
        constexpr std::uint16_t kStartMask = 0x0010;

        if (state_ == JoinPromptState::armed) {
            if (now_ms >= arm_time_ms_ && (now_ms - arm_time_ms_) > kConfirmWindowMs) {
                reset();
                return JoinPromptEvent::timeout;
            }
            if (slot == armed_slot_) {
                if (!connected || (wButtons & ~kStartMask) != 0) {
                    reset();
                    return JoinPromptEvent::cancelled;
                }
                const bool start_down = (wButtons & kStartMask) != 0;
                const bool prev_down = slot_start_down_[slot];
                slot_start_down_[slot] = start_down;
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

        if (!connected) {
            slot_start_down_[slot] = false;
            return JoinPromptEvent::none;
        }
        const bool start_down = (wButtons & kStartMask) != 0;
        const bool prev_down = slot_start_down_[slot];
        slot_start_down_[slot] = start_down;
        if (start_down && !prev_down) {
            if (!guard_passed) return JoinPromptEvent::blocked_by_guard;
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

inline bool should_poll_start_to_join(
    bool enabled,
    bool ready,
    std::size_t active_guests,
    bool any_active_disconnected) noexcept
{
    return enabled && ready && !any_active_disconnected && (active_guests < 3u);
}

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

struct CaseInsensitiveWStringCompare {
    bool operator()(const std::wstring& a, const std::wstring& b) const noexcept {
#ifdef _WIN32
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
#else
        return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(),
            [](wchar_t c1, wchar_t c2) { return std::towlower(c1) < std::towlower(c2); });
#endif
    }
};

inline bool parse_environment_entry(std::wstring_view entry, std::wstring& key, std::wstring& value) noexcept {
    if (entry.empty()) return false;
    if (entry[0] == L'=') {
        const auto eq = entry.find(L'=', 1);
        if (eq == std::wstring_view::npos) return false;
        auto k = std::wstring(entry.substr(0, eq));
#ifdef _WIN32
        if (_wcsicmp(k.c_str(), L"=ExitCode") == 0 || _wcsicmp(k.c_str(), L"=ExitCodeAscii") == 0) return false;
#else
        std::wstring lower_k = k;
        for (auto& ch : lower_k) ch = static_cast<wchar_t>(std::towlower(ch));
        if (lower_k == L"=exitcode" || lower_k == L"=exitcodeascii") return false;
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

inline std::map<std::wstring, std::wstring, CaseInsensitiveWStringCompare> parse_environment_block(const wchar_t* env_strings) {
    std::map<std::wstring, std::wstring, CaseInsensitiveWStringCompare> env_map;
    if (!env_strings) return env_map;
    const wchar_t* cur = env_strings;
    while (*cur) {
        std::wstring_view entry(cur);
        cur += entry.size() + 1;
        std::wstring k, v;
        if (parse_environment_entry(entry, k, v)) env_map[std::move(k)] = std::move(v);
    }
    return env_map;
}

[[nodiscard]] constexpr bool guest_blocks_cursor_mutation(bool is_guest) noexcept {
    return is_guest;
}

[[nodiscard]] constexpr bool pointer_moved_in_viewport(
    float mouse_x, float mouse_y, float display_w, float display_h, float delta_x, float delta_y) noexcept {
    if (delta_x == 0.0f && delta_y == 0.0f) return false;
    return display_w > 0.0f && display_h > 0.0f &&
           mouse_x >= 0.0f && mouse_y >= 0.0f &&
           mouse_x < display_w && mouse_y < display_h;
}

// Guest pause-menu tab lockdown for build 20260929: drops Hub, Store, Social,
// SkatePass, and ReSkate's host-only tabs while preserving Map and Player
// Customization. Fails closed when a tab label cannot be read (empty string).
inline bool is_tab_allowed_for_guest(std::string_view tab_name, bool is_plugin_tab = false) noexcept {
    if (is_plugin_tab) return true;
    if (tab_name.empty()) return false;
    std::string lower(tab_name);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.find("store") != std::string_view::npos ||
        lower.find("shop") != std::string_view::npos ||
        lower.find("social") != std::string_view::npos ||
        lower.find("hub") != std::string_view::npos ||
        lower.find("multiplayer") != std::string_view::npos ||
        lower.find("splitscreen") != std::string_view::npos ||
        lower.find("mod options") != std::string_view::npos ||
        lower.find("mod manager") != std::string_view::npos ||
        lower.find("skatepass") != std::string_view::npos ||
        lower.find("skate.pass") != std::string_view::npos) {
        return false;
    }
    return true;
}

inline bool is_settings_row_allowed_for_guest(std::string_view row_name) noexcept {
    std::string lower(row_name);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.find("skatepedia") != std::string_view::npos) return true;
    if (lower.find("drop out") != std::string_view::npos ||
        lower.find("drop_out") != std::string_view::npos ||
        lower.find("dropout") != std::string_view::npos ||
        lower.find("log out") != std::string_view::npos ||
        lower.find("log_out") != std::string_view::npos ||
        lower.find("logout") != std::string_view::npos ||
        lower.find("quit") != std::string_view::npos) {
        return true;
    }
    return false;
}

inline bool is_side_menu_keyword(std::string_view str) noexcept {
    if (str.empty() || str.size() > 128) return false;
    if (str.find('/') != std::string_view::npos || str.find('\\') != std::string_view::npos) return false;
    std::string lower(str);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    // Keep ID_SETTINGS* / ID_MENU_SETTINGS* keys so non-English locales still identify side-menu items.
    if (lower.starts_with("id_icon_") || lower.starts_with("id_prompt_")) {
        return false;
    }
    return lower.find("skatepedia") != std::string_view::npos ||
           lower.find("quit") != std::string_view::npos ||
           lower.find("drop out") != std::string_view::npos ||
           lower.find("drop_out") != std::string_view::npos ||
           lower.find("dropout") != std::string_view::npos ||
           lower.find("log out") != std::string_view::npos ||
           lower.find("log_out") != std::string_view::npos ||
           lower.find("logout") != std::string_view::npos ||
           lower.find("settings") != std::string_view::npos ||
           lower.find("experimental") != std::string_view::npos ||
           lower.find("report") != std::string_view::npos ||
           lower.find("feedback") != std::string_view::npos ||
           lower.find("credits") != std::string_view::npos ||
           lower.find("account") != std::string_view::npos ||
           lower.find("legal") != std::string_view::npos ||
           lower.find("accessibility") != std::string_view::npos ||
           lower.find("support") != std::string_view::npos;
}

inline bool is_side_menu_list(const std::vector<std::vector<std::string>>& elem_strings) noexcept {
    unsigned matching_items = 0;
    bool has_anchor_item = false;
    for (const auto& strings : elem_strings) {
        bool item_matched = false;
        for (const auto& s : strings) {
            if (is_settings_row_allowed_for_guest(s)) {
                has_anchor_item = true;
            }
            if (is_side_menu_keyword(s)) {
                item_matched = true;
            }
        }
        if (item_matched) ++matching_items;
    }
    return has_anchor_item && matching_items >= 2;
}

// In build 20260929, the unmodified 5-tab pause menu is
// [Map, ID_MENU_HUB, <icon-only customization>, ID_MENU_STORE, ID_MENU_SOCIAL].
// Identify the single icon-only customization tab only when all three stock
// anchors (Hub, Store, Social) and exactly one empty-label tab are present.
inline std::optional<unsigned> find_stock_customization_tab_index(
    const std::vector<std::string>& labels,
    const std::vector<std::string>& infos) noexcept {
    if (labels.size() != 5 || infos.size() != 5) return std::nullopt;
    bool has_hub = false, has_store = false, has_social = false;
    unsigned empty_count = 0;
    unsigned empty_idx = 0;
    for (unsigned i = 0; i < 5; ++i) {
        if (labels[i] == "ID_MENU_HUB") has_hub = true;
        else if (labels[i] == "ID_MENU_STORE") has_store = true;
        else if (labels[i] == "ID_MENU_SOCIAL") has_social = true;
        else if (labels[i].empty() && infos[i].empty()) {
            ++empty_count;
            empty_idx = i;
        }
    }
    if (has_hub && has_store && has_social && empty_count == 1) {
        return empty_idx;
    }
    return std::nullopt;
}

// Allowlist semantics inside a confirmed side-menu list: keep only rows that match an allowed entry.
inline bool is_guest_side_menu_row_blocked(const std::vector<std::string>& strings) noexcept {
    for (const auto& s : strings) {
        if (is_settings_row_allowed_for_guest(s)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] constexpr bool should_guest_exit_on_level_transition(bool is_guest, unsigned next_state) noexcept {
    return is_guest && (next_state == 24u || next_state == 25u);
}

inline std::uintptr_t half_affinity_mask(std::uintptr_t system_mask, bool upper_half) noexcept {
    std::vector<unsigned> bits;
    for (unsigned i = 0; i < sizeof(std::uintptr_t) * 8; ++i) {
        if (system_mask & (std::uintptr_t{1} << i)) bits.push_back(i);
    }
    if (bits.size() < 16) return 0;
    const std::size_t split = bits.size() / 2;
    std::uintptr_t mask = 0;
    for (std::size_t i = upper_half ? split : 0; i < (upper_half ? bits.size() : split); ++i) {
        mask |= std::uintptr_t{1} << bits[i];
    }
    return mask;
}

enum class RemoteWaitStatus : std::uint8_t { completed = 0, timed_out = 1, process_exited = 2, wait_failed = 3 };
inline constexpr std::uint32_t kGuestLoaderWaitMs = 60000u;
inline constexpr std::uint32_t kGuestInitWaitMs = 120000u;
inline constexpr std::uint32_t kGuestWaitPollMs = 250u;

struct RemoteInitEvaluation {
    bool ok{false};
    const char* failure_reason{""};
};

inline RemoteInitEvaluation evaluate_remote_init_result(RemoteWaitStatus status, std::uint32_t thread_exit_code) noexcept {
    switch (status) {
    case RemoteWaitStatus::completed:
        return (thread_exit_code != 0u)
            ? RemoteInitEvaluation{true, ""}
            : RemoteInitEvaluation{false, "DingoSDKDebugInitialize returned FALSE"};
    case RemoteWaitStatus::timed_out:
        return {false, "DingoSDKDebugInitialize timed out"};
    case RemoteWaitStatus::process_exited:
        return {false, "Guest process exited during DingoSDKDebugInitialize"};
    case RemoteWaitStatus::wait_failed:
    default:
        return {false, "Waiting on DingoSDKDebugInitialize failed"};
    }
}

[[nodiscard]] constexpr bool is_virtual_loopback_guest_id(std::uint64_t steam_id) noexcept {
    return steam_id >= 0x0110000100000001ull && steam_id <= 0x011000010000000full;
}

} // namespace dingosdk::splitscreen
