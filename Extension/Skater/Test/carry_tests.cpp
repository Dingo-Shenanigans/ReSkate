// Something carried apart from the game: held out in front of the chest when it points level, higher
// when it points up, turned the way it is aimed when worn on the hand, the other hand under it, the
// hips lowered with the feet kept where they were, the body turned, and a broken pose left alone; the
// twist, the hips left out, the other hand's grip and elbow, held in close, the head held, the look
// eased, which joints are said to be the legs', and options out of range kept finite.
#include "Extension/Skater/carry.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <vector>

using namespace dingosdk;
using namespace dingosdk::carry;
namespace {
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
float distance(const Vec3& a, const Vec3& b) {
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}
bool same_turn(const Quat& a, const Quat& b) { return std::abs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]) > 0.999f; }

// A skater standing, facing +Z (its right at -X), arms hanging out to the sides: upper arms 0.3 m,
// forearms 0.28 m, thighs and shins 0.45 m, the knees a little forward.
constexpr float upper_length = 0.3f, fore_length = 0.28f;
std::vector<Joint> standing() {
    std::vector<Joint> pose(395);
    pose[0].position = {4, 0, -2};
    pose[1].position = {0, 0.95f, 0};
    for (const std::size_t j : {42u, 43u, 44u, 45u}) pose[j].position = {0, 0.1f, 0};
    pose[101].position = {0, 0.1f, 0};
    pose[102].position = {0, 0.05f, 0};
    pose[103].position = {0, 0.1f, 0};
    for (const auto hand : {Hand::right, Hand::left}) {
        const auto joints = arm_reach::chain(hand);
        const float x = hand == Hand::right ? -1.0f : 1.0f;
        pose[joints[7]].position = {0.15f * x, 0, 0};
        pose[joints[8]].position = {0.05f * x, 0, 0};
        pose[joints[9]].position = {0, -upper_length, 0};
        pose[joints[10]].position = {0, -fore_length, 0};
    }
    for (const auto& leg : {right_leg, left_leg}) {
        const float x = leg[3] == 8 ? -1.0f : 1.0f;
        pose[leg[3]].position = {0.1f * x, 0, 0};
        pose[leg[4]].position = {0, -0.45f, 0.03f};
        pose[leg[5]].position = {0, -0.45f, -0.03f};
    }
    return pose;
}
std::array<Placed, 11> arm(const std::vector<Joint>& pose, Hand hand) {
    std::array<Placed, 11> w{};
    check(arm_reach::compose(pose, arm_reach::chain(hand), w), "The arm composes");
    return w;
}
Placed placed(const std::vector<Joint>& pose, std::span<const std::uint16_t> path) {
    std::array<Placed, 11> w{};
    check(arm_reach::compose(pose, path, w), "The joints compose");
    return w[path.size() - 1];
}
// Pointing at +Z, tipped up by `up` radians.
Quat aimed(float up) { return anim_studio::multiply(anim_studio::axis_angle({0, 1, 0}, std::numbers::pi_v<float>), anim_studio::axis_angle({1, 0, 0}, up)); }

void held_level_in_front_of_the_chest() {
    auto pose = standing();
    const Vec3 shoulder = arm(pose, Hand::right)[8].position;
    Goal goal;
    goal.front = {shoulder[0], shoulder[1], shoulder[2] + 2.0f}; // asked for far off: held where a person holds it
    goal.aim = aimed(0);
    goal.front_from_grip = {0, -0.143f, -0.248f};
    goal.worn = Grip{};
    const auto held = carry::carry(pose, goal);
    check(held.valid, "Carried");
    const auto w = arm(pose, Hand::right);
    check(held.front[2] - w[8].position[2] > 0.25f, "out in front of the shoulder");
    check(held.front[1] < w[8].position[1], "and below it");
    check(std::abs(distance(w[8].position, w[9].position) - upper_length) < 1e-4f, "The upper arm keeps its length");
    check(std::abs(distance(w[9].position, w[10].position) - fore_length) < 1e-4f, "and the forearm its length");
    check(same_turn(held.item.rotation, goal.aim), "Worn, it points the way it is aimed");
}

void aimed_up_it_comes_up() {
    auto level = standing(), up = standing();
    Goal goal;
    goal.front = {4, 1.4f, 0};
    goal.front_from_grip = {0, -0.143f, -0.248f};
    goal.aim = aimed(0);
    const auto low = carry::carry(level, goal);
    goal.aim = aimed(1.2f);
    const auto high = carry::carry(up, goal);
    check(low.valid && high.valid, "Carried both ways");
    check(high.front[1] > low.front[1] + 0.2f, "Aimed up, it is held higher");
}

void the_other_hand_holds_it_too() {
    auto pose = standing();
    const auto before = arm(pose, Hand::left)[10].position;
    Goal goal;
    goal.front = {4, 1.3f, 0.5f};
    goal.aim = aimed(0);
    goal.both = true;
    const auto held = carry::carry(pose, goal);
    check(held.valid, "Carried in both hands");
    const auto left = arm(pose, Hand::left)[10].position;
    check(distance(left, before) > 0.2f, "The other hand comes up to it");
    check(distance(left, held.item.position) < 0.3f, "and holds it");
}

void the_feet_stay_as_the_hips_go_down() {
    auto pose = standing();
    const auto right_foot = placed(pose, right_leg).position, left_foot = placed(pose, left_leg).position;
    const float hips = placed(pose, std::span<const std::uint16_t>(right_leg).first(3)).position[1];
    Goal goal;
    goal.front = {4, 1.2f, 0.5f};
    goal.aim = aimed(-0.3f);
    goal.crouch = 0.2f;
    goal.hunch = 0.8f;
    check(carry::carry(pose, goal).valid, "Carried, crouched");
    check(std::abs(placed(pose, std::span<const std::uint16_t>(right_leg).first(3)).position[1] - (hips - 0.2f)) < 1e-3f, "The hips go down");
    check(distance(placed(pose, right_leg).position, right_foot) < 2e-3f, "the right foot stays where it was");
    check(distance(placed(pose, left_leg).position, left_foot) < 2e-3f, "and the left");
    const Vec3 head = placed(pose, head_chain).position;
    check(head[2] > -2.0f + 0.05f, "The back curls over toward it");
}

void the_body_turns() {
    auto pose = standing();
    Goal goal;
    goal.front = {4, 1.3f, 0.5f};
    goal.aim = aimed(0);
    goal.turn = std::numbers::pi_v<float> / 2;
    check(carry::carry(pose, goal).valid, "Carried, turned");
    const auto facing = body_facing(pose);
    check(std::abs(facing[0]) > 0.99f, "The body turns a quarter round");
}

// Held off to the side with a hunch: the shoulders turn toward it, and further with a twist over 1.
void the_twist_turns_the_shoulders_further() {
    const auto shoulders = [](float twist) {
        auto pose = standing();
        Goal goal;
        goal.front = {4.6f, 1.2f, -1.4f};
        goal.aim = anim_studio::multiply(anim_studio::axis_angle({0, 1, 0}, std::numbers::pi_v<float> + 0.8f), anim_studio::axis_angle({1, 0, 0}, 0));
        goal.hunch = 0.05f;
        goal.twist = twist;
        check(carry::carry(pose, goal).valid, "Carried off to the side");
        const auto line = arm(pose, Hand::left)[7].position, right = arm(pose, Hand::right)[7].position;
        return std::atan2(line[2] - right[2], line[0] - right[0]);
    };
    const float none = shoulders(0), one = shoulders(1), more = shoulders(1.4f);
    check(std::abs(one - none) > 0.2f, "The shoulders turn toward it");
    check(std::abs(more - none) > std::abs(one - none) + 0.1f, "and further with a twist over 1");
}

// Turned toward it with no share for the hips: the hips and legs as they were, the shoulders still turned.
void no_hips_leaves_the_legs() {
    const auto turned = [](float hips) {
        auto pose = standing();
        const auto before = pose[carry::hips_joint].rotation;
        Goal goal;
        goal.front = {4.6f, 1.2f, -1.4f};
        goal.aim = anim_studio::multiply(anim_studio::axis_angle({0, 1, 0}, std::numbers::pi_v<float> + 0.8f), anim_studio::axis_angle({1, 0, 0}, 0));
        goal.hunch = 0.05f;
        goal.hips = hips;
        check(carry::carry(pose, goal).valid, "Carried off to the side");
        const auto after = pose[carry::hips_joint].rotation;
        float moved = 0;
        for (std::size_t i = 0; i < 4; ++i) moved += std::abs(after[i] - before[i]);
        const auto line = arm(pose, Hand::left)[7].position, right = arm(pose, Hand::right)[7].position;
        return std::pair{moved, std::atan2(line[2] - right[2], line[0] - right[0])};
    };
    const auto [none_moved, none_shoulders] = turned(0);
    const auto [some_moved, some_shoulders] = turned(0.25f);
    check(none_moved < 1e-5f, "No share: the hips not turned");
    check(some_moved > 0.01f, "A share: the hips turned");
    check(std::abs(none_shoulders - some_shoulders) < 0.15f, "and the shoulders turned as far either way");
}

// With both and a support grip: the other hand turned on the item as it says, its grip at the support point.
void the_other_hand_takes_its_grip() {
    auto pose = standing();
    Goal goal;
    goal.front = {4, 1.2f, 0.5f};
    goal.aim = aimed(0);
    goal.both = true;
    Grip under;
    under.item = anim_studio::axis_angle({1, 0, 0}, std::numbers::pi_v<float> / 2);
    under.from_wrist = {0.05f, 0, 0};
    goal.support_worn = under;
    const auto held = carry::carry(pose, goal);
    check(held.valid, "Carried in both hands, the other with its grip");
    const auto left = arm(pose, Hand::left)[10];
    const Quat want = anim_studio::normalised(anim_studio::multiply(goal.aim, anim_studio::conjugate(under.item)));
    check(same_turn(left.rotation, want), "The other hand is turned as its grip says");
    auto plain = standing();
    goal.support_worn.reset();
    check(carry::carry(plain, goal).valid, "and without it");
    check(!same_turn(arm(plain, Hand::left)[10].rotation, want), "keeps its own turn");
}

void no_weight_and_a_broken_pose() {
    auto pose = standing();
    const auto before = pose;
    Goal goal;
    goal.front = {4, 1.3f, 0.5f};
    goal.aim = aimed(0);
    goal.crouch = 0.3f;
    goal.weight = 0;
    check(carry::carry(pose, goal).valid, "Carried with no weight");
    for (std::size_t i = 0; i < pose.size(); ++i)
        check(same_turn(pose[i].rotation, before[i].rotation) && distance(pose[i].position, before[i].position) < 1e-5f, "leaves the pose as it was");
    auto again = standing();
    goal.weight = 1;
    goal.both = true;
    goal.hunch = 0.6f;
    goal.turn = 0.5f;
    check(carry::carry(again, goal).valid, "Carried with everything");
    for (std::size_t i = 0; i < again.size(); ++i)
        if (std::find(written.begin(), written.end(), i) == written.end())
            check(same_turn(again[i].rotation, before[i].rotation) && distance(again[i].position, before[i].position) < 1e-5f,
                  "A carry writes only the joints it says it writes");
    auto broken = standing();
    broken[48].rotation[0] = NAN;
    check(!carry::carry(broken, goal).valid, "A broken arm carries nothing");
    goal.front = {NAN, 0, 0};
    auto fine = standing();
    check(!carry::carry(fine, goal).valid, "A point that is not a number is refused");
}

// Held in close: low in front of the hips, the hand kept out in front of the shoulder and out of the body by
// default; asked for, it comes in, and the elbows go down and back.
void held_in_close() {
    auto apart = standing();
    const Vec3 shoulder = arm(apart, Hand::right)[8].position;
    // (Under the shoulder and a little ahead, in the arm's reach: 0.37 m from it.)
    const Vec3 near_hips{shoulder[0] + 0.05f, shoulder[1] - 0.35f, shoulder[2] + 0.1f};
    Goal goal;
    goal.front = near_hips;
    goal.aim = aimed(0);
    goal.exact = true;
    const auto kept = carry::carry(apart, goal);
    goal.hand_out = 0.0f;
    goal.body_room = 0.0f;
    goal.elbow = {0.3f, 1.0f, 0.9f};
    auto close = standing();
    const auto held = carry::carry(close, goal);
    check(kept.valid && held.valid, "Carried both ways");
    check(distance(held.front, near_hips) + 0.05f < distance(kept.front, near_hips), "Asked in close, it is held nearer where asked");
    const auto a = arm(apart, Hand::right), c = arm(close, Hand::right);
    check(c[9].position[2] < a[9].position[2] - 0.02f, "and the elbow further back");
}

// The other arm's elbow its own way: out to its side and down, not back as the holding arm's.
void the_other_elbow_its_own_way() {
    Goal goal;
    goal.front = {4, 1.2f, 0.4f};
    goal.aim = aimed(0);
    goal.both = true;
    goal.elbow = {0.3f, 1.0f, 0.9f};
    auto same = standing();
    check(carry::carry(same, goal).valid, "Carried, one elbow way");
    goal.support_elbow = Vec3{1.5f, 0.5f, -0.5f};
    auto own = standing();
    check(carry::carry(own, goal).valid, "Carried, the other its own");
    const auto a = arm(same, Hand::left), b = arm(own, Hand::left);
    check(b[9].position[0] > a[9].position[0] + 0.02f, "The other elbow further out to its side");
    check(distance(arm(same, Hand::right)[9].position, arm(own, Hand::right)[9].position) < 1e-4f, "and the holding arm's as it was");
}
// An elbow asked straight down, the hand under the shoulder: it bends out to the arm's side either side of the line from the
// shoulder, never swung round as the hand crosses it.
void the_elbow_steady_under_the_shoulder() {
    const Vec3 shoulder = arm(standing(), Hand::right)[8].position;
    Goal goal;
    goal.aim = aimed(0);
    goal.exact = true;
    goal.hand_out = 0.0f;
    goal.body_room = 0.0f;
    goal.elbow = {0.0f, 1.0f, 0.0f};
    std::array<Vec3, 2> elbows{};
    for (std::size_t i = 0; i < 2; ++i) {
        goal.front = {shoulder[0] + (i ? 0.01f : -0.01f), shoulder[1] - 0.45f, shoulder[2]};
        auto pose = standing();
        check(carry::carry(pose, goal).valid, "Carried under the shoulder");
        elbows[i] = arm(pose, Hand::right)[9].position;
    }
    check(distance(elbows[0], elbows[1]) < 0.1f, "The elbow the same either side of the line");
}
// The head out of it: the back bent and turned to it the same, the neck and head not.
void head_held() {
    Goal goal;
    goal.front = {4.6f, 1.2f, 0.2f};
    goal.aim = aimed(0.6f);
    goal.hunch = 0.1f;
    goal.hips = 0.0f;
    auto with = standing();
    check(carry::carry(with, goal).valid, "Carried, the head with it");
    goal.head = 0.0f;
    auto held = standing();
    check(carry::carry(held, goal).valid, "Carried, the head held");
    const auto close = [](const Quat& a, const Quat& b) { return std::abs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]) > 0.99999f; };
    check(close(with[45].rotation, held[45].rotation), "The back the same either way");
    check(!close(with[103].rotation, held[103].rotation) && !close(with[101].rotation, held[101].rotation), "The neck and head in it only with head");
    auto still = standing();
    check(close(held[101].rotation, still[101].rotation) && close(held[103].rotation, still[103].rotation), "With none, as they stood");
}

// Whether the hips or legs were changed is said: not by a hunch with no hips, a reach or a look; by a crouch or a turn.
void legs_said() {
    Goal goal;
    goal.front = {4.5f, 1.2f, 0.4f};
    goal.aim = aimed(0.3f);
    goal.hunch = 0.1f;
    goal.hips = 0.0f;
    goal.look_at = Vec3{4.0f, 1.6f, 3.0f};
    auto upper = standing();
    const auto still = standing();
    const auto held = carry::carry(upper, goal);
    check(held.valid && !held.legs, "A hunch with no hips leaves the legs, and says so");
    for (const auto j : carry::lower)
        check(same_turn(upper[j].rotation, still[j].rotation) && distance(upper[j].position, still[j].position) < 1e-6f, "The hips and legs as they stood");
    goal.crouch = 0.1f;
    auto low = standing();
    check(carry::carry(low, goal).legs, "A crouch says the legs were changed");
    goal.crouch = 0.0f;
    goal.turn = 0.3f;
    auto turned = standing();
    check(carry::carry(turned, goal).legs, "So does a turn");
}

// The look eased: none of the way leaves the head as it was, some of it turns it part of the way, all of it the most.
void look_eased() {
    Goal goal;
    goal.front = {4.4f, 1.1f, 0.5f};
    goal.aim = aimed(0);
    goal.look_at = Vec3{4.0f, 1.8f, -2.0f};
    // (The neck and head's turn: each joint's own turn from where it was, summed.)
    const auto angle = [](const Quat& a, const Quat& b) {
        return 2.0f * std::acos(std::clamp(std::abs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]), 0.0f, 1.0f));
    };
    std::vector<Joint> plain;
    const auto turned = [&](float weight) {
        goal.look_weight = weight;
        auto pose = standing();
        check(carry::carry(pose, goal).valid, "Carried, looking");
        float sum = 0.0f;
        for (const std::size_t j : {std::size_t{101}, std::size_t{102}, std::size_t{103}}) sum += angle(pose[j].rotation, plain[j].rotation);
        return sum;
    };
    {
        auto p = standing();
        Goal no_look = goal;
        no_look.look_at.reset();
        check(carry::carry(p, no_look).valid, "Carried, not looking");
        plain.assign(p.begin(), p.end());
    }
    const float none = turned(0.0f), half = turned(0.5f), all = turned(1.0f), nearly = turned(0.99f);
    check(none < 1e-3f, "None of the way: the head as it was");
    check(half > 0.05f && half < all - 0.05f, "Half the way: part of the turn");
    check(std::abs(all - nearly) < 0.03f * all + 1e-3f, "Nearly all the way: nearly the whole turn, no jump at the end");
}
// Options out of their range or not numbers (the plugin side checks them, carry does not count on it): a pose that is
// still a pose, every joint finite.
void odd_options_stay_finite() {
    const auto finite_pose = [](const auto& pose) {
        for (const auto& j : pose)
            for (const float v : {j.position[0], j.position[1], j.position[2], j.rotation[0], j.rotation[1], j.rotation[2], j.rotation[3]})
                if (!std::isfinite(v)) return false;
        return true;
    };
    Goal goal;
    goal.front = {4.4f, 1.2f, 0.3f};
    goal.aim = aimed(0.4f);
    goal.both = true;
    goal.hunch = 0.3f;
    goal.elbow = {0, 0, 0};
    goal.support_elbow = Vec3{0, 0, 0};
    goal.body_room = 0;
    auto none = standing();
    check(carry::carry(none, goal).valid && finite_pose(none), "No elbow way and no room for the body: still a pose");
    goal.twist = NAN, goal.hips = NAN, goal.head = NAN, goal.look_weight = NAN;
    auto nan = standing();
    const auto r = carry::carry(nan, goal);
    check(!r.valid || finite_pose(nan), "Not-a-number options: refused, or a finite pose");
}
} // namespace

int main() {
    try {
        held_level_in_front_of_the_chest();
        aimed_up_it_comes_up();
        the_other_hand_holds_it_too();
        the_feet_stay_as_the_hips_go_down();
        the_body_turns();
        the_twist_turns_the_shoulders_further();
        no_hips_leaves_the_legs();
        the_other_hand_takes_its_grip();
        no_weight_and_a_broken_pose();
        held_in_close();
        the_elbow_steady_under_the_shoulder();
        the_other_elbow_its_own_way();
        head_held();
        look_eased();
        legs_said();
        odd_options_stay_finite();
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    std::cout << "carry: all passed\n";
    return 0;
}
