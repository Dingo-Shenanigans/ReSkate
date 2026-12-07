#pragma once
#include <string>
#include <string_view>
#include <vector>

// The player's say over the plugins' shaders (Settings > Performance > SHADERS), world and screen apart: the ones they
// turned off, and the order they put them in over the mods' own `layer`s. Kept by plugin id in the user data folder
// (shader_choices.txt), and given to world_shader / screen_shader (set_choices) as it is loaded and as it changes.
namespace dingosdk::shader_choices {
enum class Kind { world, screen };
struct Choices {
    std::vector<std::string> order; // plugin ids, first drawn under the others; empty: the mods' own order
    std::vector<std::string> off;   // plugin ids whose shader is not drawn
};
// Reads the file once and gives it to the shaders (later calls do nothing). Call outside the shaders' locks.
void load() noexcept;
Choices get(Kind kind) noexcept;
void set_off(Kind kind, std::string_view plugin, bool off) noexcept;
void set_order(Kind kind, std::vector<std::string> order) noexcept;
// Back to the mods' own order, and none turned off.
void reset(Kind kind) noexcept;
// Whether a shader that takes too long on the GPU is stopped (its own budget, and all of a kind's together): on unless
// the player turned it off. Off, none is stopped for its GPU time, and those already stopped for it come back; one that
// does not compile or that the driver refuses is still refused. Kept with the rest. Cheap, any thread, under any lock.
bool stop_heavy() noexcept;
void set_stop_heavy(bool stop) noexcept;
} // namespace dingosdk::shader_choices
