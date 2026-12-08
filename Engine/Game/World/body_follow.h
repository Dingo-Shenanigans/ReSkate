#pragma once
#include "Engine/Game/World/owned_body.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

// The policy for carrying the local skater with an owned body: the attachment's bounds, the
// lease, the order of the refusals, and the skater's target built from the body's sample. The
// offset is the skater root's point relative to the body's centre of mass, in body coordinates,
// so it does not depend on where the shapes were authored. The target keeps the fourth word of
// each row the game supplied, because only the XYZ lanes are ours to write. No game address or
// Build header is part of this: it is plain arithmetic and builds on Linux too.
namespace dingosdk::body_follow {
inline constexpr std::uint8_t no_failed_lane = 16;

// Fourth words are preserved data, outside the XYZ finiteness contract.
inline std::uint8_t first_nonfinite_xyz(const std::array<float, 16>& value) noexcept {
    for (std::size_t row = 0; row < 4; ++row)
        for (std::size_t component = 0; component < 3; ++component) {
            const auto lane = row * 4 + component;
            if (!std::isfinite(value[lane])) return static_cast<std::uint8_t>(lane);
        }
    return no_failed_lane;
}

inline bool unit(const owned_body::Quaternion& value) noexcept {
    double norm{};
    for (const auto component : value) {
        if (!std::isfinite(component)) return false;
        norm += static_cast<double>(component) * component;
    }
    return std::abs(norm - 1.0) <= .0001;
}
inline owned_body::Quaternion product(const owned_body::Quaternion& left, const owned_body::Quaternion& right) noexcept {
    return {left[3]*right[0] + left[0]*right[3] + left[1]*right[2] - left[2]*right[1],
        left[3]*right[1] - left[0]*right[2] + left[1]*right[3] + left[2]*right[0],
        left[3]*right[2] + left[0]*right[1] - left[1]*right[0] + left[2]*right[3],
        left[3]*right[3] - left[0]*right[0] - left[1]*right[1] - left[2]*right[2]};
}
inline owned_body::Vec rotate(const owned_body::Quaternion& q, const owned_body::Vec& value) noexcept {
    const owned_body::Vec twice{2*(q[1]*value[2] - q[2]*value[1]),
        2*(q[2]*value[0] - q[0]*value[2]), 2*(q[0]*value[1] - q[1]*value[0])};
    return {value[0] + q[3]*twice[0] + q[1]*twice[2] - q[2]*twice[1],
        value[1] + q[3]*twice[1] + q[2]*twice[0] - q[0]*twice[2],
        value[2] + q[3]*twice[2] + q[0]*twice[1] - q[1]*twice[0]};
}
inline bool transform(const owned_body::Sample& sample, const owned_body::Vec& offset_from_com,
    const owned_body::Quaternion& root_in_body, std::array<float, 16>& target) noexcept {
    if (!owned_body::finite(offset_from_com, 10) || !owned_body::finite(sample.position, 100000) ||
        !unit(sample.rotation) || !unit(root_in_body)) return false;
    const auto rotation = product(sample.rotation, root_in_body);
    if (!unit(rotation)) return false;
    // The point is COM-relative in BODY coordinates. Alignment affects the
    // root basis, not the COM-relative point. No authored-origin assumption.
    const auto offset = rotate(sample.rotation, offset_from_com);
    owned_body::Vec position{};
    for (unsigned axis = 0; axis < 3; ++axis) position[axis] = sample.position[axis] + offset[axis];
    if (!owned_body::finite(position, 100000)) return false;
    for (unsigned axis = 0; axis < 3; ++axis) {
        owned_body::Vec unit_axis{}; unit_axis[axis] = 1;
        const auto column = rotate(rotation, unit_axis);
        for (unsigned component = 0; component < 3; ++component) target[axis*4 + component] = column[component];
        target[12 + axis] = position[axis];
    }
    // The stock target's homogeneous/padding words 3,7,11,15 remain exact.
    return true;
}

// Where the skater's root sits on the body. valid() bounds the attachment with the same 10 m and
// unit checks transform() makes; the Lua binding also normalises root_in_body, so its product with
// the body's rotation stays unit.
struct Attachment {
    owned_body::Vec offset_from_com{};
    owned_body::Quaternion root_in_body{0, 0, 0, 1};
    bool operator==(const Attachment&) const = default;
};
inline bool valid(const Attachment& value) noexcept {
    return owned_body::finite(value.offset_from_com, 10) && unit(value.root_in_body);
}

// A follow lasts this long after each accepted call. A plugin that stops calling, or stops
// running, lets the skater go within half a second without having to clean up.
inline constexpr std::uint64_t lease_ms = 500;
// A renewal only ever moves the deadline later: an early call must not cut short a window an
// earlier call already granted. A clock this close to its end is refused rather than wrapped.
inline bool extend(std::uint64_t& deadline, std::uint64_t now) noexcept {
    if (now > std::numeric_limits<std::uint64_t>::max() - lease_ms) return false;
    deadline = std::max(deadline, now + lease_ms);
    return true;
}

// Why a follow was refused or ended. The names are what a plugin reads, so they stay stable.
enum class Reason : std::uint8_t {
    none, busy, not_ready, focus_lost, menu_open, debug_control, teleporting, not_on_foot, body_unavailable, expired
};
constexpr const char* name(Reason value) noexcept {
    switch (value) {
    case Reason::none: return "";
    case Reason::busy: return "busy";
    case Reason::not_ready: return "not_ready";
    case Reason::focus_lost: return "focus_lost";
    case Reason::menu_open: return "menu_open";
    case Reason::debug_control: return "debug_control";
    case Reason::teleporting: return "teleporting";
    case Reason::not_on_foot: return "not_on_foot";
    case Reason::body_unavailable: return "body_unavailable";
    case Reason::expired: return "expired";
    }
    return "not_ready";
}

// What the client thread knows about the local skater and the game at one moment. Every fact
// defaults to false: a state that is not known never counts as clear.
struct Facts { bool ready{}, menu_known{}, focused{}, menu_closed{}, debug_clear{}, no_teleport{}, on_foot{}; };
// The first fact that does not hold names the refusal. Readiness and a known menu state come
// first, because the facts after them mean nothing without them.
constexpr Reason refusal(const Facts& facts) noexcept {
    if (!facts.ready || !facts.menu_known) return Reason::not_ready;
    if (!facts.focused) return Reason::focus_lost;
    if (!facts.menu_closed) return Reason::menu_open;
    if (!facts.debug_clear) return Reason::debug_control;
    if (!facts.no_teleport) return Reason::teleporting;
    if (!facts.on_foot) return Reason::not_on_foot;
    return Reason::none;
}
} // namespace dingosdk::body_follow
