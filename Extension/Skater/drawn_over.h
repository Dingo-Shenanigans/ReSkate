#pragma once
#include <cstdint>
#include <cstring>
#include <optional>
#include <type_traits>

// Something written over the game's pose for one render, to be put back once the renderer has copied it: what was there, what
// was written, and where. Taken once, by whichever comes first: that render drawn, or the skater's next render starting (when
// this one never was drawn). No game memory is touched here; the caller reads and writes it (skater_animation.cpp).
namespace dingosdk::skater_animation {
template <class Bone> class DrawnOver {
    static_assert(std::is_trivially_copyable_v<Bone>);

public:
    struct Written {
        std::uintptr_t at{}; // the bone's address
        Bone game{}, drawn{};
        // Whether `now`, read at `address`, is still what was written: the game has not set the bone since.
        bool still_there(std::uintptr_t address, const Bone& now) const noexcept {
            return address == at && std::memcmp(&now, &drawn, sizeof(Bone)) == 0;
        }
    };
    void wrote(std::uintptr_t animation_interface, std::uintptr_t at, const Bone& game, const Bone& drawn) noexcept {
        owner_ = animation_interface;
        written_ = Written{at, game, drawn};
    }
    // What was written for `animation_interface` and not taken yet: none for another skater's, or a second time.
    std::optional<Written> take(std::uintptr_t animation_interface) noexcept {
        if (!written_ || animation_interface != owner_) return std::nullopt;
        const auto taken = written_;
        written_.reset();
        return taken;
    }

    // The same, left to be taken (what the game has under it, for a reader of the pose in between).
    const Written* held() const noexcept { return written_ ? &*written_ : nullptr; }

private:
    std::uintptr_t owner_{};
    std::optional<Written> written_;
};
} // namespace dingosdk::skater_animation
