#include "loading_cover.h"
#include "overlay_internal.h"
#include "skate_menu_internal.h"
#include <algorithm>
#include <cmath>
#include <format>
#include <mutex>
#include <optional>
#include <string>

// The loading screen ReSkate draws over a black screen of the game's that stays up. Once a map is in, the game keeps the
// picture black until the models round the skater are loaded, for up to 60 s. On a full server other players' skaters are
// made meanwhile, and all of that minute went by with nothing on the screen (a player's log, 2026-12-30: the map was in
// after 4 s, 46 skaters were made in the first 10 s, and 58 to 69% of the models were loaded for the rest).
// It says which map, for how many skaters, and how much of the models is loaded, and fades out when the game's wait ends.
// It takes no input and changes nothing about the wait. On the background draw list, so the menus, the console, chat and
// notices are over it. In the look of the pause menu's connecting card (hub_page.cpp).
namespace dingosdk::overlay {
namespace {
std::mutex cover_mutex;
std::optional<LoadingCover> cover; // under the mutex
}
void set_loading_cover(std::optional<LoadingCover> value) noexcept {
    try {
        std::lock_guard lock(cover_mutex);
        cover = std::move(value);
    } catch (...) {}
}
} // namespace dingosdk::overlay

namespace dingosdk::overlay::detail {
namespace {
// Seconds it takes to come up and to go. A teleport can wait twice, before the skater is moved and before the picture comes
// back: a short gap in between only dims it. A wait hardly longer than `cover_after` (load_wait_policy.h) shows a trace of
// it instead of a flash.
constexpr float fade_time = 0.25f;
// The most one frame takes of that: the first one after a while with nothing drawn has all of that while as its time.
constexpr float fade_frame = 0.05f;
// What is drawn, kept until it is faded out, and how far the bar is. (The render thread's alone.)
std::optional<LoadingCover> shown;
bool wanted{};
float strength{}, filled{};
bool begun{};

ImU32 with_alpha(ImU32 colour, float alpha) {
    const auto a = static_cast<float>((colour >> IM_COL32_A_SHIFT) & 0xff) * std::clamp(alpha, 0.0f, 1.0f);
    return (colour & ~IM_COL32_A_MASK) | (static_cast<ImU32>(a + 0.5f) << IM_COL32_A_SHIFT);
}
}

bool loading_cover_pending() {
    std::lock_guard lock(cover_mutex);
    wanted = cover.has_value();
    if (wanted) shown = cover;
    return shown.has_value();
}

void draw_loading_cover() {
    if (!shown) return;
    const auto& io = ImGui::GetIO();
    const float step = std::min(io.DeltaTime, fade_frame) / fade_time;
    strength = std::clamp(strength + (wanted ? step : -step), 0.0f, 1.0f);
    if (strength <= 0.0f) {
        shown.reset();
        begun = false;
        return;
    }
    const auto faded = [](ImU32 colour) { return with_alpha(colour, strength); };
    auto& s = state();
    auto* bold = s.menu.bold ? s.menu.bold : ImGui::GetFont();
    auto* body = s.menu.body ? s.menu.body : ImGui::GetFont();
    auto* heading = s.menu.heading ? s.menu.heading : bold;
    const auto display = io.DisplaySize;
    if (display.x <= 0 || display.y <= 0) return;
    // (The unit the pause menu's pages are laid out in: one of the game's 3840 by 2160.)
    const float u = std::min(display.x / 3840.0f, display.y / 2160.0f);
    const float width = 1500 * u, inset = 48 * u, small_size = 28 * u, text_size = 34 * u, note_size = 26 * u, bar = 28 * u;
    const float height = inset + small_size + 30 * u + 64 * u + 30 * u + text_size + 40 * u + bar + 24 * u + note_size + inset;
    const ImVec2 min(std::floor((display.x - width) * 0.5f), std::floor((display.y - height) * 0.5f)), max(min.x + width, min.y + height);
    auto* draw = ImGui::GetBackgroundDrawList();
    draw->AddRectFilled(ImVec2(0, 0), display, faded(skate_theme::black));
    theme::tile_rect(draw, min, max, faded(theme::ink), 0x4c1, u * 2);
    const float left = min.x + inset, right = max.x - inset;
    float y = min.y + inset;

    const bool known = std::isfinite(shown->models);
    const float share = known ? std::clamp(shown->models, 0.0f, 1.0f) : 0.0f;
    draw->AddText(bold, small_size, ImVec2(left, y), faded(theme::blue), "LOADING");
    if (known) {
        const auto percent = std::format("{:.0f}%", 100.0f * share);
        const auto taken = bold->CalcTextSizeA(small_size, FLT_MAX, 0, percent.c_str()).x;
        draw->AddText(bold, small_size, ImVec2(right - taken, y), faded(theme::paper), percent.c_str());
    }
    y += small_size + 30 * u;
    // (A long name ends at the card's edge.)
    draw->PushClipRect(ImVec2(left, y), ImVec2(right, y + 80 * u), true);
    draw->AddText(heading, 64 * u, ImVec2(left, y), faded(theme::paper), shown->map.empty() ? "The map" : shown->map.c_str());
    draw->PopClipRect();
    y += 64 * u + 30 * u;
    const auto what = shown->skaters > 0
        ? std::format("Loading models for the map and {} other skater{}.", shown->skaters, shown->skaters == 1 ? "" : "s")
        : std::string("Loading the map's models.");
    draw->AddText(body, text_size, ImVec2(left, y), faded(theme::muted), what.c_str());
    y += text_size + 40 * u;

    draw->AddRectFilled(ImVec2(left, y), ImVec2(right, y + bar), faded(skate_theme::tile_light), 4 * u);
    const float span = right - left;
    if (known) {
        // The bar goes to the share in about a third of a second, down as well as up.
        filled = begun ? filled + (share - filled) * std::min(1.0f, io.DeltaTime * 8.0f) : share;
        begun = true;
        if (filled > 0.002f) draw->AddRectFilled(ImVec2(left, y), ImVec2(left + span * filled, y + bar), faded(theme::blue), 4 * u);
    } else {
        // Not a measure of anything: a block going back and forth, as while connecting.
        const float at = static_cast<float>(std::fmod(ImGui::GetTime(), 2.0)), where = (at < 1.0f ? at : 2.0f - at) * span * 0.75f;
        draw->AddRectFilled(ImVec2(left + where, y), ImVec2(left + where + span * 0.25f, y + bar), faded(theme::blue), 4 * u);
    }
    y += bar + 24 * u;
    // (The share is of the models wanted so far, so it falls when more are asked for.)
    draw->AddText(body, note_size, ImVec2(left, y), faded(theme::muted), "Note: the bar may drop as more models are found");
}
} // namespace dingosdk::overlay::detail
