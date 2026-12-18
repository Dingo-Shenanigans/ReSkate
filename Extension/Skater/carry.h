#pragma once
#include "Extension/Skater/arm_reach.h"
#include <array>
#include <cstdint>
#include <optional>
#include <span>

// Something held out in the hands and aimed, the way a person holds a camera or a phone they point:
// level, out in front at the chest; aimed down, lower and closer, down to the stomach; aimed up, up to
// the eye and over the head. The elbows keep a bend and the arms go round the body; the other hand can
// hold it too, from the side and underneath. The body can crouch over it (the feet kept where they
// are), curl its back over it and look down at it, turn on the spot after it and step round as it does.
// Pure maths on the 395-joint AnimBase pose (arm_reach.h), made from the Filmer's arm holding its
// camera (PR 343, filmer_hold.cpp); skater_animation.cpp applies it as the pose is evaluated, drawn and sent.
namespace dingosdk::carry {
using anim_studio::Joint;
using anim_studio::Quat;
using anim_studio::Vec3;
using arm_reach::Hand;
using arm_reach::Placed;

// The legs from the root: the last three are thigh, shin and foot. The hips (7) carry them and the spine.
inline constexpr std::array<std::uint16_t, 6> right_leg{0, 1, 7, 8, 9, 10};
inline constexpr std::array<std::uint16_t, 6> left_leg{0, 1, 7, 341, 342, 343};
inline constexpr std::uint16_t hips_joint = 7;
// The back and head from the root: Spine, Spine1, Spine2, Spine3, Neck, Neck1, Head.
inline constexpr std::array<std::uint16_t, 10> head_chain{0, 1, 7, 42, 43, 44, 45, 101, 102, 103};
inline constexpr std::array<std::uint16_t, 7> back_joints{42, 43, 44, 45, 101, 102, 103};
// The back, neck and head as the skeleton stands (each joint's own turn, from its bind pose).
inline constexpr std::array<Quat, 7> standing_back{{{0.0f, 0.0f, 0.16592f, 0.98614f},
                                                    {0.0f, 0.0f, -0.19038f, 0.98171f},
                                                    {0.0f, 0.0f, -0.10393f, 0.99458f},
                                                    {0.0f, 0.0f, 0.22027f, 0.97544f},
                                                    {0.0f, 0.0f, 0.11357f, 0.99353f},
                                                    {0.0f, 0.0f, -0.19607f, 0.98059f},
                                                    {0.0f, 0.0f, -0.00959f, 0.99995f}}};
// Every joint carry() may write, lowest first: the hips and legs, the back and head, both arms.
inline constexpr std::array<std::uint16_t, 22> written{7, 8, 9, 10, 42, 43, 44, 45, 46, 47, 48, 49, 101, 102, 103, 275, 276, 277, 278, 341, 342, 343};
// The hips and legs among them, written only by a crouch, a turn or a step (Held::legs).
inline constexpr std::array<std::uint16_t, 7> lower{7, 8, 9, 10, 341, 342, 343};
// The joints from the back to the last arm joint: all carry() writes when it leaves the hips and legs.
inline constexpr std::uint16_t upper_first = 42, upper_last = 278;

// Worn on the hand (a cosmetic weighted wholly to the hand): the item's rows (right, up, back) in the
// hand joint's own frame, and where its grip is from the hand joint, in that frame, both from the
// skeleton's bind pose. The hand turns so the item points along the aim.
struct Grip {
    Quat item{0, 0, 0, 1};
    Vec3 from_wrist{};
};
struct Goal {
    Hand hand = Hand::right;
    Vec3 front{};          // where the item's front (a lens, a screen) should be, in the world
    Quat aim{0, 0, 0, 1};  // the item's rotation in the world: its -Z the way it points, +Y its top
    Vec3 front_from_grip{}; // its front from where the hand grips it, in its own frame
    std::optional<Grip> worn;
    float weight = 1.0f;   // 0: the body as the animation has it, 1: carrying
    bool both{};           // the other hand holds it too, from the side and underneath
    Vec3 support{};        // with both: moved from where the other hand takes it, in the item's frame (metres)
    std::optional<Grip> support_worn; // with both: the other hand turned on the item so (as `worn` for the first), its grip at the support point
    bool exact{};          // its front held at `front` itself, not on the sweep the aim gives (still out of the body, in reach)
    std::optional<Vec3> look_at; // the neck and head turned so the face looks at this point (in the world)
    float look_weight{1};    // how far of the way to it (0 to 1)
    float crouch{};        // how far the hips go down (metres), the feet kept where they are
    float hunch{};         // how far the back curls over it (radians), the head looking down at it
    float twist{1};        // with a hunch: how far the body turns toward the way it points, times its turn from the body's facing
    float hips{0.25f};     // with a hunch: the hips' share of that turn (0 to 1), the back, shoulders and head the rest; at 0
                           // the legs and feet are left as the animation has them, unless a crouch, a turn or a step moves them
    bool still{};          // the back, neck and head from a still standing pose (no idle fidgets)
    float turn{};          // the whole body turned round the upright through the hips (radians)
    float step{}, step_phase{}; // turning on the spot: how much the feet step (0..1), where in the stride (one per 1)
    float hand_out{0.24f};   // the holding hand kept at least this far out in front of the shoulder (metres, along the aim, level)
    float body_room{0.24f};  // the arms kept out of a column through the hips and chest this wide (metres, never wider than
                             // inside the shoulders); 0: none
    Vec3 elbow{0.8f, 0.45f, 0.35f}; // which way the elbows bend, as weights: out to the arm's own side, down, back
    std::optional<Vec3> support_elbow; // with both: the other arm's elbow, the same way (none: as `elbow`)
    float head{1};           // with a hunch: how much of its bend and turn the neck and head take (0 to 1)
};
struct Held {
    bool valid{};
    Placed item;      // where the item's grip is, turned the way it points
    Vec3 front{};     // where its front ended up (short of the goal when out of reach)
    bool reached{};
    bool legs{};      // whether the hips or legs were changed, or asked to be (a crouch, a hunch's turn of the hips, a
                      // turn or a step): when not, only
                      // upper_first to upper_last need be written, and whatever places the feet after
                      // the animation (on the board) is left to it
};
// Bends the pose (in place) to carry the item as the goal says. Leaves the pose alone and returns
// invalid when the joints are not there, or the arm's bones are not an arm's length.
Held carry(std::span<Joint> pose, const Goal& goal) noexcept;
// How much a pose is pushing on a board (0 to 1): one foot down on the ground well below the other.
float pushing(std::span<const Joint> pose) noexcept;
// Which way the body faces (level, in the world), from the line across its hips; {0, 0, 1} when the
// legs are not there.
Vec3 body_facing(std::span<const Joint> pose) noexcept;
// Lowers the hips by `depth` (metres) and turns them round the upright by `twist` (radians), bending
// the knees so each foot stays where it was, turned as it was. False when the legs are not there.
bool crouch(std::span<Joint> pose, float depth, float twist = 0.0f) noexcept;
// Curls the back over toward `toward` (a direction in the world, level) by `angle` radians spread
// down the spine, and the neck and head on down by `look` more; first turns the upper body and the
// head round the upright by `twist` radians (most of it in the back, nearly half in the neck and head, which take
// `head` of their share).
bool hunch(std::span<Joint> pose, const Vec3& toward, float angle, float look, float twist = 0.0f, float head = 1.0f) noexcept;
}
