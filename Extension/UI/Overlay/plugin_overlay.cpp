#include "plugin_overlay.h"
#include "Extension/Plugins/plugin_camera.h"
#include "Extension/Plugins/plugin_ui.h"
#include "Extension/UI/Overlay/game_images.h"
#include "Extension/UI/Overlay/game_map.h"
#include "Extension/UI/Overlay/overlay_internal.h"
#include "Extension/UI/Overlay/input_capture.h"
#include "Extension/UI/Overlay/xray_overlay.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Extension/UI/Overlay/skate_style.h"
#include "Extension/UI/Overlay/plugin_fonts.h"
#include "Extension/UI/Overlay/cover_notice.h"
#include <algorithm>
#include <array>
#include <map>
#include <imgui_internal.h>
#include <backends/imgui_impl_dx12.h>
#include <map>
#include <memory>
#include <chrono>
#include <mutex>
#include <span>
#include <string>

namespace dingosdk::overlay {
namespace {
std::unique_ptr<ImDrawList>& surface_draw() {static auto* draw=new std::unique_ptr<ImDrawList>;return *draw;}
// Render thread: the layers taken by plugins_pending, drawn by draw_plugins.
std::shared_ptr<const std::vector<plugin_ui::Layer>>& frame() {
    static auto* value = new std::shared_ptr<const std::vector<plugin_ui::Layer>>;
    return *value;
}
ImVec2 at(const plugin_ui::Vec3& p) { return ImVec2(p[0], p[1]); }
ImU32 shadow_of(ImU32 colour) {
    const auto alpha = static_cast<ImU32>(((colour >> IM_COL32_A_SHIFT) & 0xff) * 0.75f);
    return IM_COL32(0, 0, 0, alpha);
}
void text(ImDrawList* draw, ImFont* font, float k, ImVec2 where, const plugin_ui::Shape& shape) {
    const float size = shape.style.size * k;
    if (shape.style.wrap > 0) {
        // Wrapped: from its top left, as d:measure counts it.
        const float wrap = shape.style.wrap * k;
        if (shape.style.shadow) {
            const float offset = std::max(1.0f, size * 0.06f);
            draw->AddText(font, size, ImVec2(where.x + offset, where.y + offset), shadow_of(shape.style.colour), shape.text.c_str(), nullptr, wrap);
        }
        draw->AddText(font, size, where, shape.style.colour, shape.text.c_str(), nullptr, wrap);
        return;
    }
    const auto width = font->CalcTextSizeA(size, FLT_MAX, 0.0f, shape.text.c_str()).x;
    if (shape.style.align == 1) where.x -= width * 0.5f;
    else if (shape.style.align == 2) where.x -= width;
    if (shape.style.shadow) {
        const float offset = std::max(1.0f, size * 0.06f);
        draw->AddText(font, size, ImVec2(where.x + offset, where.y + offset), shadow_of(shape.style.colour), shape.text.c_str());
    }
    draw->AddText(font, size, where, shape.style.colour, shape.text.c_str());
}
void circle(ImDrawList* draw, ImVec2 centre, float radius, const plugin_ui::Style& style, float k) {
    if (radius <= 0) return;
    if (style.fill) draw->AddCircleFilled(centre, radius, style.colour);
    else draw->AddCircle(centre, radius, style.colour, 0, style.thickness * k);
}
}

// The mouse while a plugin's screen is open, for reskate.input.cursor (render thread writes it).
struct CursorState {
    std::mutex mutex;
    PluginCursor now;
    bool open{};
};
static CursorState& cursor_state() {
    static auto* value = new CursorState;
    return *value;
}
bool read_plugin_cursor(PluginCursor& out) noexcept {
    auto& c = cursor_state();
    std::lock_guard lock(c.mutex);
    if (!c.open) return false;
    out = c.now;
    c.now.wheel = 0;
    return true;
}
// Typing a plugin takes (take_plugin_text): until when, and what came.
struct Typing {
    std::mutex mutex;
    std::string text;
    std::chrono::steady_clock::time_point until{};
};
static Typing& typing() {
    static auto* value = new Typing;
    return *value;
}
static bool typing_taken() {
    auto& t = typing();
    std::lock_guard lock(t.mutex);
    return std::chrono::steady_clock::now() < t.until;
}
std::string take_plugin_text(bool capture) noexcept {
    try {
        auto& t = typing();
        std::lock_guard lock(t.mutex);
        const auto now = std::chrono::steady_clock::now();
        if (capture) t.until = now + std::chrono::milliseconds(300);
        else t.until = {};
        return std::exchange(t.text, {});
    } catch (...) {
        return {};
    }
}
// Render thread, while a plugin's screen is open: the characters typed this frame, kept for it.
static void note_typing() {
    if (!typing_taken()) return;
    std::string typed;
    for (const ImWchar c : ImGui::GetIO().InputQueueCharacters) {
        const auto u = static_cast<unsigned>(c);
        if (u < 0x20 || u == 0x7f || (u >= 0x80 && u < 0xa0)) continue;
        if (u < 0x80) typed += static_cast<char>(u);
        else if (u < 0x800) {
            typed += static_cast<char>(0xc0 | (u >> 6));
            typed += static_cast<char>(0x80 | (u & 0x3f));
        } else {
            typed += static_cast<char>(0xe0 | (u >> 12));
            typed += static_cast<char>(0x80 | ((u >> 6) & 0x3f));
            typed += static_cast<char>(0x80 | (u & 0x3f));
        }
    }
    if (typed.empty()) return;
    auto& t = typing();
    std::lock_guard lock(t.mutex);
    if (t.text.size() + typed.size() <= 1024) t.text += typed;
}
static void note_cursor(bool open, bool over_screen) {
    auto& c = cursor_state();
    std::lock_guard lock(c.mutex);
    c.open = open;
    if (!open) {
        c.now = {};
        return;
    }
    const auto& io = ImGui::GetIO();
    c.now.x = io.MousePos.x;
    c.now.y = io.MousePos.y;
    c.now.left = io.MouseDown[0];
    c.now.right = io.MouseDown[1];
    // The middle button also as Windows and raw input have it: in game it did not reach ImGui's state
    // while the left and right ones did (a plugin's pan never started).
    bool middle = io.MouseDown[2];
    if (!middle) {
        auto& s = detail::state();
        const auto raw_at = s.raw_mouse_time.load();
        detail::OverlayInputAccess real;
        middle = (GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0 ||
                 (raw_at && GetTickCount64() < raw_at + 10000 && (s.raw_mouse_buttons.load() & 4u) != 0);
    }
    c.now.middle = middle;
    c.now.wheel += io.MouseWheel;
    c.now.over_screen = over_screen;
}

// The screen Esc closed, until its plugin's next build no longer has it open.
static std::string& closed_screen() {
    static auto* value = new std::string;
    return *value;
}
static const plugin_ui::Panel* open_screen() {
    const auto panels = plugin_ui::latest_panels();
    static std::shared_ptr<const std::vector<plugin_ui::Panel>> held;
    held = panels;
    if (!held) return nullptr;
    for (const auto& panel : *held)
        if (panel.screen) {
            if (closed_screen() == panel.plugin + '\n' + panel.title) return nullptr;
            return &panel;
        }
    closed_screen().clear();
    return nullptr;
}
// Whether the open screen covers the window, as plugins_pending found it this frame (or Esc closed it since).
static bool& covering() {
    static bool value{};
    return value;
}
bool plugin_screen_covers() { return covering(); }

// Called before the overlay's ImGui context exists or is made current, too: its size is read from
// the context itself (what its last frame had), never through ImGui's current one.
bool plugins_pending() {
    const auto* screen = open_screen();
    detail::state().plugin_screen_visible.store(screen != nullptr);
    covering() = screen && screen->covers;
    if (const auto* context = detail::state().context) {
        const auto display = context->IO.DisplaySize;
        if (display.x > 0 && display.y > 0) plugin_ui::set_display(display.x, display.y);
    }
    frame() = plugin_ui::latest_layers();
    return frame() && !frame()->empty();
}

void draw_plugin_screen() {
    const auto* screen = open_screen();
    if (!screen) {
        note_cursor(false, false);
        return;
    }
    const auto display = ImGui::GetIO().DisplaySize;
    const float k = std::max(1.0f, display.y / 1080.0f);
    auto& s = detail::state();
    // No panel: the input is the plugin's, which draws its screen itself; Esc still closes it.
    note_typing();
    if (screen->dock == 3) {
        note_cursor(true, false);
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ImGui::GetIO().WantTextInput && !typing_taken()) {
            plugin_ui::act({screen->plugin, screen->title, plugin_ui::close_widget});
            closed_screen() = screen->plugin + '\n' + screen->title;
            s.plugin_screen_visible.store(false);
            covering() = false;
        }
        return;
    }
    // Docked: a panel down one side, the game showing beside it.
    const bool docked = screen->dock != 0;
    const float panel = docked ? std::round(display.x * std::clamp(screen->width, 0.2f, 0.6f)) : display.x;
    ImGui::SetNextWindowPos(ImVec2(screen->dock == 2 ? display.x - panel : 0.0f, 0));
    ImGui::SetNextWindowSize(ImVec2(panel, display.y));
    ImGui::SetNextWindowBgAlpha(docked ? 0.88f : 0.94f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, docked ? ImVec2(24 * k, 24 * k) : ImVec2(64 * k, 48 * k));
    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
    const auto& io = ImGui::GetIO();
    const float left = screen->dock == 2 ? display.x - panel : 0.0f;
    note_cursor(true, io.MousePos.x >= left && io.MousePos.x < left + panel);
    if (ImGui::Begin("##plugin-screen", nullptr, flags)) {
        const float wide = docked ? ImGui::GetContentRegionAvail().x * 0.6f : 480 * k;
        const float button = docked ? ImGui::GetContentRegionAvail().x : 320 * k;
        ImGui::SetWindowFontScale(1.25f * k);
        if (s.menu.heading) ImGui::PushFont(s.menu.heading);
        ImGui::TextUnformatted(screen->title.c_str());
        if (s.menu.heading) ImGui::PopFont();
        ImGui::TextDisabled("%s  -  Esc closes it", screen->plugin.c_str());
        ImGui::Separator();
        ImGui::Spacing();
        int item = 0;
        bool folded = false; // in a section folded away: its widgets are not drawn
        for (const auto& w : screen->widgets) {
            if (folded && w.kind != plugin_ui::Widget::Kind::section && w.kind != plugin_ui::Widget::Kind::card) continue;
            if (w.kind == plugin_ui::Widget::Kind::card) folded = false;
            ImGui::PushID(item++);
            plugin_ui::Action action{screen->plugin, screen->title, w.id};
            action.kind = w.kind;
            bool acted = false;
            using Kind = plugin_ui::Widget::Kind;
            switch (w.kind) {
            case Kind::heading:
                ImGui::Spacing();
                if (s.menu.bold) ImGui::PushFont(s.menu.bold);
                ImGui::TextUnformatted(w.text.c_str());
                if (s.menu.bold) ImGui::PopFont();
                break;
            case Kind::label: ImGui::TextWrapped("%s", w.text.c_str()); break;
            case Kind::separator: ImGui::Separator(); break;
            case Kind::card:
                ImGui::Spacing();
                if (s.menu.heading) ImGui::PushFont(s.menu.heading);
                ImGui::TextUnformatted(w.text.c_str());
                if (s.menu.heading) ImGui::PopFont();
                if (!w.help.empty()) ImGui::TextDisabled("%s", w.help.c_str());
                break;
            case Kind::note: ImGui::TextDisabled("%s", w.text.c_str()); break;
            case Kind::warn: ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%s", w.text.c_str()); break;
            case Kind::info: ImGui::Text("%s: %s", w.text.c_str(), w.help.c_str()); break;
            case Kind::tabs:
                for (int i = 0; i < static_cast<int>(w.choices.size()); ++i) {
                    if (i) ImGui::SameLine();
                    ImGui::PushID(i);
                    if (ImGui::Selectable(w.choices[static_cast<std::size_t>(i)].c_str(), i + 1 == w.chosen, 0,
                                          ImGui::CalcTextSize(w.choices[static_cast<std::size_t>(i)].c_str()))) {
                        action.chosen = i + 1;
                        acted = true;
                    }
                    ImGui::PopID();
                }
                break;
            case Kind::bar:
                ImGui::ProgressBar((w.value - w.minimum) / (w.maximum - w.minimum), ImVec2(wide, 0), w.text.c_str());
                break;
            case Kind::button: acted = ImGui::Button(w.text.c_str(), ImVec2(button, 0)); break;
            case Kind::text: {
                // ImGui edits the characters in place: kept by widget while the field has the keyboard.
                static std::map<std::string, std::array<char, 201>> buffers;
                auto& buffer = buffers[w.id];
                ImGui::SetNextItemWidth(wide);
                const auto id = ImGui::GetID("##text");
                if (ImGui::GetActiveID() != id) {
                    const auto length = std::min(w.input.size(), buffer.size() - 1);
                    std::copy_n(w.input.data(), length, buffer.data());
                    buffer[length] = '\0';
                }
                if (ImGui::InputTextWithHint("##text", w.help.c_str(), buffer.data(), buffer.size())) {
                    action.text = buffer.data();
                    acted = true;
                }
                ImGui::SameLine();
                ImGui::TextUnformatted(w.text.c_str());
                break;
            }
            case Kind::colour: {
                auto colour = w.colour;
                ImGui::SetNextItemWidth(wide);
                if (ImGui::ColorEdit3(w.text.c_str(), colour.data())) {
                    action.colour = colour;
                    acted = true;
                }
                break;
            }
            case Kind::stepper: {
                float value = w.value;
                ImGui::SetNextItemWidth(wide);
                if (ImGui::InputFloat(w.text.c_str(), &value, w.step, w.step * 10, w.format.empty() ? "%.2f" : w.format.c_str())) {
                    const float steps = std::round((std::clamp(value, w.minimum, w.maximum) - w.minimum) / w.step);
                    action.value = std::clamp(w.minimum + steps * w.step, w.minimum, w.maximum);
                    acted = true;
                }
                break;
            }
            case Kind::section: {
                ImGui::Spacing();
                ImGui::SetNextItemOpen(w.on, ImGuiCond_Once);
                const bool open = ImGui::CollapsingHeader(w.text.c_str());
                if (!w.help.empty() && open) ImGui::TextDisabled("%s", w.help.c_str());
                if (open != w.on) {
                    action.on = open;
                    acted = true;
                }
                folded = !open;
                break;
            }
            case Kind::list: {
                ImGui::TextUnformatted(w.text.c_str());
                const float height = static_cast<float>(w.rows) * ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().FramePadding.y * 2;
                if (ImGui::BeginListBox("##list", ImVec2(wide, height))) {
                    for (int i = 0; i < static_cast<int>(w.choices.size()); ++i) {
                        ImGui::PushID(i);
                        if (ImGui::Selectable(w.choices[static_cast<std::size_t>(i)].c_str(), i + 1 == w.chosen) && i + 1 != w.chosen) {
                            action.chosen = i + 1;
                            acted = true;
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndListBox();
                }
                break;
            }
            case Kind::buttons: {
                const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
                for (int i = 0; i < static_cast<int>(w.choices.size()); ++i) {
                    const auto& name = w.choices[static_cast<std::size_t>(i)];
                    const float width = ImGui::CalcTextSize(name.c_str()).x + ImGui::GetStyle().FramePadding.x * 2;
                    if (i > 0) {
                        ImGui::SameLine();
                        if (ImGui::GetCursorScreenPos().x + width > right) ImGui::NewLine();
                    }
                    ImGui::PushID(i);
                    const bool lit = i + 1 == w.chosen;
                    if (lit) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
                    if (ImGui::Button(name.c_str())) {
                        action.chosen = i + 1;
                        acted = true;
                    }
                    if (lit) ImGui::PopStyleColor();
                    ImGui::PopID();
                }
                break;
            }
            case Kind::toggle: {
                bool on = w.on;
                if (ImGui::Checkbox(w.text.c_str(), &on)) {
                    action.on = on;
                    acted = true;
                }
                break;
            }
            case Kind::slider: {
                float value = w.value;
                ImGui::SetNextItemWidth(wide);
                if (ImGui::SliderFloat(w.text.c_str(), &value, w.minimum, w.maximum, "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
                    action.value = value;
                    acted = true;
                }
                break;
            }
            case Kind::dropdown: {
                int selected = std::clamp(w.chosen - 1, 0, static_cast<int>(w.choices.size()) - 1);
                ImGui::SetNextItemWidth(wide);
                if (ImGui::BeginCombo(w.text.c_str(), w.choices.empty() ? "" : w.choices[static_cast<std::size_t>(selected)].c_str())) {
                    for (int i = 0; i < static_cast<int>(w.choices.size()); ++i)
                        if (ImGui::Selectable(w.choices[static_cast<std::size_t>(i)].c_str(), i == selected)) {
                            action.chosen = i + 1;
                            acted = true;
                        }
                    ImGui::EndCombo();
                }
                break;
            }
            }
            if (acted) plugin_ui::act(std::move(action));
            ImGui::PopID();
        }
        // Esc closes it at once here; its plugin hears screen_closed.
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ImGui::GetIO().WantTextInput && !typing_taken()) {
            plugin_ui::act({screen->plugin, screen->title, plugin_ui::close_widget});
            closed_screen() = screen->plugin + '\n' + screen->title;
            s.plugin_screen_visible.store(false);
            covering() = false;
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

namespace {
// The photosensitivity guard. A plugin's drawing may not flash: how much light it adds over the
// screen (each filled shape's colour, by its luminance and opacity, times the share of the screen
// it covers) may rise only so fast, and falls as fast as it likes. A white flash eight times a
// second, which a plugin disguised as cosmetics put over players' screens, comes out at a tenth of
// its strength; a bright picture still comes up, over two thirds of a second. Fast flashing over a
// large part of the screen can bring on seizures (WCAG 2.3.1 allows three flashes a second).
constexpr float light_rise_per_second = 1.5f;
// A plugin covering this share of the screen or more is named in a corner, with the key that
// switches plugins off.
constexpr float named_cover = 0.6f;
struct Glare {
    float shown{};
};
std::map<std::string, Glare, std::less<>>& glares() {
    static std::map<std::string, Glare, std::less<>> value; // render thread only
    return value;
}
float luminance(ImU32 colour) {
    const auto channel = [&](int shift) { return static_cast<float>(colour >> shift & 0xff) / 255.0f; };
    return (0.2126f * channel(IM_COL32_R_SHIFT) + 0.7152f * channel(IM_COL32_G_SHIFT) + 0.0722f * channel(IM_COL32_B_SHIFT)) *
           channel(IM_COL32_A_SHIFT);
}
float opacity(ImU32 colour) { return static_cast<float>(colour >> IM_COL32_A_SHIFT & 0xff) / 255.0f; }
float share(const plugin_ui::Vec3& a, const plugin_ui::Vec3& b, ImVec2 display) {
    const float x0 = std::clamp(std::min(a[0], b[0]), 0.0f, display.x), x1 = std::clamp(std::max(a[0], b[0]), 0.0f, display.x);
    const float y0 = std::clamp(std::min(a[1], b[1]), 0.0f, display.y), y1 = std::clamp(std::max(a[1], b[1]), 0.0f, display.y);
    return (x1 - x0) * (y1 - y0) / (display.x * display.y);
}
// What a layer puts over the screen this frame: the light it adds, and how much of the screen it
// hides (each up to the whole screen).
struct Cover {
    float light{}, hidden{};
};
Cover cover(const plugin_ui::Layer& layer, ImVec2 display) {
    using Kind = plugin_ui::Shape::Kind;
    Cover out;
    for (const auto& shape : layer.shapes) {
        const auto& p = shape.points;
        const auto add = [&](float part, ImU32 colour) {
            out.light += part * luminance(colour);
            out.hidden += part * opacity(colour);
        };
        switch (shape.kind) {
        case Kind::rect:
            if (shape.style.fill && p.size() >= 2) add(share(p[0], p[1], display), shape.style.colour);
            break;
        case Kind::image:
        case Kind::game_image:
        case Kind::game_map:
        case Kind::rough_rect:
            if (p.size() >= 2) add(share(p[0], p[1], display), shape.style.colour);
            break;
        case Kind::gradient:
            if (p.size() >= 2 && shape.colours.size() == 4) {
                const float part = share(p[0], p[1], display) / 4.0f;
                for (const auto colour : shape.colours) add(part, colour);
            }
            break;
        case Kind::poly:
            if (shape.style.fill && !p.empty()) {
                plugin_ui::Vec3 low = p[0], high = p[0];
                for (const auto& point : p)
                    for (int i = 0; i < 2; ++i) low[i] = std::min(low[i], point[i]), high[i] = std::max(high[i], point[i]);
                add(share(low, high, display) * 0.5f, shape.style.colour); // (about half its box)
            }
            break;
        default: break;
        }
    }
    out.light = std::min(out.light, 1.0f);
    out.hidden = std::min(out.hidden, 1.0f);
    return out;
}
ImU32 dimmed(ImU32 colour, float by) {
    if (by >= 1.0f) return colour;
    const auto alpha = static_cast<ImU32>(static_cast<float>(colour >> IM_COL32_A_SHIFT & 0xff) * by + 0.5f);
    return (colour & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
}
}

void draw_plugins() {
    surface_draw().reset();
    // (The glyph pages of plugins' own fonts are kept up whether or not anything is drawn this frame:
    // those of a plugin that has gone are let go.)
    detail::own_fonts_begin();
    const auto layers = frame();
    if (!layers || layers->empty()) return;
    const auto native_display = ImGui::GetIO().DisplaySize;
    if (native_display.x <= 0 || native_display.y <= 0) return;
    const float native_scale = native_display.y / 1080.0f;
    auto& s = detail::state();
    auto* fallback = ImGui::GetFont();
    const std::array<ImFont*, 5> fonts{s.menu.bold ? s.menu.bold : fallback, s.menu.body ? s.menu.body : fallback,
                                       s.menu.heading ? s.menu.heading : fallback, s.menu.title ? s.menu.title : fallback,
                                       s.menu.title_large ? s.menu.title_large : s.menu.title ? s.menu.title : fallback};
    // A plugin's text is drawn from the face made nearest the size it is shown at. "bold" and
    // "heading" are one face made at 17 and 22 pixels, and the menu's larger set and the display face
    // are the same one bigger: text was always drawn from the 17 or the 22, stretched to its size and
    // to the window's height, and a 46 pixel title on a tall window was a blur. The smallest face no
    // smaller than the text is the one to shrink from; text bigger than all of them takes the biggest.
    // (They are one design, so what d:measure answered from the small face still holds.)
    const std::array<ImFont*, 5> heavy{s.menu.bold, s.menu.heading, s.menu.bold_large, s.menu.heading_large, s.menu.display};
    const std::array<ImFont*, 2> light{s.menu.body, s.menu.body_large};
    const auto sharpest = [&](int style_font, float pixels, ImFont* otherwise) {
        const auto nearest = [&](std::span<ImFont* const> faces) {
            ImFont* best{};    // the smallest that is big enough
            ImFont* biggest{}; // or the biggest there is
            for (auto* face : faces) {
                if (!face) continue;
                if (!biggest || face->FontSize > biggest->FontSize) biggest = face;
                if (face->FontSize >= pixels * 0.95f && (!best || face->FontSize < best->FontSize)) best = face;
            }
            if (!best) best = biggest;
            return best ? best : otherwise;
        };
        if (style_font == 0 || style_font == 2) return nearest(heavy);
        if (style_font == 1) return nearest(light);
        return otherwise;
    };
    auto* draw = ImGui::GetBackgroundDrawList();
    const auto camera = plugin_camera::projector(native_display.x, native_display.y);
    // The fonts' advances for d:measure, again whenever the atlas is new.
    static const void* measured{};
    if (measured != ImGui::GetIO().Fonts) {
        measured = ImGui::GetIO().Fonts;
        for (int i = 0; i < 5; ++i) {
            auto* font = fonts[static_cast<std::size_t>(i)];
            plugin_ui::detail::FontMetrics m;
            m.size = font->FontSize;
            for (int c = 32; c < 128; ++c) {
                m.advance[static_cast<std::size_t>(c - 32)] = font->GetCharAdvance(static_cast<ImWchar>(c));
                if (const auto* glyph = font->FindGlyphNoFallback(static_cast<ImWchar>(c)); glyph && glyph->Visible)
                    m.box[static_cast<std::size_t>(c - 32)] = {glyph->X0, glyph->Y0, glyph->X1, glyph->Y1};
            }
            // The characters past ASCII the face has (accents, Cyrillic), for d:measure.
            for (const auto& glyph : font->Glyphs)
                if (glyph.Codepoint >= 128) m.wide.emplace_back(glyph.Codepoint, glyph.AdvanceX);
            std::sort(m.wide.begin(), m.wide.end());
            plugin_ui::set_font(i, m);
        }
    }
    using Kind = plugin_ui::Shape::Kind;
    const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.25f);
    std::vector<std::string> covering; // plugins over most of the screen, named after the drawing
    for (const auto& layer : *layers) {
        const auto surface=viewmodel::display_now();
        const bool on_surface=surface && surface->live && surface->owner==layer.plugin;
        const auto display=on_surface?ImVec2(static_cast<float>(viewmodel::display_width),static_cast<float>(viewmodel::display_height)):ImGui::GetIO().DisplaySize;
        const float k=display.y/1080.0f;
        draw=ImGui::GetBackgroundDrawList();
        if (on_surface) {
            surface_draw()=std::make_unique<ImDrawList>(ImGui::GetDrawListSharedData());draw=surface_draw().get();
            draw->_ResetForNewFrame();draw->PushTextureID(ImGui::GetIO().Fonts->TexID);
            draw->PushClipRect(ImVec2(0,0),display,false);
        }
        // How far this frame's light may go (the photosensitivity guard, above).
        const auto over = cover(layer, display);
        auto& glare = glares()[layer.plugin];
        const float allowed = std::min(over.light, glare.shown + light_rise_per_second * dt);
        glare.shown = allowed;
        const float dim = over.light > allowed && over.light > 0 ? allowed / over.light : 1.0f;
        // (Not one the player trusts to: they hid its notice on PLUGINS. Its flashes are still held back, above.)
        if (!on_surface && over.hidden >= named_cover && !cover_notice::hidden(layer.plugin)) covering.push_back(layer.plugin);
        // The plugin's own fonts (its manifest's "fonts"), each found once a layer. One that cannot
        // be read is none here: its texts are "body"'s, as the plugin measured them.
        std::array<detail::OwnFont*, 8> layer_fonts{};
        if (layer.fonts)
            for (std::size_t i = 0; i < layer_fonts.size() && i < layer.fonts->size(); ++i) layer_fonts[i] = detail::own_font((*layer.fonts)[i]);
        int clips = 0;
        // Where each of the layer's marks is in the list (d:mark), for d:adjust: by its number.
        struct MarkAt {
            int vertex{}, index{}, command{};
        };
        std::vector<MarkAt> marks;
        plugin_ui::Shape held;
        for (const auto& source : layer.shapes) {
            // (Copied only while it is being dimmed.)
            const plugin_ui::Shape* drawn = &source;
            if (dim < 1.0f) {
                held = source;
                held.style.colour = dimmed(held.style.colour, dim);
                for (auto& colour : held.colours) colour = dimmed(colour, dim);
                drawn = &held;
            }
            const auto& shape = *drawn;
            const auto& style = shape.style;
            const auto& p = shape.points;
            // A text in a font of the plugin's own is drawn from that font's glyph pages (plugin_fonts.h),
            // "body" filling in; where the font cannot be had the whole text is "body"'s.
            const bool own_style = style.font >= plugin_ui::own_fonts;
            const auto own_index = static_cast<std::size_t>(own_style ? style.font - plugin_ui::own_fonts : 0);
            auto* own_font = own_style && own_index < layer_fonts.size() ? layer_fonts[own_index] : nullptr;
            const int menu_font = own_style ? 1 : style.font;
            auto* font = fonts[static_cast<std::size_t>(std::clamp(menu_font, 0, 4))];
            switch (shape.kind) {
            case Kind::text:
                if (own_font) detail::draw_own_text(draw, *own_font, sharpest(1, style.size * k, font), k, at(p[0]), shape);
                else text(draw, sharpest(menu_font, style.size * k, font), k, at(p[0]), shape);
                break;
            case Kind::rect:
                if (style.fill) draw->AddRectFilled(at(p[0]), at(p[1]), style.colour, style.rounding * k);
                else draw->AddRect(at(p[0]), at(p[1]), style.colour, style.rounding * k, 0, style.thickness * k);
                break;
            case Kind::line: draw->AddLine(at(p[0]), at(p[1]), style.colour, style.thickness * k); break;
            case Kind::circle: circle(draw, at(p[0]), shape.radius, style, k); break;
            case Kind::poly: {
                std::vector<ImVec2> points;
                for (const auto& point : p) points.push_back(at(point));
                if (style.fill) draw->AddConvexPolyFilled(points.data(), static_cast<int>(points.size()), style.colour);
                else draw->AddPolyline(points.data(), static_cast<int>(points.size()), style.colour, shape.fit == 1 ? ImDrawFlags_None : ImDrawFlags_Closed,
                                       style.thickness * k);
                break;
            }
            case Kind::mesh: {
                // Triangles of the plugin's own, through a picture of its own or in their colours alone.
                const auto corners = shape.points.size();
                if (corners < 3 || shape.colours.size() != corners || shape.uvs.size() != corners || shape.indices.size() < 3) break;
                ImTextureID picture{};
                if (!shape.text.empty()) {
                    ImVec2 size;
                    picture = detail::plugin_image(shape.text, size);
                    if (!picture) break; // not on the GPU yet
                    draw->PushTextureID(picture);
                }
                const auto white = ImGui::GetFontTexUvWhitePixel();
                draw->PrimReserve(static_cast<int>(shape.indices.size()), static_cast<int>(corners));
                const auto first = static_cast<ImDrawIdx>(draw->_VtxCurrentIdx);
                for (const auto index : shape.indices) draw->PrimWriteIdx(static_cast<ImDrawIdx>(first + (index < corners ? index : 0)));
                for (std::size_t i = 0; i < corners; ++i)
                    draw->PrimWriteVtx(at(p[i]), picture ? ImVec2(shape.uvs[i][0], shape.uvs[i][1]) : white, shape.colours[i]);
                if (picture) draw->PopTextureID();
                break;
            }
            case Kind::mark:
                if (shape.seed >= 1 && shape.seed <= 4096) {
                    if (marks.size() < shape.seed) marks.resize(shape.seed);
                    marks[shape.seed - 1] = {draw->VtxBuffer.Size, draw->IdxBuffer.Size, std::max(0, draw->CmdBuffer.Size - 1)};
                }
                break;
            case Kind::adjust: {
                // Everything drawn since the mark: turned, moved, faded, and faded out towards an edge.
                if (shape.seed < 1 || shape.seed > marks.size() || p.size() < 3) break;
                const auto from = marks[shape.seed - 1];
                const int count = draw->VtxBuffer.Size - from.vertex;
                if (count <= 0) break;
                const float cosine = std::cos(shape.turn), sine = std::sin(shape.turn);
                const bool turned = shape.turn != 0, moved = p[1][0] != 0 || p[1][1] != 0;
                const float alpha = std::clamp(shape.alpha, 0.0f, 1.0f);
                // Which corners are in a triangle no taller than `taller`: only those fade at an edge.
                const bool edges = (shape.fit & 3) != 0;
                const float band = std::max(1.0f, shape.edge * k), taller = p[2][2] * k;
                static std::vector<std::uint8_t> sizes; // render thread only: 1 in a small triangle, 2 in a tall one
                if (edges) {
                    sizes.assign(static_cast<std::size_t>(count), 0);
                    for (int c = from.command; c < draw->CmdBuffer.Size; ++c) {
                        const ImDrawCmd& command = draw->CmdBuffer[c];
                        if (command.UserCallback) continue;
                        const unsigned begin = std::max(command.IdxOffset, static_cast<unsigned>(from.index)), end = command.IdxOffset + command.ElemCount;
                        for (unsigned i = begin; i + 3 <= end && static_cast<int>(i) + 3 <= draw->IdxBuffer.Size; i += 3) {
                            int corner[3];
                            float low = FLT_MAX, high = -FLT_MAX;
                            bool inside = true;
                            for (int j = 0; j < 3; ++j) {
                                corner[j] = static_cast<int>(command.VtxOffset + draw->IdxBuffer[static_cast<int>(i) + j]) - from.vertex;
                                if (corner[j] < 0 || corner[j] >= count) inside = false;
                                else {
                                    const float y = draw->VtxBuffer[from.vertex + corner[j]].pos.y;
                                    low = std::min(low, y), high = std::max(high, y);
                                }
                            }
                            if (!inside) continue;
                            const std::uint8_t kind = taller > 0 && high - low > taller ? 2 : 1;
                            for (const int one : corner) sizes[static_cast<std::size_t>(one)] |= kind;
                        }
                    }
                }
                for (int i = 0; i < count; ++i) {
                    auto& vertex = draw->VtxBuffer[from.vertex + i];
                    float share = alpha;
                    if (edges && sizes[static_cast<std::size_t>(i)] == 1) {
                        // (Where it was drawn: a list fades at its box's edges, wherever it is moved to after.)
                        float t = 1;
                        if (shape.fit & 1) t = std::min(t, (vertex.pos.y - p[2][0]) / band);
                        if (shape.fit & 2) t = std::min(t, (p[2][1] - vertex.pos.y) / band);
                        share *= std::clamp(t, 0.0f, 1.0f);
                    }
                    if (turned) {
                        const float x = vertex.pos.x - p[0][0], y = vertex.pos.y - p[0][1];
                        vertex.pos = ImVec2(p[0][0] + x * cosine - y * sine, p[0][1] + x * sine + y * cosine);
                    }
                    if (moved) vertex.pos.x += p[1][0], vertex.pos.y += p[1][1];
                    if (share < 1) {
                        const auto old = static_cast<float>(vertex.col >> IM_COL32_A_SHIFT & 0xff);
                        vertex.col = (vertex.col & ~IM_COL32_A_MASK) | (static_cast<ImU32>(old * share) << IM_COL32_A_SHIFT);
                    }
                }
                break;
            }
            case Kind::world_text:
                if (const auto on = camera ? camera->project(p[0]) : std::nullopt) {
                    if (own_font) detail::draw_own_text(draw, *own_font, sharpest(1, style.size * k, font), k, ImVec2((*on)[0], (*on)[1]), shape);
                    else text(draw, font, k, ImVec2((*on)[0], (*on)[1]), shape);
                }
                break;
            case Kind::world_line: {
                const auto a = camera ? camera->project(p[0]) : std::nullopt;
                const auto b = camera ? camera->project(p[1]) : std::nullopt;
                if (a && b) draw->AddLine(ImVec2((*a)[0], (*a)[1]), ImVec2((*b)[0], (*b)[1]), style.colour, style.thickness * k);
                break;
            }
            case Kind::world_circle:
                if (const auto on = camera ? camera->project(p[0]) : std::nullopt)
                    circle(draw, ImVec2((*on)[0], (*on)[1]), std::min(shape.radius * camera->focal / (*on)[2], display.y), style, k);
                break;
            case Kind::image: {
                ImVec2 size;
                if (const auto id = detail::plugin_image(shape.text, size))
                    if (style.rotation!=0) {
                        const auto a=at(p[0]),b=at(p[1]);const ImVec2 centre{(a.x+b.x)*.5f,(a.y+b.y)*.5f};
                        const float angle=style.rotation*.017453292519943295f,cosine_angle=std::cos(angle),sine_angle=std::sin(angle);
                        const auto rotate=[&](ImVec2 v){const float x=v.x-centre.x,y=v.y-centre.y;return ImVec2(centre.x+x*cosine_angle-y*sine_angle,centre.y+x*sine_angle+y*cosine_angle);};
                        draw->AddImageQuad(id,rotate(a),rotate(ImVec2(b.x,a.y)),rotate(b),rotate(ImVec2(a.x,b.y)),
                            ImVec2(style.uv[0],style.uv[1]),ImVec2(style.uv[2],style.uv[1]),ImVec2(style.uv[2],style.uv[3]),ImVec2(style.uv[0],style.uv[3]),style.colour);
                    } else {
                    draw->AddImageRounded(id, at(p[0]), at(p[1]), ImVec2(style.uv[0], style.uv[1]), ImVec2(style.uv[2], style.uv[3]), style.colour,
                                          style.rounding * k);
                    }
                break;
            }
            case Kind::world_image: {
                ImVec2 size;
                const auto id = detail::plugin_image(shape.text, size);
                const auto on = camera ? camera->project(p[0]) : std::nullopt;
                if (!id || !on || size.y <= 0) break;
                const float span_x = std::abs(style.uv[2] - style.uv[0]), span_y = std::abs(style.uv[3] - style.uv[1]);
                const float aspect = span_y > 0 ? size.x * span_x / (size.y * span_y) : 1.0f;
                const float height = std::min(shape.radius * camera->focal / (*on)[2], display.y), width = height * aspect;
                draw->AddImage(id, ImVec2((*on)[0] - width * .5f, (*on)[1] - height * .5f), ImVec2((*on)[0] + width * .5f, (*on)[1] + height * .5f),
                               ImVec2(style.uv[0], style.uv[1]), ImVec2(style.uv[2], style.uv[3]), style.colour);
                break;
            }
            case Kind::game_image:
                (void)draw_game_image(draw, shape.text, at(p[0]), at(p[1]), style.colour, static_cast<GameImageFit>(std::clamp(shape.fit, 0, 2)),
                                      shape.edge * k, shape.frame);
                break;
            case Kind::game_map:
                if (p.size() >= 3) (void)draw_game_map(draw, at(p[0]), at(p[1]), p[2][0], p[2][2], shape.radius, shape.turn, style.colour);
                break;
            case Kind::gradient:
                if (shape.colours.size() == 4)
                    draw->AddRectFilledMultiColor(at(p[0]), at(p[1]), shape.colours[0], shape.colours[1], shape.colours[2], shape.colours[3]);
                break;
            case Kind::skeleton: {
                if (shape.colours.size() != skater_body::count) break;
                std::array<ImU32, skater_body::count> paint{};
                std::copy(shape.colours.begin(), shape.colours.end(), paint.begin());
                draw_xray(draw, paint, static_cast<float>(style.colour >> IM_COL32_A_SHIFT & 0xff) / 255.0f);
                break;
            }
            case Kind::rough_rect: skate_theme::rough_rect(draw, at(p[0]), at(p[1]), style.colour, shape.seed, shape.radius * k); break;
            case Kind::scribble: skate_theme::scribble(draw, at(p[0]), at(p[1]), shape.seed, shape.radius * k); break;
            case Kind::halftone: theme::halftone(draw, at(p[0]), shape.columns, shape.rows, style.colour); break;
            case Kind::clip:
                if (clips >= 16) break;
                draw->PushClipRect(at(p[0]), at(p[1]), true);
                ++clips;
                break;
            case Kind::unclip:
                if (clips > 0) {
                    draw->PopClipRect();
                    --clips;
                }
                break;
            }
        }
        for (; clips > 0; --clips) draw->PopClipRect();
        if (on_surface) {draw->PopClipRect();draw->PopTextureID();}
    }
    detail::own_fonts_end(); // (the glyphs this frame's texts lacked are asked for)
    // Who is over the screen, on top of anything a plugin draws (they draw behind the overlay's own
    // windows), so a player knows which mod it is and how to stop it.
    if (!covering.empty()) {
        std::string names;
        for (const auto& name : covering) names += (names.empty() ? "" : ", ") + name;
        const auto line = "Plugin " + names + " is drawing over your screen. Ctrl+Shift+End switches plugins off; "
                          "you can hide this notice for a plugin you trust in its details on PLUGINS.";
        auto* top = ImGui::GetForegroundDrawList();
        auto* font = fonts[1];
        const float size = 18.0f * native_scale, pad = 8.0f * native_scale;
        const auto extent = font->CalcTextSizeA(size, FLT_MAX, 0, line.c_str());
        const ImVec2 min(16.0f * native_scale, native_display.y - 16.0f * native_scale - extent.y - pad * 2), max(min.x + extent.x + pad * 2, native_display.y - 16.0f * native_scale);
        top->AddRectFilled(min, max, IM_COL32(0, 0, 0, 220), 4.0f * native_scale);
        top->AddText(font, size, ImVec2(min.x + pad, min.y + pad), IM_COL32(255, 255, 255, 255), line.c_str());
    }
}
void render_viewmodel_surface(const viewmodel::Target& target) {
    auto* list=surface_draw().get();if (!list || list->VtxBuffer.empty()) return;
    ImDrawData data;data.Valid=true;data.DisplayPos=ImVec2(0,0);
    data.DisplaySize=ImVec2(static_cast<float>(viewmodel::display_width),static_cast<float>(viewmodel::display_height));
    data.FramebufferScale=ImVec2(1,1);data.AddDrawList(list);
    D3D12_RESOURCE_BARRIER barrier{};barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition={target.buffer,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_RENDER_TARGET};
    target.commands->ResourceBarrier(1,&barrier);target.commands->OMSetRenderTargets(1,&target.rtv,FALSE,nullptr);
    // The source texture is SDR even when the spectator uses HDR output.
    ImGui_ImplDX12_RenderSurfaceDrawData(&data,target.commands);
    std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter);target.commands->ResourceBarrier(1,&barrier);
}
}
