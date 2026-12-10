#include "plugin_lights_ledger.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/light_tables.h"
#include <algorithm>
#include <cmath>
#include <format>

namespace dingosdk::plugin_lights {
namespace {
namespace lights = addr::light_tables;
bool same_colour(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept {
    return std::abs(a[0] - b[0]) < 1e-4f && std::abs(a[1] - b[1]) < 1e-4f && std::abs(a[2] - b[2]) < 1e-4f;
}
// Every number of the light finite (nothing else is handed to the renderer).
bool finite(const Light& w) noexcept {
    const auto all = [](const auto& values) { return std::all_of(values.begin(), values.end(), [](float v) { return std::isfinite(v); }); };
    return all(w.transform) && all(w.colour) && std::isfinite(w.lumens) && std::isfinite(w.range) && std::isfinite(w.beam) && std::isfinite(w.core);
}
} // namespace

Marks marks(const Light& was, const Light& now) noexcept {
    Marks m;
    if (!same_colour(now.colour, was.colour)) m.a |= lights::mark_colour;
    if (std::abs(now.lumens - was.lumens) > 0.01f) m.a |= lights::mark_intensity | lights::mark_unit;
    if (std::abs(now.range - was.range) > 1e-3f) m.a |= lights::mark_radius;
    if (std::abs(now.beam - was.beam) > 1e-3f || std::abs(now.core - was.core) > 1e-3f) m.a |= lights::mark_outer | lights::mark_inner;
    if (now.shadows != was.shadows) m.a |= lights::mark_cast_shadows, m.b |= lights::mark_b_shadows_on | lights::mark_b_shadow_near;
    return m;
}

std::size_t Ledger::shadowed() const noexcept {
    return static_cast<std::size_t>(std::count_if(made_.begin(), made_.end(), [](const auto& m) { return m.second.light.shadows; }));
}

void Ledger::destroy(Renderer& game, Now now, const Made& m) {
    if (now.renderer && current(m, now)) (void)game.destroy(now.renderer, m.id);
}

std::string Ledger::set(Renderer& game, Now now, std::string_view owner, std::string_view name, const std::optional<Light>& light) {
    const auto key = std::pair{std::string(owner), std::string(name)};
    auto found = made_.find(key);
    if (!light) {
        if (found != made_.end()) {
            destroy(game, now, found->second);
            made_.erase(found);
        }
        return {};
    }
    if (!finite(*light)) return "a light's numbers are finite";
    if (lifetime_.blocked()) return "lights are made only while a level is active";
    if (!now.renderer) return "the game has no light renderer now (no level)";
    if (found != made_.end() && !current(found->second, now)) {
        made_.erase(found); // made in a renderer, or a level, that is gone
        found = made_.end();
    }
    if (failures_ >= most_failures) return std::format("the game's renderer failed {} times: no light is made, changed or moved any more", most_failures);
    if (found == made_.end()) {
        std::size_t own = 0;
        for (const auto& [k, m] : made_) own += k.first == owner;
        if (own >= most_each) return std::format("a plugin has at most {} lights", most_each);
        if (made_.size() >= most_lights) return std::format("plugins have at most {} lights together", most_lights);
        if (light->shadows && shadowed() >= most_shadowed) return std::format("at most {} lights cast shadows at once", most_shadowed);
        const auto id = game.make(now.renderer, *light);
        if (!id || (id >> 29) != lights::kind_pbr_spot) {
            ++failures_;
            // A light of another kind may have been made all the same: it is taken away again, not left behind.
            if (id) (void)game.destroy(now.renderer, id);
            game.warn(std::format("the renderer would not make {}'s light {} (0x{:08x}).", owner, name, id));
            return "the game's renderer would not make it";
        }
        made_.emplace(key, Made{now.renderer, now.level, id, *light});
        return {};
    }
    // Changed: only what changed, marked, and the renderer asked nothing when nothing did (a light that follows the
    // camera is set every frame); moved where it moved. A failure is said, and counted.
    auto& m = found->second;
    if (light->shadows && !m.light.shadows && shadowed() >= most_shadowed) return std::format("at most {} lights cast shadows at once", most_shadowed);
    if (const auto marked = marks(m.light, *light)) {
        if (!game.change(now.renderer, m.id, *light, marked)) {
            ++failures_;
            return "the game's renderer would not change it";
        }
        const auto transform = m.light.transform;
        m.light = *light;
        m.light.transform = transform;
    }
    if (light->transform != m.light.transform) {
        if (!game.move(now.renderer, m.id, light->transform)) {
            ++failures_;
            return "the game's renderer would not move it";
        }
        m.light.transform = light->transform;
    }
    return {};
}

std::size_t Ledger::clear(Renderer& game, Now now, std::string_view owner) {
    std::size_t taken = 0;
    for (auto it = made_.begin(); it != made_.end();) {
        if (it->first.first == owner) {
            destroy(game, now, it->second);
            it = made_.erase(it);
            ++taken;
        } else {
            ++it;
        }
    }
    return taken;
}

std::size_t Ledger::before_transition(Renderer& game, Now now, unsigned next) {
    if (!lifetime_.before_transition(next)) return 0;
    const auto taken = made_.size();
    for (const auto& [key, m] : made_) destroy(game, now, m);
    made_.clear();
    return taken;
}

std::size_t Ledger::forget(Now now) {
    return std::erase_if(made_, [&](const auto& m) { return !current(m.second, now); });
}
} // namespace dingosdk::plugin_lights
