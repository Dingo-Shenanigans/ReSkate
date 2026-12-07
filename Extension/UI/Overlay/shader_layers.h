#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <string_view>
#include <vector>

// The rules for the plugins' shaders on at once (screen_shader.cpp, world_shader.cpp), each a layer: the order they are
// drawn in, how the world shaders' data share the upload buffer, and their GPU time together. Kept apart so they can be
// tested without a GPU.
namespace dingosdk::screen_shader::detail {
// Lowest `layer` first (under the others), and of the same layer the one turned on first (`arrival`).
template <class Layer>
void order_layers(std::vector<Layer>& layers) {
    std::stable_sort(layers.begin(), layers.end(), [](const Layer& x, const Layer& y) { return x.layer != y.layer ? x.layer < y.layer : x.arrival < y.arrival; });
}
// The player's order (Settings > Performance > SHADERS: plugins by id, first under the others), over the mods' own: the
// layers of the plugins named take the places those layers had among the rest, in the player's order; the others stay
// where order_layers put them. Call after order_layers.
template <class Layer>
void apply_player_order(std::vector<Layer>& layers, const std::vector<std::string>& order) {
    if (order.empty()) return;
    const auto rank = [&](const Layer& l) { return static_cast<std::size_t>(std::find(order.begin(), order.end(), l.owner) - order.begin()); };
    std::vector<std::size_t> places;
    std::vector<Layer> named;
    for (std::size_t i = 0; i < layers.size(); ++i)
        if (rank(layers[i]) < order.size()) places.push_back(i), named.push_back(std::move(layers[i]));
    std::stable_sort(named.begin(), named.end(), [&](const Layer& x, const Layer& y) { return rank(x) < rank(y); });
    for (std::size_t i = 0; i < places.size(); ++i) layers[places[i]] = std::move(named[i]);
}
// Whether `owner` is among `owners` (the player's shaders turned off).
inline bool listed(const std::vector<std::string>& owners, std::string_view owner) {
    return std::find(owners.begin(), owners.end(), owner) != owners.end();
}
// A world shader's room for its data in the upload buffer: its data_most in whole steps of 256 bytes (where a shader's
// view of it starts).
constexpr std::size_t data_room(std::size_t data_most) { return (data_most + 255) / 256 * 256; }
// The room the others' data takes (every layer's but `owner`'s), with `data_most` asked for by `owner`: whether it fits in
// `pool` bytes, and how much the others leave.
struct Fit {
    bool fits{};
    std::size_t left{}; // bytes the others leave
};
// A layer `gone` says is refused (it is never drawn again this run) takes no room.
template <class Layer, class Gone>
Fit data_fits(const std::vector<Layer>& layers, std::string_view owner, std::size_t data_most, std::size_t pool, Gone gone) {
    std::size_t taken = 0;
    for (const auto& other : layers)
        if (other.owner != owner && !gone(other)) taken += data_room(other.data_most);
    const std::size_t left = taken < pool ? pool - taken : 0;
    return {data_room(data_most) <= left, left};
}
template <class Layer>
Fit data_fits(const std::vector<Layer>& layers, std::string_view owner, std::size_t data_most, std::size_t pool) {
    return data_fits(layers, owner, data_most, pool, [](const Layer&) { return false; });
}

// The layers' GPU time together, against a budget for all of them (world_together_ms, screen_together_ms): each one has
// its own budget too, but four each just under it would still take the frame. Over a stretch of frames, each frame's
// time by program is added up; at the stretch's end, when the average frame took more than `most`, the program that took
// the most of it is the one to turn off (the others go on).
struct Together {
    double ms{};
    unsigned frames{};
    std::vector<std::pair<std::uint64_t, double>> by_program; // program key, its ms in this stretch
    struct Over {
        std::uint64_t program{};
        double average{}; // the layers' ms a frame together
        double share{};   // that program's ms a frame
    };
    // One frame's times, as (program, ms). At the end of a stretch of `stretch` frames, the program to turn off, if any.
    std::optional<Over> add(const std::vector<std::pair<std::uint64_t, double>>& frame, unsigned stretch, double most) {
        for (const auto& [program, time] : frame) {
            ms += time;
            const auto found = std::find_if(by_program.begin(), by_program.end(), [&](const auto& p) { return p.first == program; });
            if (found == by_program.end()) by_program.emplace_back(program, time);
            else found->second += time;
        }
        if (++frames < stretch) return std::nullopt;
        std::optional<Over> over;
        const double average = ms / frames;
        if (average > most && !by_program.empty()) {
            const auto worst = std::max_element(by_program.begin(), by_program.end(), [](const auto& x, const auto& y) { return x.second < y.second; });
            over = Over{worst->first, average, worst->second / frames};
        }
        ms = 0, frames = 0, by_program.clear();
        return over;
    }
};
} // namespace dingosdk::screen_shader::detail
