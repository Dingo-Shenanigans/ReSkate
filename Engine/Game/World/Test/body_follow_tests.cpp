#include "Engine/Game/World/body_follow.h"
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>

using namespace dingosdk::body_follow;
namespace owned_body = dingosdk::owned_body;
namespace {
unsigned checks{};
void check(bool value, const char* why) { ++checks; if (!value) throw std::runtime_error(why); }

// These are our constructed values, not captured native target data.
constexpr std::array<std::uint8_t, 12> transform_xyz_lanes{0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14};
constexpr std::array<std::uint8_t, 4> transform_fourth_lanes{3, 7, 11, 15};
constexpr std::array<std::uint32_t, 3> transform_invalid_xyz{0x7FC12345U, 0x7F800000U, 0xFF800000U};
constexpr std::array<std::uint32_t, 4> transform_fourth_patterns{0x7FC01234U, 0x7F800000U, 0xFF800000U, 0xFFC05678U};
constexpr std::array<float, 16> transform_supplied{1, 0, 0, 17, 0, 1, 0, 19, 0, 0, 1, 23, 5, 6, 7, 29};
using TransformBits = std::array<std::uint32_t, 16>;

void supplied_xyz_finiteness() {
    check(first_nonfinite_xyz(transform_supplied) == no_failed_lane, "finite supplied XYZ has no failed lane");
    auto isolated = transform_supplied;
    isolated[15] = std::bit_cast<float>(transform_invalid_xyz[0]);
    check(first_nonfinite_xyz(isolated) == no_failed_lane, "isolated lane-15 NaN is outside the XYZ scan");
    for (const auto lane : transform_xyz_lanes)
        for (const auto invalid : transform_invalid_xyz) {
            auto value = transform_supplied;
            for (std::size_t index = 0; index < transform_fourth_lanes.size(); ++index)
                value[transform_fourth_lanes[index]] = std::bit_cast<float>(transform_fourth_patterns[index]);
            value[lane] = std::bit_cast<float>(invalid);
            const auto before = std::bit_cast<TransformBits>(value);
            check(first_nonfinite_xyz(value) == lane, "each nonfinite XYZ class reports its actual first lane despite earlier fourth words");
            check(std::bit_cast<TransformBits>(value) == before, "supplied XYZ scan never changes source bits");
        }
    auto ordered = transform_supplied;
    ordered[2] = std::bit_cast<float>(transform_invalid_xyz[1]);
    ordered[3] = std::bit_cast<float>(transform_invalid_xyz[0]);
    ordered[4] = std::bit_cast<float>(transform_invalid_xyz[2]);
    check(first_nonfinite_xyz(ordered) == 2, "first XYZ failure precedes both a fourth word and the next row");
    ordered[2] = transform_supplied[2];
    check(first_nonfinite_xyz(ordered) == 4, "a nonfinite fourth word cannot hide the next XYZ failure");
    ordered[4] = transform_supplied[4];
    check(first_nonfinite_xyz(ordered) == no_failed_lane, "remaining fourth-word NaN does not refuse valid XYZ");
}

void target_preserves_fourth_words() {
    owned_body::Sample sample;
    sample.position = {20, 30, 40};
    const auto q = std::sqrt(.5f);
    sample.rotation = {0, q, 0, q};
    const owned_body::Vec offset{1, 2, 3};
    const owned_body::Quaternion root{q, 0, 0, q};
    // Body yaw +90 maps the COM-relative offset to (3,2,-1). Composing
    // root roll +90 maps basis X to -Z, Y to X, and Z to -Y.
    const std::array<float, 12> expected{0, 0, -1, 1, 0, 0, 0, -1, 0, 23, 32, 39};
    const std::array<std::uint32_t, 4> finite_markers{0x80000000U, 0x3F800000U, 0xC0600000U, 0x00000000U};
    for (std::size_t variant = 0; variant < 6; ++variant) {
        auto target = transform_supplied;
        if (variant == 0) target[15] = std::bit_cast<float>(transform_invalid_xyz[0]);
        else for (std::size_t index = 0; index < transform_fourth_lanes.size(); ++index) {
            const auto bits = variant == 5 ? finite_markers[index] :
                transform_fourth_patterns[(index + variant - 1) % transform_fourth_patterns.size()];
            target[transform_fourth_lanes[index]] = std::bit_cast<float>(bits);
        }
        const auto before = std::bit_cast<TransformBits>(target);
        check(first_nonfinite_xyz(target) == no_failed_lane, "all constructed fourth-word variants admit finite XYZ");
        check(transform(sample, offset, root, target), "actual pure target builder accepts the full-orientation COM oracle");
        for (std::size_t index = 0; index < transform_xyz_lanes.size(); ++index) {
            const auto value = target[transform_xyz_lanes[index]];
            check(std::isfinite(value) && std::abs(value - expected[index]) < .00002f,
                "all twelve output XYZ values match the independent geometric oracle");
        }
        const auto after = std::bit_cast<TransformBits>(target);
        for (const auto lane : transform_fourth_lanes)
            check(after[lane] == before[lane], "target building preserves every fourth word bit for bit, including NaN payloads and signed zero");
    }
}

// A refused transform leaves the whole target as it was, so a skipped step writes nothing.
void transform_refuses_bad_inputs_without_writing() {
    owned_body::Sample sample;
    sample.position = {1, 2, 3};
    sample.rotation = {0, 0, 0, 1};
    const owned_body::Quaternion identity{0, 0, 0, 1};
    const auto refused = [](const owned_body::Sample& s, const owned_body::Vec& offset, const owned_body::Quaternion& root) {
        auto target = transform_supplied;
        const auto before = std::bit_cast<TransformBits>(target);
        return !transform(s, offset, root, target) && std::bit_cast<TransformBits>(target) == before;
    };
    check(refused(sample, {10.01f, 0, 0}, identity), "an offset past 10 m is refused");
    check(refused(sample, {0, std::numeric_limits<float>::quiet_NaN(), 0}, identity), "a NaN offset is refused");
    check(refused(sample, {0, 0, 0}, {0, 0, 0, .5f}), "a non-unit root is refused");
    auto bad = sample;
    bad.rotation = {0, 0, 0, 2};
    check(refused(bad, {0, 0, 0}, identity), "a non-unit body rotation is refused");
    bad = sample;
    bad.position[1] = std::numeric_limits<float>::infinity();
    check(refused(bad, {0, 0, 0}, identity), "a non-finite body position is refused");
    bad = sample;
    bad.position[0] = 100000;
    check(refused(bad, {5, 0, 0}, identity), "a target position past the world bound is refused");
}

// The plain identity case and a yaw: the root sits at the body's position plus the offset turned
// by the body, and the basis is the body's rotation composed with the root's.
void rotation_cases() {
    owned_body::Sample sample;
    sample.position = {10, 20, 30};
    sample.rotation = {0, 0, 0, 1};
    auto target = transform_supplied;
    check(transform(sample, {1, 2, 3}, {0, 0, 0, 1}, target), "identity follow accepted");
    const std::array<float, 12> identity{1, 0, 0, 0, 1, 0, 0, 0, 1, 11, 22, 33};
    for (std::size_t index = 0; index < transform_xyz_lanes.size(); ++index)
        check(std::abs(target[transform_xyz_lanes[index]] - identity[index]) < .00002f, "identity follow adds the offset and keeps the basis");

    const auto q = std::sqrt(.5f);
    sample.rotation = {0, q, 0, q};
    target = transform_supplied;
    check(transform(sample, {1, 0, 0}, {0, 0, 0, 1}, target), "yawed follow accepted");
    // Yaw +90 about Y: X goes to -Z, Z goes to X.
    const std::array<float, 12> yawed{0, 0, -1, 0, 1, 0, 1, 0, 0, 10, 20, 29};
    for (std::size_t index = 0; index < transform_xyz_lanes.size(); ++index)
        check(std::abs(target[transform_xyz_lanes[index]] - yawed[index]) < .00002f, "the body's yaw turns the offset and the basis");

    const owned_body::Quaternion yaw{0, q, 0, q}, back{0, -q, 0, q};
    const auto composed = product(yaw, back);
    check(std::abs(composed[0]) < 1e-6f && std::abs(composed[1]) < 1e-6f && std::abs(composed[2]) < 1e-6f &&
        std::abs(composed[3] - 1) < 1e-6f, "a rotation composed with its inverse is the identity");
    const auto turned = rotate(yaw, {0, 0, 1});
    check(std::abs(turned[0] - 1) < 1e-6f && std::abs(turned[1]) < 1e-6f && std::abs(turned[2]) < 1e-6f, "yaw +90 turns Z to X");
}

void attachments_are_bounded() {
    Attachment a;
    check(valid(a), "the default attachment is valid");
    a.offset_from_com = {10, -10, 10};
    check(valid(a), "an offset of exactly 10 m on every axis is accepted");
    a.offset_from_com = {0, 10.01f, 0};
    check(!valid(a), "an offset of 10.01 m is refused");
    a.offset_from_com = {0, 0, -10.01f};
    check(!valid(a), "a negative offset of 10.01 m is refused");
    a.offset_from_com = {std::numeric_limits<float>::quiet_NaN(), 0, 0};
    check(!valid(a), "a NaN offset is refused");
    a.offset_from_com = {0, std::numeric_limits<float>::infinity(), 0};
    check(!valid(a), "an infinite offset is refused");
    a = {};
    a.root_in_body = {0, 0, 0, .5f};
    check(!valid(a), "a non-unit root is refused");
    a.root_in_body = {0, 0, 0, 1.001f};
    check(!valid(a), "a root off unit by more than 1e-4 is refused");
    a.root_in_body = {0, 0, 0, 1.00004f};
    check(valid(a), "a root within 1e-4 of unit is accepted");
    a.root_in_body = {0, 0, 0, std::numeric_limits<float>::quiet_NaN()};
    check(!valid(a), "a NaN root is refused");
    a.root_in_body = {0, 0, 0, 0};
    check(!valid(a), "a zero root is refused");
    const Attachment same{}, other{{1, 0, 0}, {0, 0, 0, 1}};
    check(same == Attachment{} && !(same == other), "attachments compare by value");
}

void leases_only_grow() {
    std::uint64_t deadline{};
    check(extend(deadline, 1000) && deadline == 1000 + lease_ms, "a first call grants lease_ms from now");
    check(extend(deadline, 900) && deadline == 1000 + lease_ms, "an earlier clock never shortens the lease");
    check(extend(deadline, 1000) && deadline == 1000 + lease_ms, "the same clock keeps the lease");
    check(extend(deadline, 1200) && deadline == 1200 + lease_ms, "a later call moves the deadline to now plus lease_ms");
    deadline = 5000;
    check(extend(deadline, 1000) && deadline == 5000, "a deadline already past now plus lease_ms stays");
    constexpr auto last = std::numeric_limits<std::uint64_t>::max() - lease_ms;
    deadline = 7;
    check(extend(deadline, last) && deadline == std::numeric_limits<std::uint64_t>::max(), "the last clock that fits is accepted");
    deadline = 7;
    check(!extend(deadline, last + 1) && deadline == 7, "a clock that would overflow is refused and the deadline kept");
    check(!extend(deadline, std::numeric_limits<std::uint64_t>::max()) && deadline == 7, "the clock's last value is refused");
}

void refusals_follow_their_order() {
    const Facts clear{true, true, true, true, true, true, true};
    check(refusal(clear) == Reason::none, "all facts true refuse nothing");
    check(refusal(Facts{}) == Reason::not_ready, "nothing known refuses as not ready");
    using Field = bool Facts::*;
    struct Case { Field field; Reason reason; };
    constexpr std::array<Case, 7> order{{
        {&Facts::ready, Reason::not_ready}, {&Facts::menu_known, Reason::not_ready}, {&Facts::focused, Reason::focus_lost},
        {&Facts::menu_closed, Reason::menu_open}, {&Facts::debug_clear, Reason::debug_control},
        {&Facts::no_teleport, Reason::teleporting}, {&Facts::on_foot, Reason::not_on_foot}}};
    for (const auto& single : order) {
        auto facts = clear;
        facts.*single.field = false;
        check(refusal(facts) == single.reason, "a single false fact gives its own reason");
    }
    for (std::size_t first = 0; first < order.size(); ++first)
        for (std::size_t later = first + 1; later < order.size(); ++later) {
            auto facts = clear;
            facts.*order[first].field = false;
            facts.*order[later].field = false;
            check(refusal(facts) == order[first].reason, "with two false facts the earlier one in the order wins");
        }
    static_assert(refusal(Facts{true, true, true, true, true, true, true}) == Reason::none);
    static_assert(refusal(Facts{true, true, true, true, true, false, false}) == Reason::teleporting);
}

void reason_names_are_stable() {
    const std::array<std::pair<Reason, std::string_view>, 10> names{{
        {Reason::none, ""}, {Reason::busy, "busy"}, {Reason::not_ready, "not_ready"}, {Reason::focus_lost, "focus_lost"},
        {Reason::menu_open, "menu_open"}, {Reason::debug_control, "debug_control"}, {Reason::teleporting, "teleporting"},
        {Reason::not_on_foot, "not_on_foot"}, {Reason::body_unavailable, "body_unavailable"}, {Reason::expired, "expired"}}};
    for (std::size_t index = 0; index < names.size(); ++index) {
        check(static_cast<std::size_t>(names[index].first) == index, "the reasons keep their order");
        check(std::string_view{name(names[index].first)} == names[index].second, "each reason has its own name");
    }
    static_assert(std::string_view{name(Reason::expired)} == "expired");
}
}
int main() {
    try {
        supplied_xyz_finiteness();
        target_preserves_fourth_words();
        transform_refuses_bad_inputs_without_writing();
        rotation_cases();
        attachments_are_bounded();
        leases_only_grow();
        refusals_follow_their_order();
        reason_names_are_stable();
        std::cout << "body follow tests passed: " << checks << " checks\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
