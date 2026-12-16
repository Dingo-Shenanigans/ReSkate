#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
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
// Which of the layers are drawn: at most `most`, their data's rooms (`room`: 0 for none) within `pool` bytes. One the
// player turned off, or refused (`live` false), takes no place. Those drawn last time (`placed` true) keep their places
// first, in the order of `layers`; the rest take what is left, in the same order. One that finds none waits (no room)
// and is drawn once a place is freed: a shader turned back on by the player, or let back after it was stopped for its
// time (allow_heavy), never takes the place of one drawn now. Each layer's place, by index.
template <class Layer, class Live, class Placed, class Room>
std::vector<bool> take_places(const std::vector<Layer>& layers, std::size_t most, std::size_t pool, Live live, Placed placed, Room room) {
    std::vector<bool> out(layers.size());
    std::size_t taking = 0, taken = 0;
    for (const bool first : {true, false})
        for (std::size_t i = 0; i < layers.size(); ++i) {
            if (!live(layers[i]) || static_cast<bool>(placed(layers[i])) != first) continue;
            if (taking < most && taken + room(layers[i]) <= pool) out[i] = true, ++taking, taken += room(layers[i]);
        }
    return out;
}

// A layer's own time on the GPU, and whether it is refused for it. Kept for its plugin and its program together: two
// plugins can ship the same file (name and content), and they share the compiled program, but each is timed and refused
// for its time as a layer of its own, so one too slow does not turn the other off, nor do their times add up (the review,
// 2026-12-08). A program that does not compile or that the driver refuses is refused for every plugin, as the program's.
// Kept for the run: a layer turned off and on again within a stretch is still averaged, and one refused stays refused
// (until the player stops refusing shaders for their time: allow_heavy).
struct Budget {
    std::string owner;
    std::uint64_t program{};
    std::uint64_t tag{}; // its own for the run (Budgets::of): its frames' times are matched to it by this, and Together's
    double ms{};
    unsigned frames{};
    unsigned long_frames{}; // its frames over the frame's most in this stretch
    unsigned over_windows{};
    bool refused{};
    std::string why;
    struct Verdict {
        std::optional<double> average; // at the end of the stretch, or at the requested reporting interval
        bool over{};                   // too many consecutive averages over the budget
        bool too_long{};               // `long_most` frames over `frame_most` in this stretch
    };
    // Check the average over consecutive windows of `stretch` frames. Count any frames over `frame_most` separately.
    Verdict add(double time, unsigned stretch, double most, double frame_most, unsigned long_most, unsigned report_every = 0,
                unsigned windows_required = 1) {
        Verdict verdict;
        if (time > frame_most) {
            verdict.too_long = ++long_frames >= long_most;
            return verdict;
        }
        ms += time;
        if (++frames >= stretch) {
            verdict.average = ms / frames;
            over_windows = *verdict.average > most ? std::min(over_windows + 1, windows_required) : 0;
            verdict.over = over_windows >= windows_required;
            ms = 0, frames = 0, long_frames = 0;
        } else if (report_every && frames % report_every == 0) {
            verdict.average = ms / frames;
        }
        return verdict;
    }
    void restart() { ms = 0, frames = 0, long_frames = 0, over_windows = 0; }
};
// Every layer's budget this run, by plugin and program.
class Budgets {
public:
    // The budget of `owner`'s layer with `program`: the one it had, if it had one this run.
    Budget& of(std::string_view owner, std::uint64_t program) {
        for (auto& [tag, budget] : by_tag)
            if (budget.program == program && budget.owner == owner) return budget;
        auto& budget = by_tag[++counter];
        budget.owner = std::string(owner);
        budget.program = program;
        budget.tag = counter;
        return budget;
    }
    Budget* find(std::uint64_t tag) {
        const auto found = by_tag.find(tag);
        return found == by_tag.end() ? nullptr : &found->second;
    }
    const Budget* find(std::uint64_t tag) const {
        const auto found = by_tag.find(tag);
        return found == by_tag.end() ? nullptr : &found->second;
    }
    template <class Each>
    void each(Each each) {
        for (auto& [tag, budget] : by_tag) each(budget);
    }

private:
    std::map<std::uint64_t, Budget> by_tag;
    std::uint64_t counter{};
};

// The layers' GPU time together, against a budget for all of them (world_together_ms, screen_together_ms): each one has
// its own budget too, but four each just under it would still take the frame. Over a stretch of frames, each frame's
// time by layer (its Budget::tag) is added up; at the stretch's end, when the average frame took more than `most`, the
// layer that took the most of it is the one to turn off (the others go on, those with the same program too).
struct Together {
    double ms{};
    unsigned frames{};
    std::vector<std::pair<std::uint64_t, double>> by_layer; // layer, its ms in this stretch
    struct Over {
        std::uint64_t layer{};
        double average{}; // the layers' ms a frame together
        double share{};   // that layer's ms a frame
    };
    // One frame's times, as (layer, ms). At the end of a stretch of `stretch` frames, the layer to turn off, if any.
    std::optional<Over> add(const std::vector<std::pair<std::uint64_t, double>>& frame, unsigned stretch, double most) {
        for (const auto& [layer, time] : frame) {
            ms += time;
            const auto found = std::find_if(by_layer.begin(), by_layer.end(), [&](const auto& p) { return p.first == layer; });
            if (found == by_layer.end()) by_layer.emplace_back(layer, time);
            else found->second += time;
        }
        if (++frames < stretch) return std::nullopt;
        std::optional<Over> over;
        const double average = ms / frames;
        if (average > most && !by_layer.empty()) {
            const auto worst = std::max_element(by_layer.begin(), by_layer.end(), [](const auto& x, const auto& y) { return x.second < y.second; });
            over = Over{worst->first, average, worst->second / frames};
        }
        ms = 0, frames = 0, by_layer.clear();
        return over;
    }
};
} // namespace dingosdk::screen_shader::detail
