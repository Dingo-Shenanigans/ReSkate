#pragma once
#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

// The rules for the plugins' shaders on at once (screen_shader.cpp, world_shader.cpp), each a layer: the order they are
// drawn in, and how the world shaders' data share the upload buffer. Kept apart so they can be tested without a GPU.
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
template <class Layer>
Fit data_fits(const std::vector<Layer>& layers, std::string_view owner, std::size_t data_most, std::size_t pool) {
    std::size_t taken = 0;
    for (const auto& other : layers)
        if (other.owner != owner) taken += data_room(other.data_most);
    const std::size_t left = taken < pool ? pool - taken : 0;
    return {data_room(data_most) <= left, left};
}
} // namespace dingosdk::screen_shader::detail
