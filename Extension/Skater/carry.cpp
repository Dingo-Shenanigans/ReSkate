#include "carry.h"
#include "Extension/AnimationStudio/pose_math.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace dingosdk::carry {
namespace {
using anim_studio::conjugate;
using anim_studio::multiply;
using anim_studio::normalised;
using anim_studio::rotate;
using arm_reach::chain;
using arm_reach::compose;

using anim_studio::pose_math::add;
using anim_studio::pose_math::arc;
using anim_studio::pose_math::blend;
using anim_studio::pose_math::cross;
using anim_studio::pose_math::dot;
using anim_studio::pose_math::finite;
using anim_studio::pose_math::length;
using anim_studio::pose_math::scaled;
using anim_studio::pose_math::sub;
using anim_studio::pose_math::unit;
Quat about_up(float radians) { return {0.0f, std::sin(radians / 2), 0.0f, std::cos(radians / 2)}; }
// The world turn `world` as the local rotation of a joint whose parent is placed at `parent`.
Quat local_of(const Placed& parent, const Quat& world) { return normalised(multiply(conjugate(parent.rotation), world)); }
// The way an aimed thing faces round the upright (level, unit), steady however steeply it points up or
// down: straight down, its forward has no level part left, but its up does (the top of it is the way
// it faces).
Vec3 level_heading(const Quat& aim) {
    const Quat q = normalised(aim);
    const Vec3 forward = rotate(q, {0.0f, 0.0f, -1.0f}), up = rotate(q, {0.0f, 1.0f, 0.0f});
    const float sin_p = std::clamp(forward[1], -1.0f, 1.0f), cos_p = std::sqrt(std::max(0.0f, 1.0f - sin_p * sin_p));
    return unit(Vec3{forward[0] * cos_p - up[0] * sin_p, 0.0f, forward[2] * cos_p - up[2] * sin_p}, {0.0f, 0.0f, 1.0f});
}

// In an arm's chain: chest, shoulder, upper arm, forearm, hand.
constexpr std::size_t chest = 6, shoulder = 7, upper = 8, fore = 9, hand_at = 10;
// Held, not worn: from the wrist joint to the middle of the palm along the hand.
constexpr float palm_from_wrist = 0.075f;
// Where the other hand takes it, in the item's own frame (right, up, back; the grip at the origin), for
// a right-hand grip: the left side of it, underneath. Mirrored for a left grip.
constexpr Vec3 support_from_grip{-0.08f, -0.16f, -0.04f};
// Its front is held at least this far out in front of the shoulder (along the aim), and at least this
// far below it.
constexpr float min_reach_out = 0.4f, below_shoulder = 0.05f;
// Toward the holding hand's own side it comes up this much (all the way square to that side).
constexpr float side_lift = 0.2f;

// One foot lifted `up` metres and moved by `move` (a step), the knee bending to it the way it already
// bends; the foot keeps its turn.
bool step_foot(std::span<Joint> pose, std::span<const std::uint16_t> path, float up, const Vec3& move) noexcept {
    std::array<Placed, 6> now{};
    if (!compose(pose, path, now)) return false;
    const Vec3 hip = now[3].position, knee = now[4].position;
    const Vec3 ankle = add(now[5].position, add(Vec3{0.0f, up, 0.0f}, move));
    const float a = length(sub(knee, hip)), b = length(sub(now[5].position, knee));
    if (!(a > 0.1f && b > 0.1f)) return true;
    const float d = std::clamp(length(sub(ankle, hip)), std::abs(a - b) + 0.01f, (a + b) * 0.999f);
    const Vec3 along = unit(sub(ankle, hip), {0, -1, 0});
    Vec3 pole = sub(knee, add(hip, scaled(along, dot(sub(knee, hip), along))));
    pole = unit(pole, Vec3{0.0f, 0.0f, 1.0f});
    const float cos_a = std::clamp((a * a + d * d - b * b) / (2.0f * a * d), -1.0f, 1.0f);
    const float sin_a = std::sqrt(std::max(0.0f, 1.0f - cos_a * cos_a));
    const Vec3 new_knee = add(hip, add(scaled(along, a * cos_a), scaled(pole, a * sin_a)));
    const Quat foot_world = now[5].rotation;
    const Quat thigh_world = normalised(multiply(arc(sub(knee, hip), sub(new_knee, hip)), now[3].rotation));
    pose[path[3]].rotation = local_of(now[2], thigh_world);
    if (!compose(pose, path, now)) return false;
    const Quat shin_world = normalised(multiply(arc(sub(now[5].position, now[4].position), sub(ankle, now[4].position)), now[4].rotation));
    pose[path[4]].rotation = local_of(now[3], shin_world);
    if (!compose(pose, path, now)) return false;
    pose[path[5]].rotation = local_of(now[4], foot_world);
    return true;
}

struct One {
    Hand hand = Hand::right;
    Vec3 front{};
    Quat aim{0, 0, 0, 1};
    Vec3 front_from_grip{};
    std::optional<Grip> worn;
    float weight = 1.0f;
    // The front reached for where it is (no holding it out in front and below the shoulder): the
    // supporting hand's reach.
    bool free{};
    // Held where it is asked for (the caller's own sweep), not where the aim puts it.
    bool exact{};
    // As Goal's: carry() sets them from it.
    float hand_out{}, body_room{};
    Vec3 elbow{};
};

// One arm holding the item (its upper arm and forearm, and the hand when it is worn).
Held hold_one(std::span<Joint> pose, const One& goal) noexcept {
    const auto joints = chain(goal.hand);
    std::array<Placed, arm_reach::right_chain.size()> w{};
    if (!compose(pose, joints, w)) return {};
    const Quat aim = normalised(goal.aim);
    const Vec3 s = w[upper].position, e = w[fore].position, h = w[hand_at].position;
    const float a = length(sub(e, s)), b = length(sub(h, e));
    if (!(a > 0.05f && b > 0.05f && a < 1.0f && b < 1.0f)) return {};
    const float scale = std::max(w[hand_at].scale, 0.1f);
    // Where its front is shown held: where it was asked for, but out in front of the shoulder along
    // the aim and no higher than the shoulder, as a person holds a thing they point (a front up by the
    // head or tucked against the body would fold the arm up into the face).
    Vec3 front = goal.front;
    float to_own_side = 0.0f;
    if (!goal.free && !goal.exact) {
        const Vec3 ahead = level_heading(aim);
        const float out = dot(sub(front, s), ahead);
        // Toward the holding hand's own side the arm would stretch across to its full length: it comes
        // in closer and up a little there, the elbow bent.
        Vec3 own_side = sub(s, w[chest].position);
        own_side[1] = 0.0f;
        own_side = unit(own_side, ahead);
        const float toward_side = std::clamp(dot(ahead, own_side), 0.0f, 1.0f);
        to_own_side = toward_side;
        // Where it is held follows the aim in one smooth sweep: level, out in front at the chest, under
        // the eyes; aimed down, lower and a little closer, all the way down to the stomach; aimed up,
        // higher and closer to the face, up over the head.
        const float pointing_y = std::clamp(rotate(aim, {0.0f, 0.0f, -1.0f})[1], -1.0f, 1.0f);
        const float up_part = std::max(pointing_y, 0.0f), down_part = std::max(-pointing_y, 0.0f);
        const float height = -below_shoulder - 0.13f * (1.0f - up_part) + 0.55f * up_part - 0.45f * down_part;
        const float reach_out = (min_reach_out + 0.08f * (1.0f - up_part)) * (1.0f - 0.35f * toward_side) * (1.0f - 0.55f * up_part) *
                                (1.0f - 0.15f * down_part);
        const Vec3 across = cross({0.0f, 1.0f, 0.0f}, ahead);
        const float lateral = std::clamp(dot(sub(front, s), across), -0.3f, 0.3f);
        const float out_now = std::max(out, 0.0f);
        // (Further out than that only toward the other side, across the body.)
        const float out_held = toward_side > 0.0f && out_now > reach_out + 0.1f ? out_now - (out_now - reach_out - 0.1f) * toward_side : reach_out;
        front = add(add(s, scaled(ahead, out_held)), scaled(across, lateral));
        front[1] = s[1] + height + side_lift * toward_side;
    }
    const Grip worn = goal.worn.value_or(Grip{});
    const Quat hand_world = normalised(multiply(aim, conjugate(worn.item)));
    const Vec3 grip_offset = scaled(rotate(hand_world, worn.from_wrist), scale);
    Vec3 palm_goal = goal.worn ? sub(sub(front, rotate(aim, goal.front_from_grip)), grip_offset) : sub(front, rotate(aim, goal.front_from_grip));
    if (!goal.free) {
        // The hand itself out in front of the shoulder and not up over it: with the hand tucked in over
        // the shoulder the arm can only fold up, the elbow rising by the head. Aimed up it comes up and
        // in a little, smoothly with the tilt.
        const Vec3 forward = level_heading(aim);
        const float up_part = std::clamp(rotate(aim, {0.0f, 0.0f, -1.0f})[1], 0.0f, 1.0f);
        const float out_min = std::max(goal.hand_out - 0.06f * up_part, 0.0f) * (1.0f - 0.35f * to_own_side);
        const float out_now = dot(sub(palm_goal, s), forward);
        if (out_now < out_min) palm_goal = add(palm_goal, scaled(forward, out_min - out_now));
        // (Held where asked (exact), aimed up, the hand may go up in front of the face, as a phone is held
        // up to film the sky; the aim's own sweep keeps it lower, so the arm never folds up over the shoulder.)
        const float up_reach = goal.exact ? 0.6f : 0.22f;
        const float top = s[1] + 0.04f + up_reach * up_part + side_lift * to_own_side;
        if (palm_goal[1] > top) palm_goal[1] = top;
    }
    if (goal.body_room > 0.0f) {
        // The body as a column through the hips and chest: the hand's target, and the straight reach to
        // it from the shoulder, kept out of it (pushed out along the way they came closest).
        const Vec3 low = w[2].position, high = w[chest].position;
        const float bottom = low[1] - 0.35f, top = high[1] + 0.15f;
        const auto axis_at = [&](float y) {
            const float t = std::clamp((y - low[1]) / std::max(high[1] - low[1], 0.05f), 0.0f, 1.0f);
            return Vec3{low[0] + (high[0] - low[0]) * t, y, low[2] + (high[2] - low[2]) * t};
        };
        // As wide as the body is: inside the shoulders (the arm hangs from the column's edge).
        Vec3 shoulder_out = sub(s, axis_at(s[1]));
        shoulder_out[1] = 0.0f;
        const float radius = std::min(goal.body_room, length(shoulder_out) * 0.85f);
        for (int round = 0; round < 3; ++round) {
            float nearest = radius;
            Vec3 out_dir{};
            for (int k = 3; k <= 8; ++k) {
                const Vec3 p = add(s, scaled(sub(palm_goal, s), static_cast<float>(k) / 8.0f));
                if (p[1] < bottom || p[1] > top) continue;
                Vec3 radial = sub(p, axis_at(p[1]));
                radial[1] = 0.0f;
                const float r = length(radial);
                if (r < nearest) {
                    nearest = r;
                    Vec3 side_out = sub(s, w[chest].position);
                    side_out[1] = 0.0f;
                    out_dir = unit(radial, unit(side_out, {goal.hand == Hand::left ? -1.0f : 1.0f, 0, 0}));
                }
            }
            if (nearest >= radius) break;
            palm_goal = add(palm_goal, scaled(out_dir, radius - nearest + 0.01f));
        }
    }
    const float palm = goal.worn ? 0.0f : palm_from_wrist * scale, b_palm = b + palm;
    // Never held at full stretch: the elbow keeps a bend (it comes in a little rather than the arm
    // locking straight).
    const float reach = (a + b_palm) * (goal.free ? 0.995f : 0.93f);
    const float wanted = length(sub(palm_goal, s));
    const float d = std::clamp(wanted, std::abs(a - b_palm) + 0.02f, reach);
    const Vec3 direction = unit(sub(palm_goal, s), {0, -1, 0});
    const Vec3 target = add(s, scaled(direction, d));
    // The elbow out from the body and a little down and back: the shoulder's side of the chest.
    Vec3 side = sub(s, w[chest].position);
    side[1] = 0.0f;
    side = unit(side, {goal.hand == Hand::left ? -1.0f : 1.0f, 0, 0});
    // (Forward for the elbow: the way the arm reaches, level; reaching nearly straight up it has almost
    // none, and would flip about, so it leans on the way the item points then.)
    const Vec3 forward = level_heading(aim);
    Vec3 ahead{direction[0], 0.0f, direction[2]};
    ahead = add(ahead, scaled(forward, std::max(0.0f, 0.6f - length(ahead))));
    ahead = unit(ahead, forward);
    Vec3 pole = add(add(scaled(side, goal.elbow[0]), Vec3{0.0f, -goal.elbow[1], 0.0f}), scaled(ahead, -goal.elbow[2]));
    {
        // Raised (up to the eye, up over the head): the elbow comes round to the front and a little out,
        // as an arm does lifting something up in front of the face, gradually with the aim; never back
        // behind the shoulder, never winged straight out.
        const float lifted = std::clamp((rotate(aim, {0.0f, 0.0f, -1.0f})[1] - 0.1f) / 0.8f, 0.0f, 1.0f);
        const float ease_in = lifted * lifted * (3.0f - 2.0f * lifted);
        if (ease_in > 0.0f) {
            const Vec3 lifted_pole = add(add(scaled(side, 0.85f), Vec3{0.0f, -0.4f, 0.0f}), scaled(forward, 0.35f));
            pole = add(scaled(pole, 1.0f - ease_in), scaled(lifted_pole, ease_in));
        }
    }
    {
        // (Off the line from shoulder to hand. Lying near that line, what is left is short, and its way is the hand's small
        // offset from it: the elbow would swing round as the hand crosses the line. Out to the arm's side is leaned on then.)
        const float asked = length(pole);
        pole = sub(pole, scaled(direction, dot(pole, direction)));
        const float left = length(pole);
        if (left < 0.25f * asked) pole = add(pole, scaled(unit(sub(side, scaled(direction, dot(side, direction))), side), 0.25f * asked - left));
    }
    {
        // The elbow hangs: whatever way the arm reaches, it bends with the elbow below the line from
        // shoulder to hand (and out to the side), never folding up over the shoulder. (Reaching up high,
        // straight down from that line would put it back behind the shoulder: there it only comes down
        // as far as it can without going back.)
        Vec3 hang = sub(Vec3{0.0f, -1.0f, 0.0f}, scaled(direction, -direction[1]));
        const float back = dot(hang, forward);
        if (back < 0.0f) hang = sub(hang, scaled(forward, back));
        hang = sub(hang, scaled(direction, dot(hang, direction)));
        const float hang_len = length(hang);
        if (hang_len > 0.05f) pole = add(unit(pole, side), scaled(hang, 0.6f / hang_len));
    }
    pole = unit(pole, side);
    const float cos_a = std::clamp((a * a + d * d - b_palm * b_palm) / (2.0f * a * d), -1.0f, 1.0f);
    const float sin_a = std::sqrt(std::max(0.0f, 1.0f - cos_a * cos_a));
    const Vec3 elbow = add(s, add(scaled(direction, a * cos_a), scaled(pole, a * sin_a)));
    const Vec3 wrist = add(elbow, scaled(unit(sub(target, elbow), direction), b));
    // The upper arm turned onto the new elbow, then the forearm (as the upper arm left it) onto the wrist.
    const Quat turn_upper = arc(sub(e, s), sub(elbow, s));
    const Quat upper_world = normalised(multiply(turn_upper, w[upper].rotation));
    const Quat turn_fore = arc(rotate(turn_upper, sub(h, e)), sub(wrist, elbow));
    const Quat fore_world = normalised(multiply(turn_fore, multiply(turn_upper, w[fore].rotation)));
    // Back to each joint's own rotation, part way by the weight.
    const float weight = std::clamp(goal.weight, 0.0f, 1.0f);
    auto& upper_bone = pose[joints[upper]];
    auto& fore_bone = pose[joints[fore]];
    upper_bone.rotation = blend(upper_bone.rotation, normalised(multiply(conjugate(w[shoulder].rotation), upper_world)), weight);
    fore_bone.rotation = blend(fore_bone.rotation, normalised(multiply(conjugate(upper_world), fore_world)), weight);
    if (goal.worn) {
        // The hand, from the forearm as it now is, turned so the worn item points along the aim.
        if (!compose(pose, joints, w)) return {};
        auto& hand_bone = pose[joints[hand_at]];
        hand_bone.rotation = blend(hand_bone.rotation, normalised(multiply(conjugate(w[fore].rotation), hand_world)), weight);
    }
    // Where the hand ended up, from the pose as it now is.
    if (!compose(pose, joints, w)) return {};
    Held held;
    if (goal.worn) {
        held.item.rotation = normalised(multiply(w[hand_at].rotation, worn.item));
        held.item.position = add(w[hand_at].position, scaled(rotate(w[hand_at].rotation, worn.from_wrist), scale));
    } else {
        // Held: the grip lies on the forearm's line, past the wrist.
        const Vec3 along = unit(sub(w[hand_at].position, w[fore].position), {0, -1, 0});
        held.item.position = add(w[hand_at].position, scaled(along, palm_from_wrist * scale));
        held.item.rotation = aim;
    }
    held.front = add(held.item.position, rotate(held.item.rotation, goal.front_from_grip));
    held.valid = finite(held.item.position) && finite(held.front);
    held.reached = wanted <= reach + 0.01f;
    return held;
}
} // namespace

bool crouch(std::span<Joint> pose, float depth, float twist) noexcept {
    if (!((depth > 0.001f || std::abs(twist) > 0.001f) && std::isfinite(depth) && std::isfinite(twist))) return true;
    depth = std::clamp(depth, 0.0f, 0.6f);
    struct Leg {
        std::span<const std::uint16_t> path;
        std::array<Placed, 6> before{};
    };
    std::array<Leg, 2> legs{{{right_leg}, {left_leg}}};
    for (auto& leg : legs)
        if (!compose(pose, leg.path, leg.before)) return false;
    // The hips down, in their parent's frame (the skater's placement).
    const auto& parent = legs[0].before[1];
    auto& hips = pose[hips_joint];
    const Vec3 drop = rotate(conjugate(parent.rotation), Vec3{0.0f, -depth, 0.0f});
    hips.position = add(hips.position, scaled(drop, 1.0f / std::max(parent.scale, 0.1f)));
    // Turned round the upright, the feet staying where they are.
    if (std::abs(twist) > 0.001f) {
        std::array<Placed, 6> now{};
        if (!compose(pose, legs[0].path, now)) return false;
        hips.rotation = local_of(parent, normalised(multiply(about_up(twist), now[2].rotation)));
    }
    for (auto& leg : legs) {
        std::array<Placed, 6> now{};
        if (!compose(pose, leg.path, now)) return false;
        const Vec3 hip = now[3].position, knee = leg.before[4].position, ankle = leg.before[5].position;
        const float a = length(sub(leg.before[4].position, leg.before[3].position)), b = length(sub(ankle, knee));
        if (!(a > 0.1f && b > 0.1f)) continue;
        const float d = std::clamp(length(sub(ankle, hip)), std::abs(a - b) + 0.01f, (a + b) * 0.999f);
        const Vec3 along = unit(sub(ankle, hip), {0, -1, 0});
        // The knee bends the way it already does (forward of the hip-to-ankle line).
        const Vec3 old_line = unit(sub(ankle, leg.before[3].position), along);
        const Vec3 old_mid = add(leg.before[3].position, scaled(old_line, dot(sub(knee, leg.before[3].position), old_line)));
        Vec3 pole = sub(knee, old_mid);
        pole = sub(pole, scaled(along, dot(pole, along)));
        pole = unit(pole, Vec3{0.0f, 0.0f, 1.0f});
        const float cos_a = std::clamp((a * a + d * d - b * b) / (2.0f * a * d), -1.0f, 1.0f);
        const float sin_a = std::sqrt(std::max(0.0f, 1.0f - cos_a * cos_a));
        const Vec3 new_knee = add(hip, add(scaled(along, a * cos_a), scaled(pole, a * sin_a)));
        // Thigh, then shin, turned onto the new knee and the ankle; the foot keeps its turn in the world.
        const Quat thigh_world = normalised(multiply(arc(sub(now[4].position, hip), sub(new_knee, hip)), now[3].rotation));
        pose[leg.path[3]].rotation = local_of(now[2], thigh_world);
        if (!compose(pose, leg.path, now)) return false;
        const Quat shin_world = normalised(multiply(arc(sub(now[5].position, now[4].position), sub(ankle, now[4].position)), now[4].rotation));
        pose[leg.path[4]].rotation = local_of(now[3], shin_world);
        if (!compose(pose, leg.path, now)) return false;
        pose[leg.path[5]].rotation = local_of(now[4], leg.before[5].rotation);
    }
    return true;
}

bool hunch(std::span<Joint> pose, const Vec3& toward, float angle, float look, float twist, float head) noexcept {
    if (!(std::abs(angle) + std::abs(look) + std::abs(twist) > 1e-4f) || !finite(toward)) return true;
    Vec3 level{toward[0], 0.0f, toward[2]};
    if (length(level) < 1e-4f) return true;
    level = unit(level, {0, 0, 1});
    // Turning about this bends the top of the body over toward `level`.
    const Vec3 axis = unit(cross(Vec3{0.0f, 1.0f, 0.0f}, level), {1, 0, 0});
    // Spine, Spine1, Spine2, Spine3 share the back's angle; Neck, Neck1 and Head the look.
    constexpr std::array<float, 7> share{0.15f, 0.25f, 0.3f, 0.3f, 0.35f, 0.25f, 0.4f};
    constexpr std::array<float, 7> twist_share{0.1f, 0.1f, 0.15f, 0.2f, 0.15f, 0.1f, 0.2f};
    for (std::size_t i = 0; i < back_joints.size(); ++i) {
        std::array<Placed, head_chain.size()> w{};
        if (!compose(pose, head_chain, w)) return false;
        const std::size_t at = 3 + i; // its place in head_chain
        const float turn = (i < 4 ? angle : look) * share[i];
        const Quat bend{axis[0] * std::sin(turn / 2), axis[1] * std::sin(turn / 2), axis[2] * std::sin(turn / 2), std::cos(turn / 2)};
        // (The neck and head take `head` of their share of the turn.)
        const Quat world = normalised(multiply(bend, multiply(about_up(twist * twist_share[i] * (i < 4 ? 1.0f : head)), w[at].rotation)));
        pose[back_joints[i]].rotation = local_of(w[at - 1], world);
    }
    return true;
}

namespace {
// The way the face looks out of the head, in the head joint's own frame. The skeleton has no joint that points
// where the face looks, so it is measured from the face itself: the face's joints (the leaves under joint 107,
// not the chain at 255) lie over the front of the head, so from the head to the middle of them, square to the
// neck, is the way it looks.
constexpr std::uint16_t face_root = 107, face_first = 108, face_last = 254;
// The face is fixed in the head, so a way measured once holds for every pose after. Kept, because in some of
// the game's poses (riding) the face's joints are not posed: all at one point, nothing to measure.
std::optional<Vec3>& measured_face() {
    static std::optional<Vec3> face;
    return face;
}
std::optional<Vec3> face_in_head(std::span<const Joint> pose) {
    std::array<Placed, head_chain.size()> w{};
    if (!compose(pose, head_chain, w)) return std::nullopt;
    const Placed& head = w.back();
    const Vec3 up = unit(sub(head.position, w[w.size() - 2].position), {0, 1, 0});
    if (pose.size() > face_last) {
        const Joint& root = pose[face_root];
        const Vec3 root_at = add(head.position, scaled(rotate(head.rotation, root.position), head.scale));
        const Quat root_turn = normalised(multiply(head.rotation, root.rotation));
        std::vector<Vec3> points;
        points.reserve(face_last - face_first + 1);
        Vec3 sum{};
        for (std::uint16_t j = face_first; j <= face_last; ++j) {
            const Vec3 at = add(root_at, scaled(rotate(root_turn, pose[j].position), head.scale * root.scale[0]));
            if (!finite(at)) continue;
            points.push_back(at);
            sum = add(sum, at);
        }
        if (points.size() >= 20) {
            const Vec3 middle = scaled(sum, 1.0f / static_cast<float>(points.size()));
            // (A face, spread over the front of the head: not the joints all at one point, unposed.)
            float spread = 0.0f;
            for (const auto& at : points) spread = std::max(spread, length(sub(at, middle)));
            Vec3 forward = sub(middle, head.position);
            forward = sub(forward, scaled(up, dot(forward, up)));
            if (spread > 0.02f && length(forward) > 0.01f) {
                const Vec3 face = unit(rotate(conjugate(head.rotation), forward), {0, 0, 1});
                measured_face() = face;
                return face;
            }
        }
    }
    if (measured_face()) return measured_face();
    // Never measured yet: from the head as the skeleton stands. Standing, it looks a quarter turn to the left
    // of the way the hips face (seen in the game: aimed by the hips' way, the head looked fully left of the
    // point), so that way turned a quarter round, about the neck.
    std::vector<Joint> standing(pose.begin(), pose.end());
    for (std::size_t i = 0; i < back_joints.size(); ++i) standing[back_joints[i]].rotation = standing_back[i];
    if (!compose(standing, head_chain, w)) return std::nullopt;
    const Quat standing_head = w.back().rotation;
    const Vec3 neck_up = unit(sub(w.back().position, w[w.size() - 2].position), {0, 1, 0});
    const Vec3 hips_way = body_facing(standing);
    const Vec3 left = unit(cross(neck_up, hips_way), hips_way);
    return unit(rotate(conjugate(standing_head), left), {0, 0, 1});
}
// The neck and head turned (Neck, Neck1, Head, a share each, then the head the last of the way) so `face` (in
// the head's frame) looks at `point`, `weight` of the way. Never further round than a neck turns: about 100
// degrees either side of the way the hips face (not of where the animation has the head: riding, that is
// already turned toward the board's nose).
void look_toward(std::span<Joint> pose, const Vec3& face, const Vec3& point, float weight) {
    constexpr std::array<float, 3> share{0.3f, 0.25f, 0.45f};
    constexpr float most_round = 1.75f; // radians either side of the hips' way
    const float k = std::clamp(weight, 0.0f, 1.0f);
    if (!(k > 0.0f)) return;
    const Vec3 hips_way = body_facing(pose);
    std::array<Placed, head_chain.size()> w{};
    // The way to look, held within the neck's reach of the hips' way (its height kept).
    const auto wanted = [&](const Vec3& from) {
        Vec3 to = unit(sub(point, from), hips_way);
        Vec3 level{to[0], 0.0f, to[2]};
        const float flat = length(level);
        if (flat < 1e-3f) return to;
        level = scaled(level, 1.0f / flat);
        const float round = std::atan2(dot(cross(hips_way, level), {0.0f, 1.0f, 0.0f}), dot(hips_way, level));
        if (std::abs(round) <= most_round) return to;
        const Vec3 held = rotate(about_up(std::copysign(most_round, round)), hips_way);
        return unit(add(scaled(held, flat), Vec3{0.0f, to[1], 0.0f}), to);
    };
    // The turn as an axis and an angle, so each joint's share is exactly its share of it.
    const auto turn_of = [&](float& angle) {
        const Vec3 now = rotate(w.back().rotation, face);
        const Quat q = arc(now, wanted(w.back().position));
        const float s = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
        angle = 2.0f * std::atan2(s, q[3]);
        return s > 1e-6f ? Vec3{q[0] / s, q[1] / s, q[2] / s} : Vec3{0, 1, 0};
    };
    if (!compose(pose, head_chain, w)) return;
    // (The whole turn worked out, then each joint taken `weight` of the way to it: eased in and out, it never jumps by
    // the head's last turn as it comes to the whole way.)
    std::array<Quat, share.size()> was{};
    for (std::size_t i = 0; i < share.size(); ++i) was[i] = pose[head_chain[7 + i]].rotation;
    const auto undo = [&] {
        for (std::size_t i = 0; i < share.size(); ++i) pose[head_chain[7 + i]].rotation = was[i];
    };
    float angle = 0.0f;
    const Vec3 axis = turn_of(angle);
    for (std::size_t i = 0; i < share.size(); ++i) {
        if (!compose(pose, head_chain, w)) return undo();
        const std::size_t at = 7 + i; // Neck, Neck1, Head in head_chain
        const Quat world = normalised(multiply(anim_studio::axis_angle(axis, angle * share[i]), w[at].rotation));
        pose[head_chain[at]].rotation = local_of(w[at - 1], world);
    }
    // (The neck turns the head about itself, so it ends a little off the point: the head takes the rest.)
    if (!compose(pose, head_chain, w)) return undo();
    float rest = 0.0f;
    const Vec3 rest_axis = turn_of(rest);
    if (rest > 1e-3f) {
        const std::size_t at = head_chain.size() - 1;
        const Quat world = normalised(multiply(anim_studio::axis_angle(rest_axis, rest), w[at].rotation));
        pose[head_chain[at]].rotation = local_of(w[at - 1], world);
    }
    if (k < 1.0f)
        for (std::size_t i = 0; i < share.size(); ++i) pose[head_chain[7 + i]].rotation = blend(was[i], pose[head_chain[7 + i]].rotation, k);
}
}

namespace {
Held carry_pose(std::span<Joint> pose, const Goal& goal) noexcept;
}
Held carry(std::span<Joint> pose, const Goal& goal) noexcept {
    if (pose.size() <= 343) return {};
    std::array<Joint, lower.size()> before{};
    for (std::size_t i = 0; i < lower.size(); ++i) before[i] = pose[lower[i]];
    auto held = carry_pose(pose, goal);
    // (Said by the goal as well as by what moved: a turn of the hips just too small for crouch() would leave the legs
    // one frame and have them written the next, the feet going between the game's place for them on the board and the
    // animation's.)
    const float hips = std::isfinite(goal.hips) ? std::clamp(goal.hips, 0.0f, 1.0f) : 0.25f;
    const float twist = std::isfinite(goal.twist) ? goal.twist : 1.0f;
    if (held.valid && goal.weight > 0.0f)
        held.legs = goal.crouch > 0.0f || (goal.hunch > 0.0f && hips > 0.0f && twist > 0.0f) || (std::abs(goal.turn) > 1e-4f && std::isfinite(goal.turn)) ||
                    (goal.step > 0.01f && std::isfinite(goal.step_phase));
    if (held.valid)
        for (std::size_t i = 0; i < lower.size() && !held.legs; ++i) {
            const auto& a = before[i];
            const auto& b = pose[lower[i]];
            held.legs = a.rotation != b.rotation || a.position != b.position || a.scale != b.scale;
        }
    return held;
}
namespace {
Held carry_pose(std::span<Joint> pose, const Goal& goal) noexcept {
    if (pose.size() <= 343 || !finite(goal.front) || !finite(goal.aim) || !finite(goal.front_from_grip)) return {};
    const float body_weight = std::clamp(goal.weight, 0.0f, 1.0f);
    // (The face's way in the head, read from the pose as the animation has it, before the body is bent.)
    std::optional<Vec3> face;
    if (goal.look_at && finite(*goal.look_at)) face = face_in_head(pose);
    // (The point moves with the item: held short of `at` (out of reach, kept out of the body), the face looks
    // where the item really is, not where it was asked to be.)
    const auto looked = [&](Held held) {
        if (face && held.valid) {
            const Vec3 point = goal.exact ? add(*goal.look_at, sub(held.front, goal.front)) : *goal.look_at;
            look_toward(pose, *face, point, body_weight * (std::isfinite(goal.look_weight) ? std::clamp(goal.look_weight, 0.0f, 1.0f) : 1.0f));
        }
        return held;
    };
    if (std::abs(goal.turn) > 1e-4f && std::isfinite(goal.turn)) {
        // The whole body turned round the upright through the hips: the hips (everything hangs from
        // them) turned in place.
        std::array<Placed, 3> w3{};
        if (!compose(pose, std::span<const std::uint16_t>(right_leg).first(3), w3)) return {};
        pose[hips_joint].rotation = local_of(w3[1], normalised(multiply(about_up(goal.turn * body_weight), w3[2].rotation)));
    }
    // Turning on the spot: the feet step round with it, one then the other, each lifted a little and
    // set down a little in under the hips.
    if (goal.step > 0.01f && std::isfinite(goal.step_phase)) {
        const float phase = goal.step_phase - std::floor(goal.step_phase);
        const bool right_foot = phase < 0.5f;
        const float half = right_foot ? phase * 2.0f : (phase - 0.5f) * 2.0f;
        const float lift = std::sin(half * 3.14159265f) * 0.09f * std::clamp(goal.step, 0.0f, 1.0f) * body_weight;
        std::array<Placed, 6> leg{};
        const auto path = right_foot ? std::span<const std::uint16_t>(right_leg) : std::span<const std::uint16_t>(left_leg);
        if (lift > 0.002f && compose(pose, path, leg)) {
            Vec3 in = sub(leg[2].position, leg[5].position);
            in[1] = 0.0f;
            const float inward = std::min(length(in), 0.06f) * std::sin(half * 3.14159265f);
            if (!step_foot(pose, path, lift, scaled(unit(in, {0, 0, 0}), inward * 0.5f))) return {};
        }
    }
    // Which way it points against the way the body faces (round the upright), for the body turning to
    // it: the hips a quarter, the back and shoulders and head the rest.
    float full = 0.0f, pitch = 0.0f;
    Vec3 facing{0, 0, 1};
    if (goal.hunch > 0.0f || goal.crouch > 0.0f) {
        facing = body_facing(pose);
        const Vec3 level = level_heading(goal.aim);
        const float twist = std::isfinite(goal.twist) ? std::clamp(goal.twist, 0.0f, 1.5f) : 1.0f;
        full = std::clamp(std::atan2(dot(cross(facing, level), {0.0f, 1.0f, 0.0f}), dot(facing, level)) * twist, -1.6f, 1.6f);
        pitch = std::asin(std::clamp(rotate(normalised(goal.aim), {0.0f, 0.0f, -1.0f})[1], -1.0f, 1.0f)); // down is negative
    }
    if (goal.still)
        for (std::size_t i = 0; i < back_joints.size(); ++i)
            pose[back_joints[i]].rotation = blend(pose[back_joints[i]].rotation, standing_back[i], body_weight);
    const float hips_share = std::isfinite(goal.hips) ? std::clamp(goal.hips, 0.0f, 1.0f) : 0.25f;
    const bool turning = goal.hunch > 0.0f;
    if ((goal.crouch > 0.0f || turning) && !crouch(pose, goal.crouch * body_weight, turning ? full * hips_share * body_weight : 0.0f)) return {};
    if (turning) {
        // Over it, the way the body faces: toward the aim, but no more than 60 degrees off the body's own
        // facing (never folded backwards).
        const Vec3 toward = rotate(about_up(std::clamp(full, -1.05f, 1.05f)), facing);
        // Pointed well up, it is held up to the eye instead: no curl over it, the head tilted back to
        // it (eased in with the tilt).
        const float up_t = std::clamp((pitch - 0.3f) / 0.6f, 0.0f, 1.0f);
        // The back over it as it goes down with the aim, a little at level, more aimed down; the head
        // down to it the same way, a touch at level, more as it goes down; aimed up, the head back.
        const float amount = goal.hunch * std::clamp(0.45f - pitch * (pitch < 0.0f ? 0.55f : 0.7f), 0.2f, 1.2f) * body_weight * (1.0f - up_t);
        const float head = std::isfinite(goal.head) ? std::clamp(goal.head, 0.0f, 1.0f) : 1.0f;
        const float look = (std::clamp(0.2f - pitch * (pitch < 0.0f ? 0.18f : 0.45f), 0.1f, 0.65f) * body_weight * (1.0f - up_t) -
                            up_t * std::min(pitch, 1.2f) * 0.45f * body_weight) * head;
        // Up to the eye: the shoulders turn a little, the holding arm's shoulder coming forward, so the
        // arm reaches out in front of the face.
        float shoulders = 0.0f;
        if (up_t > 0.0f) {
            std::array<Placed, arm_reach::right_chain.size()> arm{};
            if (compose(pose, chain(goal.hand), arm)) {
                const Vec3 r = sub(arm[upper].position, arm[chest].position);
                const float way = dot(cross({0.0f, 1.0f, 0.0f}, r), facing) >= 0.0f ? 1.0f : -1.0f;
                shoulders = way * 0.35f * up_t * body_weight;
            }
        }
        // The shoulders and head turn the rest of the way to it off to the side.
        if (!hunch(pose, toward, amount, look, full * (1.0f - hips_share) * body_weight + shoulders, head)) return {};
    }
    One first;
    first.hand = goal.hand;
    first.front = goal.front;
    first.aim = goal.aim;
    first.front_from_grip = goal.front_from_grip;
    first.worn = goal.worn;
    first.weight = goal.weight;
    first.exact = goal.exact;
    first.hand_out = goal.hand_out;
    first.body_room = goal.body_room;
    first.elbow = goal.elbow;
    const auto held = hold_one(pose, first);
    if (!held.valid || !goal.both) return looked(held);
    // The other hand to its side, underneath, where the first one put it.
    Vec3 support = support_from_grip;
    if (goal.hand == Hand::left) support[0] = -support[0];
    // (Moved by the caller: that fixed place suits one item's shape, and a hand on another sits elsewhere.)
    support = add(support, goal.support);
    const Vec3 point = add(held.item.position, rotate(held.item.rotation, support));
    One other;
    other.hand = goal.hand == Hand::left ? Hand::right : Hand::left;
    // (With a grip of its own, turned on the item as the first hand left it: where the first could not reach to the
    // aim, the item is not turned quite as the aim.)
    other.aim = goal.support_worn ? held.item.rotation : normalised(goal.aim);
    other.weight = goal.weight;
    other.free = true;
    other.worn = goal.support_worn;
    other.front = point; // (front_from_grip 0: its grip goes to `point`)
    other.body_room = goal.body_room;
    other.elbow = goal.support_elbow.value_or(goal.elbow);
    (void)hold_one(pose, other);
    return looked(held);
}
} // namespace

float pushing(std::span<const Joint> pose) noexcept {
    std::array<Placed, 6> r{}, l{};
    if (!compose(pose, right_leg, r) || !compose(pose, left_leg, l)) return 0.0f;
    const float apart = std::abs(r[5].position[1] - l[5].position[1]);
    return std::clamp((apart - 0.04f) / 0.06f, 0.0f, 1.0f);
}

Vec3 body_facing(std::span<const Joint> pose) noexcept {
    std::array<Placed, 6> right_thigh{}, left_thigh{};
    if (!compose(pose, right_leg, right_thigh) || !compose(pose, left_leg, left_thigh)) return {0, 0, 1};
    Vec3 across = sub(left_thigh[3].position, right_thigh[3].position);
    across[1] = 0.0f;
    return unit(cross(across, {0.0f, 1.0f, 0.0f}), {0, 0, 1});
}
}
