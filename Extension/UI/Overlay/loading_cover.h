#pragma once
#include <optional>
#include <string>

// The loading screen over a black screen of the game's that stays up while models load
// (Extension/World/load_wait_limit.h, covered). In a header of its own, as only the client tick says it and only the
// overlay's frame draws it.
namespace dingosdk::overlay {
// The map (empty when it is not known), how many other players' skaters are in it, and the share of the models loaded, 0 to
// 1, or no number when it is not known.
struct LoadingCover {
    std::string map;
    int skaters{};
    float models{};
};
// Drawn from the call that says it until the next; nothing else takes it down. It fades in and out. Any thread.
void set_loading_cover(std::optional<LoadingCover> cover) noexcept;
}
namespace dingosdk::overlay::detail {
// Polled every presented frame. Render thread.
bool loading_cover_pending();
void draw_loading_cover();
}
