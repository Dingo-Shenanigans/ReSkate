#include "skate_menu_internal.h"
#include "skate_style.h"
#include "screen_shader.h"
#include "shader_choices.h"
#include "world_shader.h"
#include <imgui.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <functional>
#include <map>
#include <numeric>
#include <optional>
#include <string>
#include <vector>

// Settings > Performance > SHADERS: the plugins' world and screen shaders on, in the order they are drawn, each with its
// cost on the GPU and its state. The player turns one off (A, or a click) and changes the order: a row dragged by the
// pointer lifts and follows it while the others slide out of its way, and takes the place it is let go nearest; or its
// arrows, or X and Y on a controller, move it one place. What they choose is kept (shader_choices.h) and is drawn at once.
namespace dingosdk::overlay::menu {
namespace {
using namespace theme;
using shader_choices::Kind;

constexpr ImU32 row_rest = IM_COL32(40, 40, 43, 255), row_lit = IM_COL32(56, 57, 61, 255), dark_ink = IM_COL32(11, 11, 11, 255);
constexpr ImU32 off_fill = IM_COL32(61, 62, 66, 255), off_ink = IM_COL32(185, 187, 192, 255);
constexpr ImU32 amber = IM_COL32(214, 160, 40, 255), red = IM_COL32(205, 64, 60, 255);

// One shader, a row (world_shader::Layer and screen_shader::Layer alike).
struct Row {
    std::string owner, name, why;
    int layer{};
    std::optional<double> cost_ms;
    enum class State { compiling, ready, refused, no_room } state{};
    bool off{};
};
template <class Layers>
std::vector<Row> rows_of(const Layers& layers) {
    std::vector<Row> out;
    for (const auto& l : layers) {
        using S = decltype(l.state);
        out.push_back({l.owner, l.name, l.why, l.layer, l.cost_ms,
                       l.state == S::ready       ? Row::State::ready
                       : l.state == S::refused ? Row::State::refused
                       : l.state == S::no_room ? Row::State::no_room
                                               : Row::State::compiling,
                       l.off});
    }
    return out;
}

// A list's drag and its rows' slide, kept from frame to frame (the world shaders', the screen's).
struct Motion {
    std::string held;                    // the row the pointer holds (empty: none)
    float grab_y{}, dy{};                // where it was pressed; how far the pointer has gone since
    bool moved{};                        // past a few pixels: a drag, not a click
    std::map<std::string, float> offset; // each row drawn this far from its place, sliding to it
    std::map<std::string, float> place;  // each row's place last frame
    double time{};
};
std::array<Motion, 2> motions;
Motion& motion_of(Kind kind) { return motions[kind == Kind::world ? 0 : 1]; }

// The player's order with `owners` (the rows shown, in their new order) first, then the plugins put in order before that
// are not on now.
void save_order(Kind kind, std::vector<std::string> owners) {
    for (const auto& id : shader_choices::get(kind).order)
        if (std::find(owners.begin(), owners.end(), id) == owners.end()) owners.push_back(id);
    shader_choices::set_order(kind, std::move(owners));
}
std::vector<std::string> owners_of(const std::vector<Row>& rows, const std::vector<int>& order) {
    std::vector<std::string> out;
    for (const int i : order) out.push_back(rows[static_cast<std::size_t>(i)].owner);
    return out;
}

// The little arrow of a move button, pointing up or down, centred in [a, b].
void arrow(ImDrawList* draw, ImVec2 a, ImVec2 b, bool up, ImU32 colour) {
    const ImVec2 c((a.x + b.x) * .5f, (a.y + b.y) * .5f);
    const float s = px(5);
    if (up) draw->AddTriangleFilled(ImVec2(c.x - s, c.y + s * .5f), ImVec2(c.x + s, c.y + s * .5f), ImVec2(c.x, c.y - s * .6f), colour);
    else draw->AddTriangleFilled(ImVec2(c.x - s, c.y - s * .5f), ImVec2(c.x + s, c.y - s * .5f), ImVec2(c.x, c.y + s * .6f), colour);
}

void shader_list(SkateMenu& menu, Kind kind, const std::vector<Row>& rows) {
    auto& m = motion_of(kind);
    const auto& io = ImGui::GetIO();
    ImGui::PushID(kind == Kind::world ? "world" : "screen");
    const int n = static_cast<int>(rows.size());
    const float height = px(58), pitch = height + px(6), width = ImGui::GetContentRegionAvail().x;
    const ImVec2 top = ImGui::GetCursorScreenPos();
    // Each row slides 30% of the way to its place a frame at 60 frames a second (as fast at any frame rate).
    const double now = ImGui::GetTime();
    const float ease = 1.0f - std::pow(0.7f, static_cast<float>(std::clamp(now - m.time, 0.0, 0.1)) * 60.0f);
    m.time = now;

    int held = -1;
    for (int i = 0; i < n; ++i)
        if (rows[static_cast<std::size_t>(i)].owner == m.held) held = i;
    if (held < 0) m.held.clear();
    const bool dragging = held >= 0 && m.moved;
    // The held row where the pointer has it (kept within the list), and the place it would take: the others make way.
    const float held_y = dragging ? std::clamp(static_cast<float>(held) * pitch + m.dy, 0.0f, static_cast<float>(n - 1) * pitch) : 0.0f;
    const int target = dragging ? std::clamp(static_cast<int>(std::lround(held_y / pitch)), 0, n - 1) : held;
    std::vector<int> order(static_cast<std::size_t>(n));
    std::iota(order.begin(), order.end(), 0);
    if (dragging && target != held) {
        order.erase(order.begin() + held);
        order.insert(order.begin() + target, held);
    }
    // Where each row is drawn: from where it was (a row whose place changed starts where it was last drawn), sliding to
    // where it goes; the held one under the pointer.
    std::vector<float> drawn_y(static_cast<std::size_t>(n));
    {
        std::vector<float> want(static_cast<std::size_t>(n));
        for (int k = 0; k < n; ++k) want[static_cast<std::size_t>(order[static_cast<std::size_t>(k)])] = static_cast<float>(k) * pitch;
        std::map<std::string, float> offset, place;
        for (int i = 0; i < n; ++i) {
            const auto& id = rows[static_cast<std::size_t>(i)].owner;
            const float here = static_cast<float>(i) * pitch;
            float o = 0;
            if (const auto was = m.offset.find(id); was != m.offset.end()) o = was->second;
            if (const auto was = m.place.find(id); was != m.place.end()) o += was->second - here;
            if (dragging && i == held) {
                o = held_y - here;
            } else {
                const float goal = want[static_cast<std::size_t>(i)] - here;
                o += (goal - o) * ease;
                if (std::abs(goal - o) < 0.3f) o = goal;
            }
            offset[id] = o, place[id] = here;
            drawn_y[static_cast<std::size_t>(i)] = top.y + here + o;
        }
        m.offset = std::move(offset), m.place = std::move(place);
    }

    // The rows' buttons, at their places: A or a click turns one off or on; a press that moves drags it. The arrows over
    // each row's right end move it one place; so do X and Y on a controller.
    struct Seen {
        bool lit{}, hovered{}, up_hovered{}, down_hovered{};
    };
    std::vector<Seen> seen(static_cast<std::size_t>(n));
    std::optional<std::vector<int>> moved_to; // a new order
    const float tag_room = px(118), arrow_w = px(30);
    for (int i = 0; i < n; ++i) {
        const auto& row = rows[static_cast<std::size_t>(i)];
        auto& s = seen[static_cast<std::size_t>(i)];
        ImGui::PushID(row.owner.c_str());
        const ImVec2 at(top.x, top.y + static_cast<float>(i) * pitch);
        ImGui::SetCursorScreenPos(at);
        ImGui::SetNextItemAllowOverlap();
        const bool pressed = ImGui::InvisibleButton("##row", ImVec2(width, height), ImGuiButtonFlags_EnableNav);
        const bool focused = ImGui::IsItemFocused();
        s.lit = focused && io.NavVisible;
        s.hovered = ImGui::IsItemHovered();
        if (ImGui::IsItemActivated() && io.MouseDown[0]) m.held = row.owner, m.grab_y = io.MousePos.y, m.dy = 0, m.moved = false;
        bool was_drag = false;
        if (m.held == row.owner) {
            if (ImGui::IsItemActive()) {
                m.dy = io.MousePos.y - m.grab_y;
                if (std::abs(m.dy) > px(6)) m.moved = true;
            }
            if (ImGui::IsItemDeactivated()) {
                was_drag = m.moved;
                if (m.moved && target != i) moved_to = order;
                m.held.clear(), m.moved = false, m.dy = 0;
            }
        }
        if (pressed && !was_drag) shader_choices::set_off(kind, row.owner, !row.off);
        if (focused || s.hovered)
            set_console_hint(row.off ? "Click to turn this shader back on."
                                     : "Click to turn this shader off. Drag the row, or use its arrows, to draw it over or under the others.");
        if (focused) {
            page_prompts(row.off ? "Turn on" : "Turn off", i > 0 ? "Move up" : nullptr, i + 1 < n ? "Move down" : nullptr);
            int step = 0;
            if (pad_x_pressed()) step = -1;
            else if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false)) step = 1;
            if (step && i + step >= 0 && i + step < n) {
                std::vector<int> swapped(order.begin(), order.end());
                std::swap(swapped[static_cast<std::size_t>(i)], swapped[static_cast<std::size_t>(i + step)]);
                moved_to = swapped;
            }
        }
        // The arrows: up, then down, before the tag.
        for (int which = 0; which < 2; ++which) {
            const int step = which == 0 ? -1 : 1;
            const bool can = i + step >= 0 && i + step < n;
            const ImVec2 a(top.x + width - tag_room - arrow_w * static_cast<float>(2 - which), at.y + px(8));
            ImGui::SetCursorScreenPos(a);
            ImGui::BeginDisabled(!can);
            if (ImGui::InvisibleButton(which == 0 ? "##up" : "##down", ImVec2(arrow_w - px(2), height - px(16))) && can) {
                std::vector<int> swapped(order.begin(), order.end());
                std::swap(swapped[static_cast<std::size_t>(i)], swapped[static_cast<std::size_t>(i + step)]);
                moved_to = swapped;
            }
            (which == 0 ? s.up_hovered : s.down_hovered) = can && ImGui::IsItemHovered();
            ImGui::EndDisabled();
        }
        ImGui::PopID();
    }

    // Drawn the rest first, then the held one over them, lifted: a shadow under it and an edge round it.
    auto* draw = ImGui::GetWindowDrawList();
    const auto draw_row = [&](int i) {
        const auto& row = rows[static_cast<std::size_t>(i)];
        const auto& s = seen[static_cast<std::size_t>(i)];
        const bool lifted = dragging && i == held;
        const ImVec2 a(top.x, drawn_y[static_cast<std::size_t>(i)]), b(top.x + width, drawn_y[static_cast<std::size_t>(i)] + height);
        const float k = px(1);
        if (lifted) draw->AddRectFilled(ImVec2(a.x + 2 * k, a.y + 4 * k), ImVec2(b.x + 2 * k, b.y + 6 * k), IM_COL32(0, 0, 0, 80), 6 * k);
        tile_rect(draw, a, b, s.lit && !lifted ? focus_fill : s.hovered || lifted ? row_lit : row_rest,
                  static_cast<unsigned>(std::hash<std::string>{}(row.owner)) & 0xfff, k);
        if (lifted) draw->AddRect(a, b, blue, 6 * k, 0, std::max(1.0f, 1.5f * k));
        const ImU32 text = s.lit && !lifted ? dark_ink : row.off ? muted : paper;
        const ImU32 quiet = s.lit && !lifted ? IM_COL32(70, 70, 74, 255) : muted;
        // The grip: three short bars.
        const ImU32 grip = lifted ? paper : s.hovered || s.lit ? quiet : IM_COL32(90, 91, 96, 255);
        for (int g = -1; g <= 1; ++g) {
            const float y = (a.y + b.y) * .5f + static_cast<float>(g) * 4.5f * k;
            draw->AddRectFilled(ImVec2(a.x + 14 * k, y - 0.8f * k), ImVec2(a.x + 28 * k, y + 0.8f * k), grip, 0.8f * k);
        }
        // The tag at the right end, the arrows before it, the cost before them, the name and its line in what is left.
        const char* tag = row.off                               ? "OFF"
                          : row.state == Row::State::ready   ? "ON"
                          : row.state == Row::State::refused ? "REFUSED"
                          : row.state == Row::State::no_room ? "NO ROOM"
                                                             : "COMPILING";
        const ImU32 tag_fill = row.off ? off_fill : row.state == Row::State::ready ? blue : row.state == Row::State::refused ? red : amber;
        const ImU32 tag_ink = row.off ? off_ink : row.state == Row::State::refused ? paper : dark_ink;
        const auto tag_size = menu.bold->CalcTextSizeA(px(14), FLT_MAX, 0, tag);
        const ImVec2 tag_b(b.x - 14 * k, (a.y + b.y + tag_size.y) * .5f + 3 * k), tag_a(tag_b.x - tag_size.x - 16 * k, (a.y + b.y - tag_size.y) * .5f - 3 * k);
        draw->AddRectFilled(tag_a, tag_b, tag_fill);
        draw->AddText(menu.bold, px(14), ImVec2(tag_a.x + 8 * k, tag_a.y + 3 * k), tag_ink, tag);
        for (int which = 0; which < 2; ++which) {
            const bool can = which == 0 ? i > 0 : i + 1 < n;
            const bool over = which == 0 ? s.up_hovered : s.down_hovered;
            const ImVec2 aa(b.x - tag_room - arrow_w * static_cast<float>(2 - which), a.y + 8 * k), bb(aa.x + arrow_w - 2 * k, b.y - 8 * k);
            if (over) draw->AddRectFilled(aa, bb, s.lit && !lifted ? IM_COL32(0, 0, 0, 40) : IM_COL32(255, 255, 255, 22), 4 * k);
            arrow(draw, aa, bb, which == 0, can ? (over ? (s.lit && !lifted ? dark_ink : paper) : quiet) : IM_COL32(80, 80, 84, can ? 255 : 120));
        }
        float right = b.x - tag_room - arrow_w * 2 - 10 * k;
        if (row.cost_ms && !row.off) {
            const auto cost = std::format("{:.2f} ms", *row.cost_ms);
            const auto size = menu.body->CalcTextSizeA(px(15), FLT_MAX, 0, cost.c_str());
            right -= size.x;
            draw->AddText(menu.body, px(15), ImVec2(right, (a.y + b.y - size.y) * .5f), quiet, cost.c_str());
            right -= 12 * k;
        }
        const float x = a.x + 42 * k;
        // Its file (without the folders) and the layer its mod asks for; or, refused, why.
        const auto slash = row.name.find_last_of("/\\");
        const std::string file = slash == std::string::npos ? row.name : row.name.substr(slash + 1);
        std::string detail = row.state == Row::State::refused && !row.why.empty() ? row.why
                             : row.state == Row::State::no_room
                                 ? std::string("Waiting for a place: the other shaders on take them all (or their room for data). Turn one off to make room.")
                                 : std::format("{}  ·  mod's layer {}", file, row.layer);
        draw->PushClipRect(ImVec2(x, a.y), ImVec2(std::max(x + 40 * k, right), b.y), true);
        draw->AddText(menu.bold, px(17), ImVec2(x, a.y + 10 * k), text, row.owner.c_str());
        draw->AddText(menu.body, px(14), ImVec2(x, a.y + 10 * k + px(17) + 5 * k),
                      row.state == Row::State::refused && !(s.lit && !lifted) ? IM_COL32(230, 120, 112, 255) : quiet, detail.c_str());
        draw->PopClipRect();
    };
    for (int i = 0; i < n; ++i)
        if (!(dragging && i == held)) draw_row(i);
    if (dragging) draw_row(held);

    ImGui::SetCursorScreenPos(top);
    ImGui::Dummy(ImVec2(width, n ? static_cast<float>(n) * pitch - px(6) : 0.0f));
    ImGui::PopID();
    if (moved_to) save_order(kind, owners_of(rows, *moved_to));
}
} // namespace

void shaders_card(SkateMenu& menu) {
    const auto world = rows_of(world_shader::layers());
    const auto screen = rows_of(screen_shader::layers());
    begin_card(menu, "shaders", "SHADER LAYERS", "Which plugin's shader draws on top");
    note("Plugins' shaders are drawn one after another, each over the ones before it: the top row is drawn first, so the "
         "bottom row ends up in front. Drag a row, or use its arrows, to move a shader over or under the others; your order "
         "replaces the layer each mod asks for. Click a row to turn that shader off or on. Kept for next time.");
    // The GPU budgets are the player's to drop, as the plugins' own limits are (PLUGINS > LIMITS).
    {
        static const std::string hint = std::format(
            "On, a world shader averaging over {:g} ms per frame for {} sets of {} frames in a row is stopped until restart. "
            "The screen shader limit is {:g} ms per frame. If the total exceeds {:g} ms for world shaders or {:g} ms "
            "for screen shaders, the costliest one stops, even if it is the only one.\n\n"
            "Off, none is stopped for being slow, and any already stopped come back. The game may run slower.",
            world_shader::world_budget_ms, world_shader::world_budget_windows, world_shader::world_budget_frames,
            screen_shader::shader_budget_ms,
            world_shader::world_together_ms, screen_shader::screen_together_ms);
        bool stop = shader_choices::stop_heavy();
        if (toggle_row(menu, "Stop heavy shaders", hint.c_str(), stop)) shader_choices::set_stop_heavy(stop);
    }
    const auto list = [&](Kind kind, const char* title, const char* where, const std::vector<Row>& rows) {
        double total = 0;
        for (const auto& row : rows)
            if (!row.off && row.cost_ms) total += *row.cost_ms;
        ImGui::Dummy(ImVec2(0, px(4)));
        ImGui::PushFont(menu.bold);
        ImGui::TextUnformatted(title);
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(muted), "%s",
                           total > 0 ? std::format("{}  ·  {:.2f} ms a frame on the GPU together", where, total).c_str() : where);
        if (rows.empty()) note("No plugin has one on right now.");
        else shader_list(menu, kind, rows);
        const auto saved = shader_choices::get(kind);
        if (!saved.order.empty() || !saved.off.empty()) {
            ImGui::Dummy(ImVec2(0, px(2)));
            if (button_row(menu, kind == Kind::world ? "world-reset" : "screen-reset",
                           {{"Reset to the mods' layers", true, false,
                             "Go back to the layer each mod asks for, and turn all of these back on."}}) == 0)
                shader_choices::reset(kind);
        }
    };
    list(Kind::world, "WORLD SHADERS", "in the 3D scene", world);
    list(Kind::screen, "SCREEN SHADERS", "over the whole picture", screen);
    end_card();
}
} // namespace dingosdk::overlay::menu
