#include "skater_animation.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Game/Build/20260929/no_bail.h"
#include "Engine/Game/Build/20260929/native_skater.h"
#include "Engine/Game/Build/20260929/skater_state.h"
#include "Extension/Multiplayer/Remote/native_pose_layout.h"
#include "Extension/Multiplayer/Remote/native_skater.h"
#include "Extension/Skater/board_turn.h"
#include "Extension/Skater/drawn_over.h"
#include "Extension/Skater/pose_offset.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <map>
#include <mutex>

// The pose paths first written for Animation Studio (PR 297: on_animation, on_render,
// on_board_render, on_send), for clips plugins play; see the header.
namespace dingosdk::skater_animation {
namespace {
using namespace anim_studio;
using logging::Channel;
using logging::Level;

// ---- guarded memory --------------------------------------------------------------------------------
constexpr std::uintptr_t highest_user = 0x00007fffffffffffULL;
bool peek(std::uintptr_t address, void* out, std::size_t size) noexcept {
    if (address < 0x10000 || address > highest_user - size) return false;
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(address), size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool poke(std::uintptr_t address, const void* data, std::size_t size) noexcept {
    if (address < 0x10000 || address > highest_user - size) return false;
    __try {
        std::memcpy(reinterpret_cast<void*>(address), data, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <class T> std::optional<T> read(std::uintptr_t address) noexcept {
    T value{};
    if (!peek(address, &value, sizeof(T))) return std::nullopt;
    return value;
}
using NativeBone = pose_replay::NativeBone;

double now_seconds() noexcept {
    static const double frequency = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart);
    }();
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) / frequency;
}

// ---- transforms ------------------------------------------------------------------------------------
// One transform after another (parent, then child in the parent's frame); uniform scale.
Joint compose(const Joint& parent, const Joint& child) noexcept {
    const float k = (parent.scale[0] + parent.scale[1] + parent.scale[2]) / 3.0f;
    const auto moved = rotate(parent.rotation, {child.position[0] * k, child.position[1] * k, child.position[2] * k});
    Joint out;
    out.position = {parent.position[0] + moved[0], parent.position[1] + moved[1], parent.position[2] + moved[2]};
    out.rotation = normalised(multiply(parent.rotation, child.rotation));
    const float c = (child.scale[0] + child.scale[1] + child.scale[2]) / 3.0f;
    out.scale = {k * c, k * c, k * c};
    return out;
}
// `world` seen from `parent`'s frame.
Joint relative(const Joint& parent, const Joint& world) noexcept {
    const float k = std::max((parent.scale[0] + parent.scale[1] + parent.scale[2]) / 3.0f, 1e-4f);
    const auto back = conjugate(parent.rotation);
    const auto d = rotate(back, {world.position[0] - parent.position[0], world.position[1] - parent.position[1], world.position[2] - parent.position[2]});
    Joint out;
    out.position = {d[0] / k, d[1] / k, d[2] / k};
    out.rotation = normalised(multiply(back, world.rotation));
    const float c = (world.scale[0] + world.scale[1] + world.scale[2]) / 3.0f;
    out.scale = {c / k, c / k, c / k};
    return out;
}
Joint joint_of(const NativeBone& b) noexcept {
    Joint j;
    j.scale = {b.scale[0], b.scale[1], b.scale[2]};
    j.rotation = b.rotation;
    j.position = {b.position[0], b.position[1], b.position[2]};
    return j;
}
// The board's rig (board_pose.h): 16 bones, 0 its reference, 1 its place in the world, 2 the deck's
// mount, which carries the deck, the trucks and the wheels.
constexpr std::uint32_t board_bones = 16;
constexpr std::size_t board_mount = 2;
Joint board_parent(const std::array<NativeBone, board_bones>& b) noexcept { return compose(joint_of(b[0]), joint_of(b[1])); }

// The body: Hips (7) and every joint below it. A clip replaces these only, never the placement
// joints the game moves the skater with, nor the board's bones in the skater's rig.
const std::array<bool, skeleton_joints>& body_joints() {
    static const auto mask = [] {
        std::array<bool, skeleton_joints> m{};
        for (std::uint16_t i = 0; i < skeleton_joints; ++i)
            for (int at = i; at >= 0; at = parent(static_cast<std::uint16_t>(at)))
                if (at == hips_joint) {
                    m[i] = true;
                    break;
                }
        return m;
    }();
    return mask;
}

// ---- a clip on the floor (Play::floor; from Animation Studio, PR 297) -------------------------------------
// The board under the feet, as when riding. The game's clips leave the board where the animators had it,
// and the game's foot placement puts the feet on it: before the pop and after the landing their feet
// sink into the board or float over it by up to 6 cm. Riding, the feet (joints 343 and 10) are 0.104 m
// above the board's mount. So on the ground the board goes that far under the lower foot; in the air it
// is the clip's own, with a short blend at the pop and the landing.
constexpr float feet_above_board = 0.104f, board_blend = 0.06f;
constexpr std::uint16_t left_foot_joint = 343, right_foot_joint = 10;
float on_ground_share(const Clip& clip, float seconds) noexcept {
    const float up = clip.takeoff, down = clip.landing;
    if (up < 0 || down <= up || seconds <= up || seconds >= down) return 1;
    if (seconds < up + board_blend) return 1 - (seconds - up) / board_blend;
    if (seconds > down - board_blend) return (seconds - (down - board_blend)) / board_blend;
    return 0;
}
// Where a board touches the ground, in its mount's frame: the tips of its nose and tail (the kicks rise
// a little) and the bottoms of its four wheels; a board at rest stands on its wheels with its mount
// 0.087 m up. Its up is the axis nearest the placement joint's up, its length the one nearest the line
// of the feet, both from the board at the clip's start. Kept per clip.
struct BoardShape {
    std::array<Vec3, 6> points{};
    Vec3 up{0, 1, 0};
};
const BoardShape& board_shape(const Clip& clip) {
    thread_local const Clip* cached = nullptr;
    thread_local BoardShape shape;
    if (cached == &clip) return shape;
    cached = &clip;
    std::vector<Joint> pose(clip.joints);
    clip.sample(0, pose);
    Joint board;
    (void)clip.sample_board(0, board);
    const auto placed = world(pose, placement_joint);
    const auto left = relative(placed, world(pose, left_foot_joint)).position, right = relative(placed, world(pose, right_foot_joint)).position;
    const Vec3 feet{left[0] - right[0], 0, left[2] - right[2]};
    std::size_t up = 1, along = 0;
    float best_up = -1, best_along = -1;
    std::array<Vec3, 3> axes{};
    for (std::size_t i = 0; i < 3; ++i) {
        Vec3 e{};
        e[i] = 1;
        axes[i] = rotate(board.rotation, e);
        if (std::abs(axes[i][1]) > best_up) best_up = std::abs(axes[i][1]), up = i;
    }
    for (std::size_t i = 0; i < 3; ++i) {
        if (i == up) continue;
        const float d = std::abs(axes[i][0] * feet[0] + axes[i][2] * feet[2]);
        if (d > best_along) best_along = d, along = i;
    }
    const std::size_t side = 3 - up - along;
    const float up_sign = axes[up][1] >= 0 ? 1.0f : -1.0f;
    const auto point = [&](float l, float u, float w) {
        Vec3 v{};
        v[along] = l;
        v[up] = u * up_sign;
        v[side] = w;
        return v;
    };
    shape.up = point(0, 1, 0);
    constexpr float tip = 0.40f, kick = 0.04f, wheelbase = 0.18f, track = 0.09f, wheels = 0.087f;
    shape.points = {point(tip, kick, 0), point(-tip, kick, 0), point(wheelbase, -wheels, track), point(wheelbase, -wheels, -track),
                    point(-wheelbase, -wheels, track), point(-wheelbase, -wheels, -track)};
    return shape;
}
// The lowest point of a board (its mount in the world): what touches the ground first.
float lowest_point(const Joint& board, const BoardShape& shape) noexcept {
    float low = board.position[1];
    for (const auto& pt : shape.points) low = std::min(low, board.position[1] + rotate(board.rotation, pt)[1]);
    return low;
}
// `board` (under the placement joint) under the feet of `pose` (the clip's at `seconds`), only while it
// lies flat: at the pop the back foot stands on the tail and the board is steep. Full up to 8 degrees of
// tilt, none from 20.
Joint board_on_feet(const Clip& clip, float seconds, std::span<const Joint> pose, Joint board) noexcept {
    const float tilt_cos = rotate(board.rotation, board_shape(clip).up)[1];
    const float flat = std::clamp((tilt_cos - 0.9397f) / (0.9903f - 0.9397f), 0.0f, 1.0f);
    const float share = on_ground_share(clip, seconds) * flat;
    if (share <= 0 || pose.size() <= left_foot_joint) return board;
    const auto placed = world(pose, placement_joint);
    const float left = relative(placed, world(pose, left_foot_joint)).position[1];
    const float right = relative(placed, world(pose, right_foot_joint)).position[1];
    const float want = std::min(left, right) - feet_above_board;
    if (std::isfinite(want)) board.position[1] += (want - board.position[1]) * share;
    return board;
}

// ---- the skater ------------------------------------------------------------------------------------
// The local skater's physics state (no_bail.cpp's selector): component +0x70 the core, core +0x3c0 its
// context, context +0x1414 the state. In the air on the board: 200, 201.
std::optional<bool> in_the_air(std::uintptr_t base, std::uintptr_t component) noexcept {
    const auto core = read<std::uintptr_t>(component + 0x70);
    if (!core || !*core) return std::nullopt;
    const auto type = read<std::uintptr_t>(*core);
    if (!type || *type != base + addr::no_bail::bail_core_vtable) return std::nullopt;
    const auto context = read<std::uintptr_t>(*core + 0x3c0);
    if (!context || !*context) return std::nullopt;
    const auto value = read<std::uint32_t>(*context + addr::skater_state::physics_state_offset);
    if (!value) return std::nullopt;
    return std::find(addr::skater_state::board_air_states.begin(), addr::skater_state::board_air_states.end(), *value) !=
           addr::skater_state::board_air_states.end();
}
// The game's name for the trick the skater is doing ("ollie", "kickflip"): the animation holder
// (component +0xa0) -> +0x20 -> +0x250 -> +0x98, a C string (found 2026-10-18 for PR 297; right from
// 0.05 s after takeoff and through the whole air). Empty when the chain or the text looks wrong.
std::string trick_of(std::uintptr_t component) noexcept {
    const auto holder = read<std::uintptr_t>(component + addr::native_skater::component_animation_holder_offset).value_or(0);
    const auto a = holder ? read<std::uintptr_t>(holder + 0x20).value_or(0) : 0;
    const auto b = a ? read<std::uintptr_t>(a + 0x250).value_or(0) : 0;
    const auto c = b ? read<std::uintptr_t>(b + 0x98).value_or(0) : 0;
    char text[49]{};
    if (!c || !peek(c, text, 48)) return {};
    std::string name;
    for (std::size_t i = 0; i < 48 && text[i]; ++i) {
        const char ch = text[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == ' ' || ch == '-')) return {};
        name += static_cast<char>(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
    }
    return name.size() >= 2 ? name : std::string{};
}
// The board's upward speed (m/s): its physics' root body (skater_state.h).
std::optional<float> board_up_speed(std::uintptr_t base, std::uintptr_t component) noexcept {
    namespace st = addr::skater_state;
    const auto core = read<std::uintptr_t>(component + 0x70).value_or(0);
    const auto holder = core ? read<std::uintptr_t>(core + st::board_holder_offset).value_or(0) : 0;
    const auto physics = holder ? read<std::uintptr_t>(holder + st::board_physics_offset).value_or(0) : 0;
    if (!physics || read<std::uintptr_t>(physics).value_or(0) != base + st::board_physics_vtable) return std::nullopt;
    const auto bodies = read<std::uintptr_t>(physics + st::physics_bodies_offset).value_or(0);
    if (!bodies || read<std::uint32_t>(bodies).value_or(0) != st::board_body_count) return std::nullopt;
    if (read<std::uintptr_t>(bodies + st::body_owner_offset).value_or(0) != physics) return std::nullopt;
    const auto v = read<std::array<float, 3>>(bodies + st::body_velocity_offset);
    if (!v || !std::isfinite((*v)[1])) return std::nullopt;
    return (*v)[1];
}
std::string pop_of(float air) {
    if (!(air > 0)) return {};
    return air < 0.45f ? "low" : air < 0.65f ? "mid" : "high";
}

// ---- what the client thread asks -------------------------------------------------------------------
struct Plan {
    std::optional<Play> play;
    double started{};
    float from{};               // the clip's seconds at `started`
    std::optional<float> held;  // paused at these seconds of the clip
    std::uint64_t serial{};
    std::vector<Replacement> replacements;
    bool allowed{};
    float record_seconds{}; // > 0: record this long, from the next update
    std::uint64_t record_serial{};
    std::optional<arm_reach::Goal> reach;
    double reach_until{}, joints_until{}; // now_seconds() until which the reach holds, and the joints are read
    double local_pose_until{};            // ...and the whole pose is (local_pose())
    std::optional<BoardMount> board_mount; // board_mount(), until board_mount_until
    double board_mount_until{};
    Shown reach_shown{};
    std::optional<carry::Goal> carry;       // carry(), until carry_until
    double carry_until{};
    bool carry_push{};
    Shown carry_shown{};
    std::vector<std::uint16_t> joints_read; // joint(): the joints asked for, in order
    std::vector<PoseOffset> offsets;        // pose(), until offsets_until
    float offsets_weight{1};
    double offsets_until{};
    Shown offsets_shown{};
    bool offsets_still{};                   // the game's animation held under the pose
    // A pose for the other players alone, kept beside the one above: a first-person plugin draws its
    // own arms on its own screen and sends the others a whole third-person body. While it is live,
    // the pose above is drawn here and not sent.
    std::vector<PoseOffset> others_offsets; // pose(.., Shown::others), until others_until
    float others_weight{1};
    double others_until{};
};
// The game menu's character room (PR 297's studio room): the spot of the menu's skater, how far from
// it a rig counts as in the room, and the room's floor (measured 2026-10-10 on Stadium 1 and San
// Vansterdam, PR 230).
constexpr std::array<float, 3> room_spot{1.0f, -69.04f, -5.25f};
constexpr std::array<float, 3> room_reach{2.0f, 2.0f, 2.0f};
constexpr float room_floor = -69.99f;
constexpr std::uint16_t ground_joint = 375; // the skater's Ground joint: on the floor he stands or rides on
std::atomic<bool> room_watch{}, room_shown{};
std::atomic<double> room_seen_at{-1e9}, room_restore_until{};
// The menu skater's facing (its placement's rotation): the local skater faces the same way, as the room's camera expects.
std::mutex room_facing_mutex;
Quat room_facing{0, 0, 0, 1};
bool room_facing_valid{};
// Separate from the rig-writing plan: observing a menu pose never takes its ownership.
std::atomic<double> preview_until{};
struct PreviewSample {
    Joint place;
    std::uintptr_t entity{};
    double at{-1e9};
    std::uint64_t sequence{};
};
std::mutex preview_mutex;
std::array<PreviewSample, 2> preview_samples;
// The joints asked for as last evaluated (joint()), for the client thread.
std::mutex joints_mutex;
std::vector<std::pair<std::uint16_t, Joint>> joints_now;
// The placement (joint 1 in the world) in the pose joints_now were read from (joint_as_drawn()).
Joint joints_placement;
bool joints_placement_valid{};
// The joints asked for (joint()) as the renderer was handed them, after everything here went on the pose: what is
// on the screen. An emote's arms are drawn while the animation's pose (joints_now) still has the carry's, and an
// object put on a hand from joints_now hung half a metre from the hand drawn (2026-12-17). Taken in on_render() while
// shown_until is ahead, each with the placement (joint 1) of that pose; the one before kept for joint_led().
std::vector<std::uint16_t> shown_read;
std::atomic<double> shown_until{};
std::vector<std::pair<std::uint16_t, Joint>> shown_now, shown_before;
Joint shown_placement, shown_before_placement;
double shown_at{-1e9}, shown_before_at{-1e9};
// The joints_now snapshot before it (joint_led()), and when each was taken.
std::vector<std::pair<std::uint16_t, Joint>> joints_before;
Joint joints_before_placement;
bool joints_before_valid{};
double joints_at{-1e9}, joints_before_at{-1e9};
// The whole pose as the game animated it (local_pose()), and when it was read.
std::vector<Joint> local_pose_now;
double local_pose_at{-1e9};
// The whole pose as it was last handed to the renderer (drawn_pose()), read while it is asked for.
std::atomic<double> drawn_pose_until{};
std::vector<Joint> drawn_pose_now;
double drawn_pose_at{-1e9};
// The client thread's: each joint asked for and when it was last.
std::vector<std::pair<std::uint16_t, double>> joints_asked;
std::mutex plan_mutex;
std::shared_ptr<const Plan> plan_now = std::make_shared<Plan>();
Plan plan_draft; // the client thread's, published as plan_now
std::shared_ptr<const Plan> plan() {
    std::lock_guard lock(plan_mutex);
    return plan_now;
}
void publish() {
    auto next = std::make_shared<const Plan>(plan_draft);
    std::lock_guard lock(plan_mutex);
    plan_now = std::move(next);
}
std::atomic<std::uint64_t> finished_serial{}; // the play the animation thread saw finish
std::mutex recorded_mutex;
std::shared_ptr<const Clip> recorded; // under recorded_mutex
std::atomic<bool> record_running{};

// ---- the animation thread's own ----------------------------------------------------------------------
struct Live {
    std::atomic<std::uintptr_t> base{}, component{}, board_holder{};
    std::vector<NativeBone> bones;
    std::vector<Joint> pose, custom, scratch;
    std::vector<Joint> sent; // the pose the others are sent, when it is not the one drawn (Shown)
    // A pose that asked for the body held still: the pose the game had when it first asked, and when
    // it was last used (taken again after half a second without).
    std::vector<Joint> still;
    double still_at{-1};
    float carry_push{};      // how much a foot is down pushing, eased (carry's push_straightens)
    // In the room: the placement written for the last render, and the game's own one before it.
    Joint room_written, game_placement;
    bool room_written_valid{}, game_placement_valid{};
    std::array<NativeBone, board_bones> board{};
    bool board_ok{};
    // A clip played on the floor (Play::floor): the floor's height, taken again for each new clip.
    float floor{};
    bool floor_valid{};
    const Clip* floor_clip{};
    // A game trick played as a replacement.
    bool game_air{};
    double game_takeoff{}, game_landing{-1};
    int game_ground{};
    float predicted_air{};
    const Replacement* game_trick{};
    std::shared_ptr<const Plan> game_plan; // keeps game_trick alive
    // Recording.
    std::atomic<std::uint64_t> record_serial{};
    double record_start{-1}, record_until{};
    Clip taking;
    bool taking_board{true}, was_air{};
    std::uint64_t failures{};
};
Live& live() {
    static auto* l = new Live;
    return *l;
}
void observe_preview(std::uintptr_t animation_interface, bool skater) {
    const double now = now_seconds();
    if (now > preview_until.load(std::memory_order_acquire) || animation_interface <= addr::native_skater::render_animation_interface_offset) return;
    const auto layout = multiplayer::read_native_pose_layout(peek, live().base.load(std::memory_order_acquire), animation_interface - addr::native_skater::render_animation_interface_offset, 512);
    if (!layout.buffer || layout.count != (skater ? skeleton_joints : board_bones)) return;
    std::array<NativeBone, 4> bones{};
    if (!peek(layout.buffer, bones.data(), sizeof(bones))) return;
    auto place = compose(joint_of(bones[0]), joint_of(bones[1]));
    if (!skater) place = compose(compose(place, joint_of(bones[2])), joint_of(bones[3]));
    if (!finite(place)) return;
    // The same measured room bounds used by hide_in_room; gameplay rigs are excluded.
    for (std::size_t i = 0; i < 3; ++i)
        if (!(std::abs(place.position[i] - room_spot[i]) < room_reach[i])) return;
    std::uintptr_t entity{};
    if (!skater) {
        try {
            entity = multiplayer::read_native_board_render_owner(peek, live().base.load(std::memory_order_acquire),
                animation_interface - addr::native_skater::render_animation_interface_offset);
        } catch (...) {} // Pose observation remains available when material ownership cannot be proved.
    }
    std::lock_guard lock(preview_mutex);
    auto& sample = preview_samples[skater ? 1 : 0];
    sample.entity = entity;
    sample.place = place;
    sample.at = now;
    ++sample.sequence;
}
// The pose to draw, from the animation thread to the render publication.
struct Pending {
    std::mutex mutex;
    std::uintptr_t buffer{};
    std::uint32_t first{}, last{};
    std::vector<NativeBone> bones; // [first, last)
    // Instead of bones: an offset-only pose, put on [first, last) as the body physics left it when drawn.
    std::vector<pose_offset::Delta> deltas;
    std::vector<PoseOffset> replay; // place/kept-child requests resolved on the current render pose
    float replay_weight{};
    std::vector<std::pair<std::uint16_t, pose_offset::Written>> written; // the render thread's, a joint each
    std::uintptr_t written_buffer{};
    std::uintptr_t written_interface{}, written_component{};
    double at{};
    // What the buffer held where the pose was written for the render, put back once the renderer has
    // copied the pose (on_drawn). The game does not set every part of every joint again before the next
    // animation update; it only puts back a stored pose after two of every three renders (2026-10-25, a
    // guard page on the buffer). Left in the buffer, the pose drawn went into the game's own passes and
    // into the next pose posed from it: a scale on top of the scale (a forearm at 0.001 was at 1e-6 the
    // next frame, and on to 0), an offset on the spine counted twice, its children placed against the
    // hips' posed scale, every third update; and it stayed when the pose ended (Filmer's own-view
    // forearm, 2026-10-22: the arms gone after Filmer stopped, and on foot the body physics lost the
    // skater).
    std::vector<NativeBone> game; // [game_first, game_first + size)
    std::uint32_t game_first{};
    std::uintptr_t game_buffer{}, game_interface{};
    void clear_pose() {
        bones.clear();
        deltas.clear();
        replay.clear();
        written.clear();
    }
};
Pending& pending() {
    static auto* p = new Pending;
    return *p;
}
// The body drawn turned (turn_drawn_body): the turn the client thread asked for and until when, and what a render
// wrote over for it, put back once the renderer has copied the pose (on_drawn), as Pending's pose is and for the same
// reason: left in the buffer, the game's next pose was posed from it.
std::atomic<float> body_turn{};
std::atomic<double> body_turn_until{};
DrawnOver<NativeBone> body_written; // the Hips; under pending().mutex
// The board in the hands turned with it: the board's place (its rig's bone 1), under pending().mutex too.
DrawnOver<NativeBone> board_written;

// Where the board's mount goes in the world, and how much of that.
struct PendingBoard {
    std::mutex mutex;
    Joint mount;
    float weight{};
    double at{};
    std::vector<BoardMount::Bone> bones; // a plugin's own places for bones under the mount (board_mount)
};
PendingBoard& pending_board() {
    static auto* p = new PendingBoard;
    return *p;
}
// What other players get of the local skater: the same joints as the renderer.
struct SentPose {
    std::mutex mutex;
    std::uintptr_t component{};
    std::uint32_t first{}, last{};
    std::vector<Joint> joints;
    double at{};
};
SentPose& sent_pose() {
    static auto* value = new SentPose;
    return *value;
}

void finish_recording(Live& l) {
    record_running.store(false, std::memory_order_release);
    l.record_start = -1;
    auto clip = std::make_shared<Clip>(std::move(l.taking));
    l.taking = {};
    if (clip->times.size() < 2) return;
    if (!l.taking_board) clip->board.clear();
    std::lock_guard lock(recorded_mutex);
    recorded = std::move(clip);
}
void record_frame(Live& l, double at, const std::optional<bool>& air) {
    if (l.record_start < 0) {
        l.record_start = at;
        l.taking = {};
        l.taking.joints = skeleton_joints;
        l.taking_board = true;
        l.was_air = air && *air;
    }
    const float t = static_cast<float>(at - l.record_start);
    l.taking.times.push_back(t);
    l.taking.frames.insert(l.taking.frames.end(), l.pose.begin(), l.pose.begin() + skeleton_joints);
    const auto placement = world(l.pose, placement_joint);
    if (l.board_ok) l.taking.board.push_back(relative(placement, compose(board_parent(l.board), joint_of(l.board[board_mount]))));
    else l.taking_board = false;
    const bool up = air && *air;
    if (up && !l.was_air && l.taking.takeoff < 0) l.taking.takeoff = t;
    if (!up && l.was_air && l.taking.takeoff >= 0 && l.taking.landing < 0) l.taking.landing = t;
    l.was_air = up;
    if (at >= l.record_until || l.taking.times.size() >= 900) finish_recording(l);
}

// The clip sampled at `seconds` (l.custom, its board `board`) moved onto the floor where the skater stands
// (Play::floor): the joints hanging from the placement joint get the clip's rise and turn since its first
// frame, as the game places the skater from that joint and it is never written; the rise puts the board's
// lowest point on the floor before the takeoff and after the landing, and between them follows the arc
// of a jump as long as the clip's air, unless the clip rises by itself (as a recording does), never under
// the floor. The floor is the Ground joint's height, taken again for each new clip and while in the air.
void place_on_floor(Live& l, const Clip& clip, float seconds, const Joint& placement, Joint* board, bool airborne) {
    if (&clip != l.floor_clip) {
        l.floor_clip = &clip;
        l.floor_valid = false;
    }
    if (!l.floor_valid || airborne) {
        l.floor = world(l.pose, ground_joint).position[1];
        l.floor_valid = std::isfinite(l.floor);
    }
    const auto& shape = board_shape(clip);
    // The height of the board's lowest point at `t` in the clip's own space, and its placement joint's.
    const auto board_y = [&](float t, float& placed_y) {
        l.scratch.resize(clip.joints);
        clip.sample(t, l.scratch);
        const auto placed = world(l.scratch, placement_joint);
        placed_y = placed.position[1];
        Joint rel;
        return clip.sample_board(t, rel) ? lowest_point(compose(placed, board_on_feet(clip, t, l.scratch, rel)), shape)
                                         : world(l.scratch, right_foot_joint).position[1] - 0.18f;
    };
    const std::span<const Joint> sampled(l.custom.data(), std::min<std::size_t>(l.custom.size(), clip.joints));
    if (board) *board = board_on_feet(clip, seconds, sampled, *board);
    const auto& start = clip.frame(0)[placement_joint];
    const auto& now_clip = l.custom[placement_joint];
    const auto turn = normalised(multiply(conjugate(start.rotation), now_clip.rotation));
    float placed_now{}, placed_up{}, placed_down{};
    const float low_now = board_y(seconds, placed_now);
    float rise_y = now_clip.position[1] - start.position[1];
    if (l.floor_valid) {
        const float up = std::max(clip.takeoff, 0.0f), down = clip.landing > up ? clip.landing : up;
        if (seconds <= up || seconds >= down || down <= up) rise_y = l.floor - low_now;
        else {
            const float s_up = l.floor - board_y(up, placed_up), s_down = l.floor - board_y(down, placed_down);
            const float u = (seconds - up) / (down - up);
            const bool own_jump = placed_now - (placed_up + (placed_down - placed_up) * u) > 0.12f;
            const float air = down - up;
            const float arc = own_jump ? 0.0f : 9.81f * air * air / 8.0f * 4 * u * (1 - u);
            rise_y = std::max(s_up + (s_down - s_up) * u + arc, l.floor - low_now);
        }
        rise_y += placed_now - placement.position[1];
    }
    const auto rise = rotate(conjugate(l.pose[placement_joint].rotation), {0, rise_y, 0});
    for (std::size_t i = 2; i < sampled.size(); ++i) {
        if (parent(static_cast<std::uint16_t>(i)) != placement_joint) continue;
        auto& j = l.custom[i];
        const auto moved = rotate(turn, j.position);
        for (std::size_t a = 0; a < 3; ++a) j.position[a] = rise[a] + moved[a];
        j.rotation = normalised(multiply(turn, j.rotation));
    }
    if (board) {
        const auto moved = rotate(turn, board->position);
        for (std::size_t a = 0; a < 3; ++a) board->position[a] = rise[a] + moved[a];
        board->rotation = normalised(multiply(turn, board->rotation));
    }
}

// What a clip's pose did, for one log line every 2 s while a clip plays (the size of a game trick's
// skater changed back and forth fast in the room): animation updates, renders that drew the clip's pose
// and renders that did not (it was stale or the buffer had moved), the scale and height written, and
// other skeletons the room hid.
struct Probe {
    std::mutex mutex;
    int updates{}, drawn{}, stale{}, moved{}, hidden{};
    float place_scale[2]{1e9f, -1e9f}, hips_scale[2]{1e9f, -1e9f}, hips_y[2]{1e9f, -1e9f}, root_scale[2]{1e9f, -1e9f};
    // From one update to the next: the most the hips moved, and the body's size (head to right foot).
    float size[2]{1e9f, -1e9f}, times[2]{1e9f, -1e9f};
    // The live skater's placement joint above his Ground joint, and the hips above the placement, as
    // the game posed him (a game clip holds its placement at the hips).
    float place_above[2]{1e9f, -1e9f}, hips_above[2]{1e9f, -1e9f};
    float hips_step{}, size_step{}, last_size{-1};
    Vec3 last_hips{1e9f, 1e9f, 1e9f};
    // Per joint, the most its local turn (degrees) and place (mm) changed from one update to the next:
    // in the game's pose as it came in, and in the pose written.
    std::vector<Joint> last_in, last_out;
    std::vector<float> in_turn, in_move, out_turn, out_move;
    static float angle(const Quat& a, const Quat& b) {
        const float d = std::abs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]);
        return 2 * std::acos(std::min(d, 1.0f)) * 57.29578f;
    }
    static float apart(const Vec3& a, const Vec3& b) {
        return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])) * 1000;
    }
    static void step(std::span<const Joint> now, std::vector<Joint>& last, std::vector<float>& turn, std::vector<float>& move) {
        turn.resize(now.size());
        move.resize(now.size());
        if (last.size() == now.size())
            for (std::size_t i = 0; i < now.size(); ++i) {
                turn[i] = std::max(turn[i], angle(now[i].rotation, last[i].rotation));
                move[i] = std::max(move[i], apart(now[i].position, last[i].position));
            }
        last.assign(now.begin(), now.end());
    }
    // The three joints that changed most, as "joint:turn/move".
    static std::string worst(const std::vector<float>& turn, const std::vector<float>& move) {
        std::vector<std::size_t> order(turn.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](auto a, auto b) { return turn[a] + move[a] * 0.1f > turn[b] + move[b] * 0.1f; });
        std::string out;
        for (std::size_t k = 0; k < std::min<std::size_t>(3, order.size()); ++k)
            out += std::format("{}{}:{:.1f}deg/{:.0f}mm", k ? " " : "", order[k], turn[order[k]], move[order[k]]);
        return out;
    }
    void range(float (&r)[2], float v) {
        r[0] = std::min(r[0], v);
        r[1] = std::max(r[1], v);
    }
    void reset() {
        updates = drawn = stale = moved = hidden = 0;
        for (auto* r : {&place_scale, &hips_scale, &hips_y, &root_scale, &size, &times, &place_above, &hips_above}) (*r)[0] = 1e9f, (*r)[1] = -1e9f;
        hips_step = size_step = 0;
        std::fill(in_turn.begin(), in_turn.end(), 0.0f);
        std::fill(in_move.begin(), in_move.end(), 0.0f);
        std::fill(out_turn.begin(), out_turn.end(), 0.0f);
        std::fill(out_move.begin(), out_move.end(), 0.0f);
    }
};
Probe& probe() {
    static auto* p = new Probe;
    return *p;
}

// ---- the animation thread ------------------------------------------------------------------------
void on_animation(std::uintptr_t component) noexcept {
    auto& l = live();
    if (!component || component != l.component.load(std::memory_order_acquire)) return;
    const auto error = GetLastError();
    try {
        const auto snap = plan();
        const bool wants_record = snap->record_seconds > 0 && snap->record_serial != l.record_serial.load(std::memory_order_acquire);
        const bool busy = record_running.load(std::memory_order_acquire) || wants_record;
        const double now = now_seconds();
        const bool reaching = snap->reach && now < snap->reach_until;
        const bool joints_wanted = (now < snap->joints_until && !snap->joints_read.empty()) || now < snap->local_pose_until;
        const bool joints_asked_for = now < snap->joints_until && !snap->joints_read.empty();
        const bool posing = !snap->offsets.empty() && now < snap->offsets_until;
        const bool posing_others = !snap->others_offsets.empty() && now < snap->others_until;
        // (With a pose of their own for the others, the pose for everyone is this screen's alone.)
        const Shown offsets_shown = posing_others && snap->offsets_shown == Shown::everyone ? Shown::me : snap->offsets_shown;
        const bool carrying = snap->carry && now < snap->carry_until;
        const bool in_room = room_shown.load(std::memory_order_acquire);
        const bool mounting = snap->board_mount && now < snap->board_mount_until;
        // (The room's placement the last render left in the pose is taken back out by the updates after the
        // room, for as long as its own skater is given back: without it the body physics read the skater as
        // standing in the room, far under the map, and he fell from there when the room was left.)
        const bool after_room = now < room_restore_until.load(std::memory_order_acquire);
        if (!busy && !reaching && !carrying && !joints_wanted && !posing && !posing_others && !in_room && !mounting && !l.room_written_valid &&
            !after_room &&
            (!snap->allowed || (!snap->play && snap->replacements.empty()))) {
            std::lock_guard lock(pending().mutex);
            pending().clear_pose();
            SetLastError(error);
            return;
        }
        const auto base = l.base.load(std::memory_order_acquire);
        const auto holder = read<std::uintptr_t>(component + addr::native_skater::component_animation_holder_offset);
        if (!holder || !*holder) throw std::runtime_error("the skater has no animation yet");
        const auto layout = multiplayer::read_native_pose_layout(peek, base, *holder, 512);
        if (!layout.buffer) throw std::runtime_error("the skater's pose is still loading");
        if (layout.count != skeleton_joints)
            throw std::runtime_error(std::format("the skater has {} joints, not the standard {}", layout.count, skeleton_joints));
        l.board_ok = false;
        if (const auto bh = l.board_holder.load(std::memory_order_acquire)) {
            const auto bl = multiplayer::read_native_pose_layout(peek, base, bh, 64);
            l.board_ok = bl.buffer && bl.count == board_bones && peek(bl.buffer, l.board.data(), sizeof(l.board)) &&
                         finite(compose(board_parent(l.board), joint_of(l.board[board_mount])));
        }
        l.bones.resize(layout.count);
        if (!peek(layout.buffer, l.bones.data(), l.bones.size() * sizeof(NativeBone))) throw std::runtime_error("the skater's pose is unreadable");
        // The room's placement that the last render wrote stays in this buffer when the animation update
        // leaves joint 1 alone, and the body physics reads the buffer next: it took the skater for 269 m
        // below where he is and bailed him every 3.5 s. The game's own placement goes back first.
        const auto read_placement = joint_of(l.bones[placement_joint]);
        bool rooms = l.room_written_valid && read_placement.scale == l.room_written.scale && read_placement.rotation == l.room_written.rotation &&
                     read_placement.position == l.room_written.position;
        // A placement that stands in the room is the room's, the one last recorded or not. The pose stays in
        // the buffer after a render in the room, and a render that wrote an update's pose after the next
        // update had read the buffer left one this update never recorded: it was taken for the game's own
        // and put back as such from then on, so the body physics had the skater in the room for good, 269 m
        // under where he stood, falling, and the game set him up again every 3 s until the room was left
        // (the game's log of 2026-11-17: 64 teleports to the same spot, 3.17 s apart). The game never has a
        // skater of its own there (the menu's is another skeleton).
        if (!rooms && (l.room_written_valid || after_room)) {
            const auto stands = compose(joint_of(l.bones[0]), read_placement).position;
            rooms = std::abs(stands[0] - room_spot[0]) < 0.5f && std::abs(stands[2] - room_spot[2]) < 0.5f && stands[1] > room_floor - 5 &&
                    stands[1] < room_floor + 30;
            if (rooms) {
                static std::atomic<std::uint64_t> seen{};
                static std::atomic<double> said{-1e9};
                const auto count = seen.fetch_add(1, std::memory_order_relaxed) + 1;
                if (const double told = now_seconds(); told - said.load(std::memory_order_acquire) >= 10) {
                    said.store(told, std::memory_order_release);
                    logging::log(Level::info, Channel::skater,
                                 "Character room: the pose came back with a room placement that was not the last one recorded ({} so far); the game's own was put back.",
                                 count);
                }
            }
        }
        if (rooms) {
            if (l.game_placement_valid) {
                auto& b = l.bones[placement_joint];
                std::memcpy(b.scale.data(), l.game_placement.scale.data(), 12);
                b.rotation = l.game_placement.rotation;
                std::memcpy(b.position.data(), l.game_placement.position.data(), 12);
                (void)poke(layout.buffer + placement_joint * sizeof(NativeBone), &b, sizeof(NativeBone));
            }
        } else if (finite(read_placement)) {
            l.game_placement = read_placement;
            l.game_placement_valid = true;
        }
        if (!room_shown.load(std::memory_order_acquire)) l.room_written_valid = false;
        l.pose.resize(layout.count);
        for (std::size_t i = 0; i < layout.count; ++i) l.pose[i] = joint_of(l.bones[i]);
        if (now < snap->local_pose_until) {
            std::lock_guard lock(joints_mutex);
            local_pose_now = l.pose;
            local_pose_at = now;
        }
        if (snap->play) {
            auto& pr = probe();
            std::lock_guard probe_lock(pr.mutex);
            Probe::step(l.pose, pr.last_in, pr.in_turn, pr.in_move);
            const auto placed = world(l.pose, placement_joint);
            pr.range(pr.place_above, placed.position[1] - world(l.pose, ground_joint).position[1]);
            pr.range(pr.hips_above, world(l.pose, hips_joint).position[1] - placed.position[1]);
        }
        const double at = now_seconds();
        const auto air = in_the_air(base, component);
        // Recording: the pose as the game animated it, before anything here changes it.
        if (wants_record) {
            l.record_serial.store(snap->record_serial, std::memory_order_release);
            l.record_start = -1;
            l.record_until = at + std::clamp(snap->record_seconds, 0.2f, 10.0f);
            record_running.store(true, std::memory_order_release);
        }
        if (record_running.load(std::memory_order_acquire)) record_frame(l, at, air);
        // The character room: the skater drawn on its floor, facing as the menu's skater does, as high
        // above the floor as he is above his own ground. Everything after this hangs from it.
        if (in_room) {
            const auto live_placement = world(l.pose, placement_joint);
            Joint room = live_placement;
            {
                std::lock_guard lock(room_facing_mutex);
                if (room_facing_valid) room.rotation = room_facing;
            }
            const float above = live_placement.position[1] - world(l.pose, ground_joint).position[1];
            room.position = {room_spot[0], room_floor + above, room_spot[2]};
            if (const auto local = relative(l.pose[0], room); finite(local)) l.pose[placement_joint] = local;
        }

        const Clip* clip = nullptr;
        float t = -1, weight = 0;
        if (snap->allowed && snap->play && snap->play->clip && !snap->play->clip->empty()) {
            // A clip played in place from when it was asked for.
            const auto& p = *snap->play;
            clip = p.clip.get();
            const float elapsed = static_cast<float>(at - snap->started);
            const float blend = std::max(p.blend, 0.0f);
            const float run = snap->held ? *snap->held : snap->from + elapsed * std::max(p.speed, 0.05f);
            const float length = clip->duration();
            if (p.loop && length > 0) t = std::fmod(run, length);
            else t = std::min(run, length);
            weight = blend > 0 ? std::clamp(elapsed / blend, 0.0f, 1.0f) : 1.0f;
            if (!p.loop && !snap->held && run >= length) {
                const float after = (run - length) / std::max(p.speed, 0.05f);
                weight = std::min(weight, blend > 0 ? 1 - std::clamp(after / blend, 0.0f, 1.0f) : 0.0f);
                if (weight <= 0) finished_serial.store(snap->serial, std::memory_order_release);
            }
        } else if (snap->allowed && !snap->replacements.empty() && air) {
            // A game trick with a replacement: the clip plays on the body from the takeoff, blended in
            // and out, its air stretched to this one's.
            if (*air) {
                if (!l.game_air) {
                    l.game_air = true;
                    l.game_takeoff = at;
                    l.game_landing = -1;
                    l.game_trick = nullptr;
                    l.game_plan = snap;
                    l.predicted_air = 0;
                }
                l.game_ground = 0;
                if (l.predicted_air == 0 && at - l.game_takeoff >= 0.03) {
                    const double elapsed = at - l.game_takeoff;
                    const auto vy = board_up_speed(base, component);
                    l.predicted_air = vy && *vy > 0.3f
                                          ? static_cast<float>(std::clamp(2 * (*vy + 9.81 * elapsed) / 9.81 - elapsed, 0.15, 3.0)) : -1.0f;
                    l.game_trick = nullptr;
                }
                if (at - l.game_takeoff < 0.25 && l.game_plan) {
                    const auto name = trick_of(component);
                    const auto pop = pop_of(l.predicted_air);
                    const Replacement* found = nullptr;
                    for (const auto& r : l.game_plan->replacements)
                        if (r.trick == name && r.clip && (r.pop == pop || (r.pop.empty() && !found))) found = &r;
                    l.game_trick = found;
                }
            } else if (l.game_air && ++l.game_ground >= 3) {
                l.game_air = false;
                l.game_landing = at;
            }
            if (const auto* trick = l.game_trick) {
                const auto& c = *trick->clip;
                const float speed = std::max(trick->speed, 0.1f);
                if (l.game_air && c.takeoff >= 0) {
                    float rate = speed;
                    if (l.predicted_air > 0 && c.landing > c.takeoff) rate *= (c.landing - c.takeoff) / l.predicted_air;
                    t = c.takeoff + static_cast<float>(at - l.game_takeoff) * rate;
                    weight = std::clamp(static_cast<float>(at - l.game_takeoff) / 0.08f, 0.0f, 1.0f);
                    if (c.landing > c.takeoff) t = std::min(t, c.landing);
                } else if (l.game_landing > 0 && c.landing >= 0) {
                    const float after = static_cast<float>(at - l.game_landing) * speed;
                    const float span = std::max(0.05f, std::min(0.35f, c.duration() - c.landing));
                    t = std::min(c.landing + after, c.duration());
                    weight = 1 - std::clamp(after / span, 0.0f, 1.0f);
                    if (weight <= 0) {
                        l.game_trick = nullptr;
                        l.game_plan.reset();
                        l.game_landing = -1;
                        t = -1;
                    }
                }
                if (l.game_trick) clip = &c;
            }
        }

        std::size_t first = 0, last = 0; // [first, last) of l.pose written
        // A pose over a body held still: every joint but the skater's placement as the game had it
        // when the pose first asked, so that none of the game's idle shows under it. The whole body
        // is then written, as a clip's is.
        if (posing && snap->offsets_still && !in_room) {
            if (l.still.size() != layout.count || at - l.still_at > 0.5) l.still = l.pose;
            l.still_at = at;
            for (std::size_t i = 2; i < layout.count; ++i) l.pose[i] = l.still[i];
            first = 2;
            last = layout.count;
        }
        Joint board_target;
        float board_weight = 0;
        if (clip && t >= 0 && weight > 0) {
            const auto placement = world(l.pose, placement_joint);
            l.custom.resize(layout.count);
            std::copy(l.pose.begin(), l.pose.end(), l.custom.begin());
            clip->sample(t, std::span<Joint>(l.custom.data(), std::min<std::size_t>(l.custom.size(), clip->joints)));
            // A joint the clip only turns stands where the skater's own build has it.
            for (std::size_t i = 0; i < std::min<std::size_t>(l.custom.size(), clip->joints); ++i)
                if (clip->keeps_position(i)) l.custom[i].position = l.pose[i].position;
            Joint rel;
            const bool has_board = clip->sample_board(t, rel);
            if (snap->play && snap->play->floor && clip == snap->play->clip.get() && clip->joints > left_foot_joint)
                place_on_floor(l, *clip, t, placement, has_board ? &rel : nullptr, air && *air);
            if (has_board) {
                board_target = compose(placement, rel);
                board_weight = weight;
            }
            const auto& body = body_joints();
            for (std::size_t i = 0; i < std::min<std::size_t>(layout.count, clip->joints); ++i) {
                if (!body[i]) continue;
                auto& j = l.pose[i];
                const auto& c = l.custom[i];
                j.rotation = slerp(j.rotation, c.rotation, weight);
                if (clip->keeps_position(i)) continue; // the skater's own build
                for (std::size_t k = 0; k < 3; ++k) j.position[k] += (c.position[k] - j.position[k]) * weight;
            }
            first = 2;
            last = layout.count;
        }
        // [first, last) of a pose grown to take in [from, to).
        const auto widen = [](std::size_t& first, std::size_t& last, std::size_t from, std::size_t to) {
            if (last > first) {
                first = std::min(first, from);
                last = std::max(last, to);
            } else {
                first = from;
                last = to;
            }
        };
        // Joints turned, scaled and moved, or set to a place (pose_place.h), after the clip; then something
        // carried; then an arm reaching. Each goes into the pose drawn, the pose sent, or both (Shown), and
        // its joints join what is written (a joint's children too, when they are kept where they were).
        const auto pose_joints = [&](std::vector<Joint>& pose, std::size_t& first, std::size_t& last) {
            const auto changed = pose_replay::apply(pose, snap->offsets, snap->offsets_weight);
            if (changed.last > changed.first) widen(first, last, changed.first, changed.last);
        };
        const auto pose_others = [&](std::vector<Joint>& pose, std::size_t& first, std::size_t& last) {
            const auto changed = pose_replay::apply(pose, snap->others_offsets, snap->others_weight);
            if (changed.last > changed.first) widen(first, last, changed.first, changed.last);
        };
        if (carrying && snap->carry_push) {
            // Pushing on the board: the knees mostly straighten while the foot is down (eased, from the
            // pose as the animation left it).
            const float pushing = carry::pushing(std::span<const Joint>(l.pose.data(), l.pose.size()));
            l.carry_push += (pushing - l.carry_push) * 0.256f;
        } else {
            l.carry_push = 0.0f;
        }
        const auto carry_item = [&](std::vector<Joint>& pose, std::size_t& first, std::size_t& last) {
            auto goal = *snap->carry;
            goal.crouch *= 1.0f - 0.65f * l.carry_push;
            // (Only the back and arms, unless the hips or legs were changed: written, they would be the
            // animation's, and the feet not where the game then places them on the board.)
            if (const auto held = carry::carry(std::span<Joint>(pose.data(), pose.size()), goal); held.valid)
                widen(first, last, held.legs ? carry::written.front() : carry::upper_first,
                      held.legs ? carry::written.back() + 1u : carry::upper_last + 1u);
        };
        const auto reach_arm = [&](std::vector<Joint>& pose, std::size_t& first, std::size_t& last) {
            const auto& goal = *snap->reach;
            if (arm_reach::reach(std::span<Joint>(pose.data(), pose.size()), goal).valid)
                widen(first, last, arm_reach::first_written(goal.hand), arm_reach::last_written(goal.hand) + 1u);
        };
        const auto for_everyone = [](bool on, Shown shown) { return on && shown == Shown::everyone; };
        // With no other layer to bake, keep the requests until drawing. Physics changes both the
        // joints and their placement after animation; cached local bones lose those changes and a
        // world goal moves with the newer placement. Other layers retain their existing baked path.
        const bool at_draw = posing && offsets_shown != Shown::others && last <= first && !in_room &&
                              !(carrying && snap->carry_shown != Shown::others) && !(reaching && snap->reach_shown != Shown::others);
        if (for_everyone(posing, offsets_shown)) pose_joints(l.pose, first, last);
        if (for_everyone(carrying, snap->carry_shown)) carry_item(l.pose, first, last);
        if (for_everyone(reaching, snap->reach_shown)) reach_arm(l.pose, first, last);
        // What only the others see goes on a copy that is sent; what only you see, on the pose drawn.
        const bool split = (posing && offsets_shown != Shown::everyone) || posing_others || (carrying && snap->carry_shown != Shown::everyone) ||
                           (reaching && snap->reach_shown != Shown::everyone);
        std::size_t sent_from = first, sent_to = last;
        if (split) {
            l.sent = l.pose;
            const auto apply = [&](Shown who, bool on, Shown shown, const auto& step) {
                if (!on || shown != who) return;
                if (who == Shown::others) step(l.sent, sent_from, sent_to);
                else step(l.pose, first, last);
            };
            for (const auto who : {Shown::others, Shown::me}) {
                apply(who, posing, offsets_shown, pose_joints);
                apply(who, posing_others, Shown::others, pose_others);
                apply(who, carrying, snap->carry_shown, carry_item);
                apply(who, reaching, snap->reach_shown, reach_arm);
            }
        }
        if (joints_asked_for) {
            const std::span<const Joint> pose(l.pose.data(), l.pose.size());
            thread_local std::vector<std::pair<std::uint16_t, Joint>> placed;
            placed.clear();
            for (const auto index : snap->joints_read)
                if (index < pose.size())
                    if (const auto w = anim_studio::world(pose, index); anim_studio::finite(w)) placed.emplace_back(index, w);
            const auto placement = anim_studio::world(pose, placement_joint);
            std::lock_guard lock(joints_mutex);
            joints_before.swap(joints_now);
            joints_before_placement = joints_placement;
            joints_before_valid = joints_placement_valid;
            joints_before_at = joints_at;
            joints_now.swap(placed);
            joints_placement = placement;
            joints_placement_valid = anim_studio::finite(placement);
            joints_at = now_seconds();
        }
        // In the room the placement is written too (it is the room's), and nothing else need change.
        if (in_room) {
            if (last > first) first = std::min<std::size_t>(first, placement_joint);
            else first = placement_joint, last = placement_joint + 1u;
        }
        if (at_draw && last > first) {
            thread_local std::vector<pose_offset::Delta> deltas;
            deltas.clear();
            const bool only_deltas = std::all_of(snap->offsets.begin(), snap->offsets.end(), [](const PoseOffset& o) { return !o.place && !o.keep_children && !o.scale_to; });
            if (only_deltas)
                for (const auto& o : snap->offsets)
                    if (o.joint >= 2 && o.joint < layout.count) pose_offset::add(deltas, o.joint, o.rotation, o.scale, o.offset, snap->offsets_weight);
            auto& p = pending();
            std::lock_guard lock(p.mutex);
            p.buffer = layout.buffer;
            p.first = static_cast<std::uint32_t>(first);
            p.last = static_cast<std::uint32_t>(last);
            p.bones.clear();
            p.deltas = deltas;
            if (only_deltas) p.replay.clear();
            else p.replay = snap->offsets;
            p.replay_weight = snap->offsets_weight;
            p.at = at;
        } else if (last > first) {
            for (std::size_t i = first; i < last; ++i)
                if (!finite(l.pose[i])) throw std::runtime_error("a clip made a broken pose; nothing was written");
            for (std::size_t i = first; i < last; ++i) {
                auto& b = l.bones[i];
                const auto& j = l.pose[i];
                std::memcpy(b.scale.data(), j.scale.data(), 12);
                b.rotation = j.rotation;
                std::memcpy(b.position.data(), j.position.data(), 12);
            }
            if (in_room && first <= placement_joint && placement_joint < last) {
                l.room_written = joint_of(l.bones[placement_joint]);
                l.room_written_valid = true;
            }
            // Written when the pose goes to the renderer (on_render): the body physics rebuild this
            // buffer after the animation update.
            {
                auto& p = pending();
                std::lock_guard lock(p.mutex);
                p.buffer = layout.buffer;
                p.first = static_cast<std::uint32_t>(first);
                p.last = static_cast<std::uint32_t>(last);
                p.bones.assign(l.bones.begin() + static_cast<std::ptrdiff_t>(first), l.bones.begin() + static_cast<std::ptrdiff_t>(last));
                p.deltas.clear();
                p.replay.clear();
                p.at = at;
            }
            if (clip) {
                auto& pr = probe();
                std::lock_guard probe_lock(pr.mutex);
                ++pr.updates;
                pr.range(pr.root_scale, l.pose[0].scale[0]);
                pr.range(pr.place_scale, world(l.pose, placement_joint).scale[0]);
                const auto hips = world(l.pose, hips_joint);
                pr.range(pr.hips_scale, hips.scale[0]);
                pr.range(pr.hips_y, hips.position[1]);
                const auto head = world(l.pose, 103).position, foot = world(l.pose, 10).position;
                const float size = std::sqrt((head[0] - foot[0]) * (head[0] - foot[0]) + (head[1] - foot[1]) * (head[1] - foot[1]) +
                                             (head[2] - foot[2]) * (head[2] - foot[2]));
                pr.range(pr.size, size);
                pr.range(pr.times, t);
                if (pr.last_hips[0] < 1e8f) {
                    float d = 0;
                    for (std::size_t a = 0; a < 3; ++a) d += (hips.position[a] - pr.last_hips[a]) * (hips.position[a] - pr.last_hips[a]);
                    pr.hips_step = std::max(pr.hips_step, std::sqrt(d));
                }
                if (pr.last_size >= 0) pr.size_step = std::max(pr.size_step, std::abs(size - pr.last_size));
                pr.last_hips = hips.position;
                pr.last_size = size;
                Probe::step(l.pose, pr.last_out, pr.out_turn, pr.out_move);
            }
        } else {
            auto& p = pending();
            std::lock_guard lock(p.mutex);
            p.clear_pose();
        }
        // What the others are sent: the pose drawn, or its own copy (Shown). Other players are never
        // sent the room: from joint 2 on only.
        const auto& sent = split ? l.sent : l.pose;
        if (!split) sent_from = first, sent_to = last;
        if (sent_to > sent_from) {
            for (std::size_t i = sent_from; i < sent_to; ++i)
                if (!finite(sent[i])) throw std::runtime_error("a pose for the others was broken; nothing was sent");
            const std::size_t sent_first = std::max<std::size_t>(sent_from, 2);
            auto& sp = sent_pose();
            std::lock_guard sent_lock(sp.mutex);
            sp.component = component;
            sp.first = static_cast<std::uint32_t>(sent_first);
            sp.last = static_cast<std::uint32_t>(std::max(sent_to, sent_first));
            sp.joints.assign(sent.begin() + static_cast<std::ptrdiff_t>(sent_first), sent.begin() + static_cast<std::ptrdiff_t>(std::max(sent_to, sent_first)));
            sp.at = at;
        }
        // A plugin's own place for the board, when no clip has one: in the world, or under the skater's
        // placement as it is this update (in the room, the room's).
        bool mounted = false;
        if (mounting && board_weight <= 0 && l.board_ok) {
            board_target = snap->board_mount->with_skater ? compose(world(l.pose, placement_joint), snap->board_mount->place) : snap->board_mount->place;
            board_weight = std::clamp(snap->board_mount->weight, 0.0f, 1.0f);
            mounted = true;
        }
        auto& pb = pending_board();
        std::lock_guard lock(pb.mutex);
        pb.weight = board_weight > 0 && finite(board_target) ? board_weight : 0;
        pb.mount = board_target;
        pb.at = at;
        if (mounted) pb.bones = snap->board_mount->bones;
        else pb.bones.clear();
    } catch (const std::exception& e) {
        if (l.failures++ % 600 == 0) logging::log(Level::warning, Channel::skater, "Plugin animation: {}", e.what());
    } catch (...) {
    }
    SetLastError(error);
}

// What other players get of the local skater: the clip, as drawn here.
// What the others are sent of a joint: the pose's scale with its place, since a place under a scaled
// joint (keep_children, or one placed relative to another joint or the world) is worked out with that
// scale in it; sent without it, the joint landed up to a thousand times its distance away. And no
// joint further from its parent than any part of a body is: a place may be far off in the parent's
// frame, and the others would draw the skater's arms and head across the map.
constexpr float sent_scale_floor = 0.001f, sent_scale_ceiling = 10.0f, farthest_sent_joint = 4.0f;
void on_send(std::uintptr_t component, std::vector<multiplayer::Transform>& skater) noexcept {
    try {
        auto& sp = sent_pose();
        std::lock_guard lock(sp.mutex);
        if (component != sp.component || now_seconds() - sp.at > 0.15 || sp.last > skater.size()) return;
        for (std::uint32_t i = sp.first; i < sp.last; ++i) {
            const auto& j = sp.joints[i - sp.first];
            skater[i].rotation = j.rotation;
            auto position = j.position;
            const float length = std::sqrt(position[0] * position[0] + position[1] * position[1] + position[2] * position[2]);
            if (length > farthest_sent_joint)
                for (auto& axis : position) axis *= farthest_sent_joint / length;
            skater[i].position = position;
            for (std::size_t a = 0; a < 3; ++a) skater[i].scale[a] = std::clamp(j.scale[a], sent_scale_floor, sent_scale_ceiling);
        }
    } catch (...) {
    }
}

// The room's own skater and board (the menu's): hidden while the local skater shows in the room, given
// back after it. A skater is hidden by a tiny scale on its placement joint (a move, or scale 0, can move
// the game's camera or hide the room), a board by scale 0 on every bone. The game does not set the
// scale again, so it is given back here (PR 297's hide_in_room).
void hide_in_room(std::uintptr_t animation_interface, bool skater) noexcept {
    const bool hide = room_shown.load(std::memory_order_acquire), watch = room_watch.load(std::memory_order_acquire);
    if (!hide && !watch && now_seconds() > room_restore_until.load(std::memory_order_acquire)) return;
    auto& l = live();
    const auto holder = animation_interface - addr::native_skater::render_animation_interface_offset;
    const auto layout = multiplayer::read_native_pose_layout(peek, l.base.load(std::memory_order_acquire), holder, 512);
    if (!layout.buffer || layout.count != (skater ? skeleton_joints : board_bones)) return;
    std::array<NativeBone, 3> b{};
    if (!peek(layout.buffer, b.data(), sizeof(b))) return;
    const auto at = compose(compose(joint_of(b[0]), joint_of(b[1])), skater ? Joint{} : joint_of(b[2])).position;
    for (std::size_t i = 0; i < 3; ++i)
        if (!(std::abs(at[i] - room_spot[i]) < room_reach[i])) return;
    if (skater) {
        room_seen_at.store(now_seconds(), std::memory_order_release);
        // Its facing is taken while the walk looks for it, not once our skater shows: the Skaters page
        // still turns its own skater when the mouse drags (the plugin orbiting its camera), and ours
        // turned with it and sprang back when the drag ended.
        if (b[1].scale[0] >= 0.01f && !hide) {
            const auto placed = compose(joint_of(b[0]), joint_of(b[1]));
            std::lock_guard lock(room_facing_mutex);
            room_facing = placed.rotation;
            room_facing_valid = finite(placed);
        }
        const float scale = hide ? 0.001f : 1.0f;
        if ((b[1].scale[0] < 0.01f) == hide) return;
        if (hide) {
            auto& pr = probe();
            std::lock_guard probe_lock(pr.mutex);
            ++pr.hidden;
            // Said now and then: a skater hidden again and again is one something else keeps showing, and
            // the local skater's own must never be the one hidden.
            static std::atomic<double> said{-1e9};
            if (const double now = now_seconds(); now - said.load(std::memory_order_acquire) >= 10) {
                said.store(now, std::memory_order_release);
                const auto component = l.component.load(std::memory_order_acquire);
                const auto own = component ? read<std::uintptr_t>(component + addr::native_skater::component_animation_holder_offset) : std::optional<std::uintptr_t>{};
                logging::log(Level::info, Channel::skater, "Character room: a skater standing in the room was hidden ({} hidden so far; it is {}the local skater's).",
                             pr.hidden, own && *own == holder ? "" : "not ");
            }
        }
        const std::array<float, 3> s3{scale, scale, scale};
        (void)poke(layout.buffer + sizeof(NativeBone), s3.data(), sizeof(s3));
        return;
    }
    const float scale = hide ? 0.0f : 1.0f;
    if ((b[2].scale[0] == 0.0f) == hide) return;
    for (std::uint32_t i = 0; i < layout.count; ++i) {
        const std::array<float, 3> s3{scale, scale, scale};
        (void)poke(layout.buffer + i * sizeof(NativeBone), s3.data(), sizeof(s3));
    }
}

// A pose that was made and did not reach the picture is said (at most once in ten seconds): a plugin
// that poses the skater otherwise sees nothing, and nothing says why.
void say_not_drawn(const char* why, std::atomic<double>& last) noexcept {
    const double now = now_seconds();
    if (now - last.load(std::memory_order_acquire) < 10) return;
    last.store(now, std::memory_order_release);
    logging::log(Level::warning, Channel::skater, "Plugin animation: a pose was not drawn: {}.", why);
}

// The local skater's pose handed to the renderer: the clip's pose goes in now, over whatever the
// body physics left there, each joint's own lanes only (each bone's 4th lane stays).
static void render_pose(std::uintptr_t animation_interface) noexcept {
    auto& l = live();
    const auto component = l.component.load(std::memory_order_acquire);
    if (!component) return;
    const auto error = GetLastError();
    try {
        const auto holder = read<std::uintptr_t>(component + addr::native_skater::component_animation_holder_offset);
        if (!holder || !*holder || animation_interface != *holder + addr::native_skater::render_animation_interface_offset) {
            observe_preview(animation_interface, true);
            hide_in_room(animation_interface, true);
            SetLastError(error);
            return;
        }
        auto& p = pending();
        std::lock_guard lock(p.mutex);
        p.game.clear(); // only ever what this render wrote over
        // The pose as the renderer is handed it, for a plugin that asks (drawn_pose): read before anything
        // here goes on it. A joint still holding what the last render put on it (the game did not set it
        // again) is given as it was before that.
        if (const double asked = now_seconds(); asked < drawn_pose_until.load(std::memory_order_acquire)) {
            const auto shown = multiplayer::read_native_pose_layout(peek, l.base.load(std::memory_order_acquire), *holder, 512);
            thread_local std::vector<NativeBone> bones;
            thread_local std::vector<Joint> pose;
            bones.resize(skeleton_joints); // (sized to the joints it must have, not to the count read, checked next)
            if (shown.buffer && shown.count == skeleton_joints && peek(shown.buffer, bones.data(), bones.size() * sizeof(NativeBone))) {
                pose.resize(bones.size());
                for (std::size_t i = 0; i < bones.size(); ++i) pose[i] = joint_of(bones[i]);
                if (p.written_buffer == shown.buffer)
                    for (const auto& [joint, written] : p.written)
                        if (joint < pose.size()) pose[joint] = pose_offset::before_delta(pose[joint], written);
                std::lock_guard pose_lock(joints_mutex);
                drawn_pose_now = pose;
                drawn_pose_at = asked;
            }
        }
        const auto count = [](int Probe::*n) {
            auto& pr = probe();
            std::lock_guard probe_lock(pr.mutex);
            ++(pr.*n);
        };
        if ((p.bones.empty() && p.deltas.empty() && p.replay.empty()) || now_seconds() - p.at > 0.1) {
            if (!p.bones.empty() || !p.deltas.empty() || !p.replay.empty()) {
                count(&Probe::stale);
                // (One left behind by a pose that ended long ago is nobody's now.)
                static std::atomic<double> said{-1e9};
                if (now_seconds() - p.at < 5) say_not_drawn("the skater's animation has not been worked out since it was made", said);
            }
            SetLastError(error);
            return;
        }
        const auto layout = multiplayer::read_native_pose_layout(peek, l.base.load(std::memory_order_acquire), *holder, 512);
        if (layout.buffer != p.buffer || layout.count != skeleton_joints || p.last > layout.count || p.first >= p.last) {
            count(&Probe::moved);
            static std::atomic<double> said{-1e9};
            say_not_drawn("the pose the renderer was handed is not the one it was made for", said);
            SetLastError(error);
            return;
        }
        count(&Probe::drawn);
        if (p.written_buffer != layout.buffer || p.written_interface != animation_interface || p.written_component != component)
            p.written.clear();
        p.written_buffer = layout.buffer;
        p.written_interface = animation_interface;
        p.written_component = component;
        if (!p.replay.empty()) {
            // Reference joints can be outside the written interval. Resolve on the complete current
            // skeleton, then publish only the affected range with its unrequested native lanes intact.
            thread_local std::vector<NativeBone> drawn;
            thread_local pose_replay::Written candidate;
            drawn.resize(layout.count);
            if (!peek(layout.buffer, drawn.data(), drawn.size() * sizeof(NativeBone))) {
                SetLastError(error);
                return;
            }
            pose_replay::Range range;
            candidate = p.written;
            if (pose_replay::draw(drawn, p.replay, p.replay_weight, candidate, p.game, range) &&
                poke(layout.buffer + range.first * sizeof(NativeBone), drawn.data() + range.first, p.game.size() * sizeof(NativeBone))) {
                p.written.swap(candidate);
                p.game_first = range.first;
                p.game_buffer = layout.buffer;
                p.game_interface = animation_interface;
            } else p.game.clear();
            SetLastError(error);
            return;
        }
        thread_local std::vector<NativeBone> current;
        current.resize(p.last - p.first);
        if (!peek(layout.buffer + p.first * sizeof(NativeBone), current.data(), current.size() * sizeof(NativeBone))) {
            SetLastError(error);
            return;
        }
        p.game = current;
        if (!p.deltas.empty()) {
            for (const auto& d : p.deltas) {
                if (d.joint < p.first || d.joint >= p.last) continue;
                auto& b = current[d.joint - p.first];
                auto was = std::find_if(p.written.begin(), p.written.end(), [&](const auto& w) { return w.first == d.joint; });
                const auto before = pose_offset::before_delta(joint_of(b), was != p.written.end() ? std::optional(was->second) : std::nullopt);
                const auto after = pose_offset::apply(before, d);
                // As a broken clip writes nothing: a joint the renderer cannot draw is left as the game set it.
                if (!anim_studio::finite(after)) continue;
                std::memcpy(b.scale.data(), after.scale.data(), 12);
                b.rotation = after.rotation;
                std::memcpy(b.position.data(), after.position.data(), 12);
                if (was == p.written.end()) was = p.written.insert(p.written.end(), {d.joint, {}});
                was->second = {before, joint_of(b)};
            }
        } else {
            for (std::size_t i = 0; i < current.size(); ++i) {
                std::memcpy(current[i].scale.data(), p.bones[i].scale.data(), 12);
                current[i].rotation = p.bones[i].rotation;
                std::memcpy(current[i].position.data(), p.bones[i].position.data(), 12);
            }
        }
        if (poke(layout.buffer + p.first * sizeof(NativeBone), current.data(), current.size() * sizeof(NativeBone))) {
            p.game_first = p.first;
            p.game_buffer = layout.buffer;
            p.game_interface = animation_interface;
            // In the room the pose is left in the buffer once it is drawn, as it was before a drawn pose was
            // taken back off (on_drawn). The game goes on to this buffer after the renderer has copied it to
            // decide whether the skater is in the picture at all: with his placement given back, he stood a
            // kilometre from the camera again, and the room showed his board and no skater. The animation
            // update puts the game's own placement back before the body physics reads it (room_written).
            if (room_shown.load(std::memory_order_acquire) && p.first <= placement_joint && p.deltas.empty()) p.game.clear();
        } else {
            p.game.clear();
        }
    } catch (...) {
    }
    SetLastError(error);
}
// The local skater's pose buffer as it is now, from his component (with `animation_interface`: only when that is his):
// none when it is not there or is not of the 395 joints. May throw, as read_native_pose_layout.
static multiplayer::NativePoseLayout skater_pose_buffer(std::uintptr_t component, std::uintptr_t base, std::uintptr_t animation_interface = 0) {
    const auto holder = read<std::uintptr_t>(component + addr::native_skater::component_animation_holder_offset);
    if (!holder || !*holder || (animation_interface && animation_interface != *holder + addr::native_skater::render_animation_interface_offset)) return {};
    const auto layout = multiplayer::read_native_pose_layout(peek, base, *holder, 512);
    if (!layout.buffer || layout.count != skeleton_joints) return {};
    return layout;
}
// The joints asked for, read from the pose as the renderer is handed it (shown_now): after render_pose() put everything
// of ours on it.
static void read_shown(std::uintptr_t animation_interface) noexcept {
    const double now = now_seconds();
    if (now >= shown_until.load(std::memory_order_acquire)) return;
    auto& l = live();
    const auto component = l.component.load(std::memory_order_acquire);
    if (!component || room_shown.load(std::memory_order_acquire)) return;
    const auto error = GetLastError();
    try {
        if (const auto layout = skater_pose_buffer(component, l.base.load(std::memory_order_acquire), animation_interface); layout.buffer) {
            thread_local std::vector<NativeBone> bones;
            thread_local std::vector<Joint> pose;
            thread_local std::vector<std::pair<std::uint16_t, Joint>> read_now;
            bones.resize(layout.count);
            if (peek(layout.buffer, bones.data(), bones.size() * sizeof(NativeBone))) {
                pose.resize(bones.size());
                for (std::size_t i = 0; i < bones.size(); ++i) pose[i] = joint_of(bones[i]);
                const std::span<const Joint> view(pose.data(), pose.size());
                const auto placement = anim_studio::world(view, placement_joint);
                thread_local std::vector<std::uint16_t> wanted;
                {
                    std::lock_guard lock(joints_mutex);
                    wanted.assign(shown_read.begin(), shown_read.end());
                }
                read_now.clear();
                for (const auto index : wanted)
                    if (index < view.size())
                        if (const auto w = anim_studio::world(view, index); anim_studio::finite(w)) read_now.emplace_back(index, w);
                if (anim_studio::finite(placement)) {
                    std::lock_guard lock(joints_mutex);
                    shown_before.swap(shown_now);
                    shown_before_placement = shown_placement, shown_before_at = shown_at;
                    shown_now.swap(read_now);
                    shown_placement = placement, shown_at = now;
                }
            }
        }
    } catch (...) {
    }
    SetLastError(error);
}
// A turn of the body whose render was never drawn (no on_drawn came for it) is over as the next render of that skater starts,
// before a pose here reads the buffer: the Hips under it go back only if the turned ones are still there. Put back later, by a
// render that turned nothing, they went over a newer pose.
static void settle_body_turn(std::uintptr_t animation_interface) noexcept {
    const auto error = GetLastError();
    try {
        auto& p = pending();
        std::lock_guard lock(p.mutex);
        if (const auto left = body_written.take(animation_interface)) {
            auto& l = live();
            const auto component = l.component.load(std::memory_order_acquire);
            const auto layout = component ? skater_pose_buffer(component, l.base.load(std::memory_order_acquire), animation_interface)
                                          : multiplayer::NativePoseLayout{};
            const auto at = layout.buffer + hips_joint * sizeof(NativeBone);
            NativeBone now{};
            if (layout.buffer && peek(at, &now, sizeof(now)) && left->still_there(at, now)) (void)poke(at, &left->game, sizeof(NativeBone));
        }
    } catch (...) {
    }
    SetLastError(error);
}
// The body turned (turn_drawn_body) on the pose handed to the renderer, after everything above went on it: the Hips joint
// turned about the world's up where it stands, so all of the body under it goes round. Not in the character room, which
// places the skater itself.
static void render_body_turn(std::uintptr_t animation_interface) noexcept {
    const float yaw = body_turn.load(std::memory_order_acquire);
    if (yaw == 0 || now_seconds() > body_turn_until.load(std::memory_order_acquire) || room_shown.load(std::memory_order_acquire)) return;
    auto& l = live();
    const auto component = l.component.load(std::memory_order_acquire);
    if (!component) return;
    const auto error = GetLastError();
    try {
        const auto layout = skater_pose_buffer(component, l.base.load(std::memory_order_acquire), animation_interface);
        std::array<NativeBone, hips_joint + 1u> bones{};
        if (layout.buffer && peek(layout.buffer, bones.data(), sizeof(bones))) {
            auto& p = pending();
            std::lock_guard lock(p.mutex);
            // (Never on top of an earlier turn: settle_body_turn took that off as this render started.)
            const auto& hips = bones[hips_joint];
            std::array<Joint, hips_joint + 1u> pose;
            for (std::size_t i = 0; i < pose.size(); ++i) pose[i] = joint_of(bones[i]);
            const auto above = world(std::span<const Joint>(pose.data(), pose.size()), static_cast<std::uint16_t>(parent(hips_joint)));
            const Quat turn{0, std::sin(yaw * 0.5f), 0, std::cos(yaw * 0.5f)};
            auto turned = hips;
            // (The Hips' turn in the world, turned about the world's up and taken back into their parent's frame.)
            turned.rotation = normalised(multiply(conjugate(above.rotation), multiply(turn, multiply(above.rotation, hips.rotation))));
            const auto at = layout.buffer + hips_joint * sizeof(NativeBone);
            if (finite(above) && finite(joint_of(turned)) && poke(at, &turned, sizeof(NativeBone)))
                body_written.wrote(animation_interface, at, hips, turned);
        }
    } catch (...) {
    }
    SetLastError(error);
}
std::atomic<DrawnPoseListener> drawn_pose_listener{};
// Whether render_pose just put a pose on this skater (`game` is only ever what this render wrote over).
static bool pose_went_on(std::uintptr_t animation_interface) noexcept {
    auto& p = pending();
    std::lock_guard lock(p.mutex);
    return !p.game.empty() && p.game_interface == animation_interface;
}
void on_render(std::uintptr_t animation_interface) noexcept {
    settle_body_turn(animation_interface);
    const auto listener = drawn_pose_listener.load(std::memory_order_acquire);
    if (listener) listener(animation_interface, false);
    render_pose(animation_interface);
    if (listener && pose_went_on(animation_interface)) listener(animation_interface, true);
    render_body_turn(animation_interface);
    read_shown(animation_interface);
}

// The renderer has copied the pose: the buffer gets back what the game had there.
void on_drawn(std::uintptr_t animation_interface) noexcept {
    const auto error = GetLastError();
    try {
        auto& p = pending();
        std::lock_guard lock(p.mutex);
        // The body's turn first: it went on after the pose below, and the Hips it was put on may be that pose's.
        if (const auto turned = body_written.take(animation_interface)) (void)poke(turned->at, &turned->game, sizeof(NativeBone));
        if (!p.game.empty() && animation_interface == p.game_interface &&
            poke(p.game_buffer + p.game_first * sizeof(NativeBone), p.game.data(), p.game.size() * sizeof(NativeBone)))
            p.written.clear(); // A completed restore makes a later matching native value genuine, not an old overlay.
        p.game.clear();
        if (const auto turned = board_written.take(animation_interface)) (void)poke(turned->at, &turned->game, sizeof(NativeBone));
    } catch (...) {
    }
    SetLastError(error);
}

// The board as the game had it before the mount of the render that has just run on this thread went on
// (take_board_before_mount).
struct BoardBefore {
    std::uintptr_t animation_interface{};
    std::array<NativeBone, board_bones> bones{};
};
thread_local BoardBefore board_before;

constexpr std::size_t board_place = 1; // the rig's bone that places the board in the world
// The local board's pose buffer, none when it is not the 16-bone rig. May throw, as read_native_pose_layout.
static std::uintptr_t board_pose_buffer(std::uintptr_t holder) {
    const auto layout = multiplayer::read_native_pose_layout(peek, live().base.load(std::memory_order_acquire), holder, 64);
    return layout.count == board_bones ? layout.buffer : 0;
}
// As settle_body_turn, for the board's turn: before anything here reads the board.
static void settle_board_turn(std::uintptr_t animation_interface, std::uintptr_t holder) {
    std::lock_guard lock(pending().mutex);
    const auto left = board_written.take(animation_interface);
    if (!left) return;
    const auto buffer = board_pose_buffer(holder);
    const auto at = buffer + board_place * sizeof(NativeBone);
    NativeBone now{};
    if (buffer && peek(at, &now, sizeof(now)) && left->still_there(at, now)) (void)poke(at, &left->game, sizeof(NativeBone));
}
// The board in the skater's hands goes round with the body drawn turned (render_body_turn): the whole rig, about the world's
// up through the hips, on the pose handed to the renderer and taken off once it is copied (on_drawn). One that is not in the
// hands stays where it is. The hips and the hands are read here from the skater's pose as the game has it, rather than kept
// from his render: that may come after the board's in a frame, and the board then trailed him by one.
static void render_board_turn(std::uintptr_t animation_interface, std::uintptr_t holder) {
    const float yaw = body_turn.load(std::memory_order_acquire);
    const double now = now_seconds();
    if (yaw == 0 || now > body_turn_until.load(std::memory_order_acquire) || room_shown.load(std::memory_order_acquire)) return;
    auto& l = live();
    const auto component = l.component.load(std::memory_order_acquire);
    if (!component) return;
    const auto skater = skater_pose_buffer(component, l.base.load(std::memory_order_acquire));
    const auto buffer = board_pose_buffer(holder);
    constexpr auto left_hand = arm_reach::left_chain.back(), right_hand = arm_reach::right_chain.back();
    static_assert(left_hand > right_hand);
    thread_local std::array<NativeBone, left_hand + 1u> bones;
    std::array<NativeBone, board_bones> board{};
    if (!skater.buffer || !buffer || !peek(skater.buffer, bones.data(), sizeof(bones)) || !peek(buffer, board.data(), sizeof(board))) return;
    std::lock_guard lock(pending().mutex);
    if (const auto* turned = body_written.held(); turned && turned->still_there(skater.buffer + hips_joint * sizeof(NativeBone), bones[hips_joint]))
        bones[hips_joint] = turned->game;
    thread_local std::array<Joint, left_hand + 1u> pose;
    for (std::size_t i = 0; i < pose.size(); ++i) pose[i] = joint_of(bones[i]);
    const std::span<const Joint> view(pose.data(), pose.size());
    const auto hips = world(view, hips_joint);
    const std::array<Vec3, 2> hands{world(view, right_hand).position, world(view, left_hand).position};
    // (The mount, then the deck and both trucks, which hang on it; board_pose.h numbers the rig.)
    const auto placed = board_parent(board);
    const auto mount = compose(placed, joint_of(board[board_mount]));
    const std::array<Vec3, 4> parts{mount.position, compose(mount, joint_of(board[3])).position, compose(mount, joint_of(board[4])).position,
                                    compose(mount, joint_of(board[8])).position};
    static CarriedBoard carried; // under the lock
    const float weight = carried.step(hand_from_board(hands, parts), now);
    if (weight <= 0 || !finite(hips) || !finite(placed)) return;
    const auto local = relative(joint_of(board[0]), turned_about(placed, hips.position, yaw * weight));
    if (!finite(local)) return;
    auto turned = board[board_place];
    turned.rotation = local.rotation;
    std::memcpy(turned.position.data(), local.position.data(), 12);
    const auto at = buffer + board_place * sizeof(NativeBone);
    if (!poke(at, &turned, sizeof(NativeBone))) return;
    board_written.wrote(animation_interface, at, board[board_place], turned);
    // (A plugin that reads the board reads the game's, as with a mount.)
    if (board_before.animation_interface != animation_interface) board_before = {animation_interface, board};
}

// The board's pose, just before it goes to the renderer: the whole rig moved so its mount lands where
// the clip has it.
void on_board_render(std::uintptr_t animation_interface, std::uintptr_t /*render_data*/) noexcept {
    auto& l = live();
    const auto error = GetLastError();
    try {
        const auto bh = l.board_holder.load(std::memory_order_acquire);
        if (!bh || animation_interface != bh + addr::native_skater::render_animation_interface_offset) {
            observe_preview(animation_interface, false);
            hide_in_room(animation_interface, false);
            SetLastError(error);
            return;
        }
        settle_board_turn(animation_interface, bh);
        Joint target;
        float weight{};
        thread_local std::vector<BoardMount::Bone> placed; // the render thread's, kept between frames
        placed.clear();
        {
            auto& pb = pending_board();
            std::lock_guard lock(pb.mutex);
            if (pb.weight > 0 && now_seconds() - pb.at < 0.1) {
                target = pb.mount;
                weight = pb.weight;
                placed = pb.bones;
            }
        }
        // The trucks and wheels (every bone under the deck's mount) as they were when a clip took the
        // board: the game's board physics goes on moving them for its own deck, which the clip turns and
        // flips somewhere else, and they shook. Held, they ride the deck. The render thread's own.
        static std::array<NativeBone, board_bones> held{};
        static bool holding = false;
        // What the last render left in the board's pose, and the game's own board under it: a pose that comes
        // by again still holding it (the game did not set the board again) is the game's as it was then, not a
        // board of the game's to mount from or to give a plugin as the game's.
        static std::array<NativeBone, board_bones> written{}, under{};
        static bool wrote = false;
        board_before.animation_interface = 0;
        if (weight <= 0) holding = wrote = false;
        if (weight > 0) {
            const auto layout = multiplayer::read_native_pose_layout(peek, l.base.load(std::memory_order_acquire), bh, 64);
            std::array<NativeBone, board_bones> b{};
            if (layout.buffer && layout.count == board_bones && peek(layout.buffer, b.data(), sizeof(b))) {
                if (wrote && std::memcmp(&b[1], &written[1], sizeof(NativeBone) * (board_bones - 1)) == 0) b = under;
                else under = b;
                // The board a plugin reads (reskate.board.bones) is the game's: a plugin that works its mount
                // out from the game's board (a trick's edit on top of it) was handed its own board of the frame
                // before, and the edit went on top of itself each tick (reported 2026-11-17: the wrong tricks).
                board_before.animation_interface = animation_interface;
                board_before.bones = under;
                if (!holding) {
                    held = b;
                    holding = true;
                }
                // The deck's mount too: placed from a mount the physics had moved, the deck and the
                // trucks under it came apart.
                for (std::uint32_t i = board_mount; i < board_bones; ++i) b[i] = held[i];
                // A plugin's own places for bones under the mount (the trucks set at rest on the deck, a truck
                // turned by a key): held as taken, a truck stood however the game's board physics had it at
                // that moment, and a board taken while its trucks were turned kept them hanging off the deck.
                for (const auto& bone : placed) {
                    if (bone.bone <= board_mount || bone.bone >= board_bones) continue;
                    auto& place = b[bone.bone];
                    if (bone.rotation) place.rotation = *bone.rotation;
                    if (bone.position) std::memcpy(place.position.data(), bone.position->data(), 12);
                }
                (void)poke(layout.buffer + board_mount * sizeof(NativeBone), &b[board_mount], (board_bones - board_mount) * sizeof(NativeBone));
                const auto now_mount = compose(board_parent(b), joint_of(b[board_mount]));
                Joint want = target;
                want.rotation = slerp(now_mount.rotation, target.rotation, weight);
                for (std::size_t i = 0; i < 3; ++i) want.position[i] = now_mount.position[i] + (target.position[i] - now_mount.position[i]) * weight;
                want.scale = now_mount.scale;
                const auto mount_local = joint_of(b[board_mount]);
                const auto root_world = compose(want, relative(mount_local, Joint{}));
                const auto root_local = relative(joint_of(b[0]), root_world);
                if (finite(root_local)) {
                    auto& r = b[1];
                    r.rotation = root_local.rotation;
                    std::memcpy(r.position.data(), root_local.position.data(), 12);
                    (void)poke(layout.buffer + sizeof(NativeBone), &r, sizeof(NativeBone));
                }
                written = b;
                wrote = true;
            }
        }
        render_board_turn(animation_interface, bh);
    } catch (...) {
    }
    SetLastError(error);
}

bool hooked{};
std::string failure;
std::uint64_t serial{};
// The skater's board (its own entity, with a 16-bone rig): its animation holder. Client thread.
void watch_board(std::uintptr_t base, std::uintptr_t component) {
    std::uintptr_t holder{};
    try {
        const auto collection = read<std::uintptr_t>(component + 0x18).value_or(0);
        const auto entity = collection ? read<std::uintptr_t>(collection).value_or(0) : 0;
        if (entity) holder = multiplayer::read_native_board(peek, base, entity).holder;
    } catch (...) {}
    live().board_holder.store(holder, std::memory_order_release);
}
// The skater's animation listened to, once something here is wanted (tick, turn_drawn_body). Client thread.
void listen(std::uintptr_t base) {
    if (hooked || !base) return;
    std::string detail;
    if (multiplayer::install_entity_hooks(base, detail)) {
        multiplayer::set_pose_override_listener(&on_animation);
        multiplayer::set_pose_override_render_listener(&on_render);
        multiplayer::set_pose_override_drawn_listener(&on_drawn);
        multiplayer::set_pose_override_board_listener(&on_board_render);
        multiplayer::set_local_pose_filter(&on_send);
        hooked = true;
        logging::write(Level::info, Channel::skater, "Plugin animation: listening to the skater's animation.");
    } else failure = "the animation hook is unavailable: " + detail;
}
}

void watch_room(bool on) noexcept { room_watch.store(on, std::memory_order_release); }
bool room_skater_seen() noexcept { return now_seconds() - room_seen_at.load(std::memory_order_acquire) < 0.5; }
bool shown_in_room() noexcept { return room_shown.load(std::memory_order_acquire); }
std::array<float, 3> room_floor_spot() noexcept { return {room_spot[0], room_floor, room_spot[2]}; }
void show_in_room(bool on) noexcept {
    if (room_shown.exchange(on, std::memory_order_acq_rel) && !on) room_restore_until.store(now_seconds() + 3, std::memory_order_release);
}
void play(std::optional<Play> clip) {
    plan_draft.play = std::move(clip);
    plan_draft.started = now_seconds();
    plan_draft.from = plan_draft.play ? plan_draft.play->at : 0;
    plan_draft.held = plan_draft.play && plan_draft.play->paused ? std::optional(plan_draft.from) : std::nullopt;
    plan_draft.serial = ++serial;
    publish();
}
std::optional<float> play_time() {
    if (!plan_draft.play || !plan_draft.play->clip) return std::nullopt;
    if (plan_draft.held) return plan_draft.held;
    const auto& p = *plan_draft.play;
    const float run = plan_draft.from + static_cast<float>(now_seconds() - plan_draft.started) * std::max(p.speed, 0.05f);
    const float length = p.clip->duration();
    if (p.loop && length > 0) return std::fmod(run, length);
    return std::min(run, length);
}
void seek(float seconds) {
    if (!plan_draft.play || !plan_draft.play->clip) return;
    const float t = std::clamp(seconds, 0.0f, plan_draft.play->clip->duration());
    if (plan_draft.held) plan_draft.held = t;
    else {
        // Playing on from there, already blended in.
        plan_draft.from = t;
        plan_draft.started = now_seconds() - std::max(plan_draft.play->blend, 0.0f);
        if (plan_draft.play->speed > 0) plan_draft.from -= std::max(plan_draft.play->blend, 0.0f) * plan_draft.play->speed;
    }
    publish();
}
void pause(bool paused) {
    if (!plan_draft.play || !plan_draft.play->clip || paused == plan_draft.held.has_value()) return;
    if (paused) plan_draft.held = play_time();
    else {
        const float t = *plan_draft.held;
        plan_draft.held.reset();
        seek(t);
        return;
    }
    publish();
}
bool playing() noexcept {
    return plan_draft.play.has_value() && finished_serial.load(std::memory_order_acquire) != plan_draft.serial;
}
void pose(std::vector<PoseOffset> offsets, float weight, Shown shown, bool still) {
    // For the others alone: kept beside the pose drawn here, which it leaves as it is.
    if (shown == Shown::others) {
        plan_draft.others_offsets = std::move(offsets);
        plan_draft.others_weight = weight;
        plan_draft.others_until = plan_draft.others_offsets.empty() ? 0 : now_seconds() + 0.3;
        publish();
        return;
    }
    // (Let go for everyone: the others' own pose with it.)
    if (offsets.empty() && shown == Shown::everyone) {
        plan_draft.others_offsets.clear();
        plan_draft.others_until = 0;
    }
    plan_draft.offsets = std::move(offsets);
    plan_draft.offsets_weight = weight;
    plan_draft.offsets_shown = shown;
    plan_draft.offsets_still = still;
    plan_draft.offsets_until = plan_draft.offsets.empty() ? 0 : now_seconds() + 0.3;
    publish();
}
void reach(std::optional<arm_reach::Goal> goal, Shown shown) {
    plan_draft.reach = std::move(goal);
    plan_draft.reach_shown = shown;
    plan_draft.reach_until = plan_draft.reach ? now_seconds() + 0.3 : 0;
    publish();
}
bool take_board_before_mount(std::uintptr_t animation_interface, std::array<Joint, 16>& out) noexcept {
    if (!animation_interface || board_before.animation_interface != animation_interface) return false;
    board_before.animation_interface = 0;
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = joint_of(board_before.bones[i]);
    return true;
}
void board_mount(std::optional<BoardMount> mount) {
    plan_draft.board_mount = std::move(mount);
    plan_draft.board_mount_until = plan_draft.board_mount ? now_seconds() + 0.3 : 0;
    publish();
}
void carry(std::optional<carry::Goal> goal, bool push_straightens, Shown shown) {
    plan_draft.carry = std::move(goal);
    plan_draft.carry_push = push_straightens;
    plan_draft.carry_shown = shown;
    plan_draft.carry_until = plan_draft.carry ? now_seconds() + 0.3 : 0;
    publish();
}
std::optional<PreviewPose> preview_pose(bool skater) {
    const double now = now_seconds();
    preview_until.store(now + 0.5, std::memory_order_release);
    std::lock_guard lock(preview_mutex);
    const auto& sample = preview_samples[skater ? 1 : 0];
    if (now - sample.at > 0.25) return std::nullopt;
    return PreviewPose{sample.place, now - sample.at, sample.sequence};
}
std::uintptr_t preview_board_entity() {
    const double now = now_seconds();
    preview_until.store(now + 0.5, std::memory_order_release);
    std::lock_guard lock(preview_mutex);
    const auto& sample = preview_samples[0];
    return now - sample.at <= 0.25 ? sample.entity : 0;
}
std::optional<Joint> joint(std::uint16_t index) {
    if (index >= 395) return std::nullopt;
    const double now = now_seconds();
    std::erase_if(joints_asked, [&](const auto& asked) { return now - asked.second > 2.0; });
    const auto asked = std::find_if(joints_asked.begin(), joints_asked.end(), [&](const auto& a) { return a.first == index; });
    if (asked != joints_asked.end()) asked->second = now;
    else joints_asked.emplace_back(index, now);      // (any of the 395: there was a limit of 32 until 2026-11-17)
    std::vector<std::uint16_t> read;
    for (const auto& a : joints_asked) read.push_back(a.first);
    std::sort(read.begin(), read.end());
    if (read != plan_draft.joints_read || plan_draft.joints_until < now + 1.0) {
        {
            std::lock_guard lock(joints_mutex);
            shown_read = read;
        }
        shown_until.store(now + 2.0, std::memory_order_release);
        plan_draft.joints_read = std::move(read);
        plan_draft.joints_until = now + 2.0;
        publish();
    }
    std::lock_guard lock(joints_mutex);
    for (const auto& [at, w] : joints_now)
        if (at == index) return w;
    return std::nullopt;
}
// The placement (joint 1 in the world) in the local skater's pose buffer as it is now: the game's, after
// the body physics that ran since the animation update. Empty without a skater or in the character room, or when
// the buffer was being written as it was read (a render putting a pose on it, or the game): read twice, the two the same.
static std::optional<Joint> placement_in_buffer() noexcept {
    if (room_shown.load(std::memory_order_acquire)) return std::nullopt;
    auto& l = live();
    const auto component = l.component.load(std::memory_order_acquire);
    const auto base = l.base.load(std::memory_order_acquire);
    if (!component || !base) return std::nullopt;
    try {
        const auto layout = skater_pose_buffer(component, base);
        if (!layout.buffer) return std::nullopt;
        std::array<NativeBone, 2> b{}, again{};
        if (!peek(layout.buffer, b.data(), sizeof(b)) || !peek(layout.buffer, again.data(), sizeof(again)) ||
            std::memcmp(b.data(), again.data(), sizeof(b)) != 0)
            return std::nullopt;
        const auto placed = compose(joint_of(b[0]), joint_of(b[1]));
        if (!finite(placed)) return std::nullopt;
        return placed;
    } catch (...) {
        return std::nullopt;
    }
}
// The joint as drawn last (shown_now), if it was drawn in the last 0.1 s, carried on with the skater as it went from the
// pose drawn before it to that one (its placement's move between the two, once more): where it will be drawn next. Only
// from what was drawn: the placement in the pose buffer read at the client's tick is not the one drawn, and running
// sideways the two were tens of centimetres apart, the object beside the hand (2026-12-17).
static std::optional<Joint> shown_joint(std::uint16_t index, double now) {
    std::lock_guard lock(joints_mutex);
    if (now - shown_at > 0.1) return std::nullopt;
    for (const auto& [at, w] : shown_now) {
        if (at != index) continue;
        Joint next = w;
        const double step = shown_at - shown_before_at;
        if (step > 0.0 && step < 0.1) {
            const float dx = shown_placement.position[0] - shown_before_placement.position[0], dy = shown_placement.position[1] - shown_before_placement.position[1],
                        dz = shown_placement.position[2] - shown_before_placement.position[2];
            if (dx * dx + dy * dy + dz * dz <= 1.0f) next.position = {w.position[0] + dx, w.position[1] + dy, w.position[2] + dz};
        }
        return next;
    }
    return std::nullopt;
}
std::optional<Joint> joint_as_drawn(std::uint16_t index) {
    auto w = joint(index); // (asked for: read from the pose drawn as well from now on)
    if (!w) return w;
    Joint was;
    const double asked = now_seconds();
    if (const auto shown = shown_joint(index, asked)) {
        // (Where it will be drawn next: no placement read now to move it by.)
        return shown;
    } else {
        // (The joint and the placement of the same animation update: on_animation may have swapped both in since.)
        std::lock_guard lock(joints_mutex);
        if (!joints_placement_valid) return w;
        was = joints_placement;
        for (const auto& [at, j] : joints_now)
            if (at == index) { w = j; break; }
    }
    const auto now = placement_in_buffer();
    if (!now) return w;
    const float dx = now->position[0] - was.position[0], dy = now->position[1] - was.position[1], dz = now->position[2] - was.position[2];
    if (!(dx * dx + dy * dy + dz * dz <= 4.0f)) return w;
    const auto moved = compose(*now, relative(was, *w));
    return finite(moved) ? moved : *w;
}
std::optional<Joint> joint_led(std::uint16_t index, float lead) {
    const auto drawn = joint_as_drawn(index);
    if (!drawn) return drawn;
    Joint now_joint, before_joint, now_place, before_place;
    {
        std::lock_guard lock(joints_mutex);
        // (From the last two poses drawn where they are there, else from the animation's two.)
        const auto take = [&](const std::vector<std::pair<std::uint16_t, Joint>>& later, const std::vector<std::pair<std::uint16_t, Joint>>& earlier,
                              const Joint& later_place, const Joint& earlier_place) {
            const auto is_index = [&](const auto& j) { return j.first == index; };
            const auto later_it = std::find_if(later.begin(), later.end(), is_index);
            const auto earlier_it = std::find_if(earlier.begin(), earlier.end(), is_index);
            if (later_it == later.end() || earlier_it == earlier.end()) return false;
            now_joint = later_it->second, before_joint = earlier_it->second;
            now_place = later_place, before_place = earlier_place;
            return true;
        };
        const bool shown_fresh = now_seconds() - shown_at <= 0.1 && shown_at - shown_before_at < 0.1 && shown_at > shown_before_at;
        if (!(shown_fresh && take(shown_now, shown_before, shown_placement, shown_before_placement))) {
            if (!joints_placement_valid || !joints_before_valid || joints_at - joints_before_at >= 0.1 || joints_at - joints_before_at <= 0.0) return drawn;
            if (!take(joints_now, joints_before, joints_placement, joints_before_placement)) return drawn;
        }
    }
    // The joint against the skater's placement in each update, and its motion from the one to the other (in its own
    // frame then).
    const auto was = relative(before_place, before_joint), is = relative(now_place, now_joint);
    auto step = relative(was, is);
    const float k = (was.scale[0] + was.scale[1] + was.scale[2]) / 3.0f;
    const float metres = std::sqrt(step.position[0] * step.position[0] + step.position[1] * step.position[1] + step.position[2] * step.position[2]) * k;
    lead = std::clamp(lead, 0.0f, 1.0f);
    if (!(lead > 0.0f) || !(metres <= 0.5f)) return drawn;
    // `lead` of it again: the step's move that much, its turn that much of the way from none (its scale none).
    step.position = {step.position[0] * lead, step.position[1] * lead, step.position[2] * lead};
    auto& q = step.rotation;
    if (q[3] < 0) q = {-q[0], -q[1], -q[2], -q[3]};
    q = normalised({q[0] * lead, q[1] * lead, q[2] * lead, 1.0f - lead + q[3] * lead});
    step.scale = {1, 1, 1};
    // Ahead of the joint as drawn (moved with the placement as it is now).
    const auto led = compose(*drawn, step);
    return anim_studio::finite(led) ? led : *drawn;
}
std::vector<Joint> local_pose() {
    const double now = now_seconds();
    if (plan_draft.local_pose_until < now + 1.0) {
        plan_draft.local_pose_until = now + 2.0;
        publish();
    }
    std::lock_guard lock(joints_mutex);
    if (now - local_pose_at > 0.5) return {}; // (no skater animating: an old pose is not his now)
    return local_pose_now;
}
std::vector<Joint> drawn_pose() {
    const double now = now_seconds();
    // (The renders are listened to while the animation's pose is asked for.)
    if (plan_draft.local_pose_until < now + 1.0) {
        plan_draft.local_pose_until = now + 2.0;
        publish();
    }
    drawn_pose_until.store(now + 2.0, std::memory_order_release);
    std::lock_guard lock(joints_mutex);
    if (now - drawn_pose_at > 0.5) return {}; // (no skater drawn: an old pose is not his now)
    return drawn_pose_now;
}
std::optional<arm_reach::Placed> hand(arm_reach::Hand side) {
    const auto at = joint(arm_reach::chain(side).back());
    if (!at) return std::nullopt;
    return arm_reach::Placed{at->position, at->rotation, at->scale[0]};
}
void set_replacements(std::vector<Replacement> list) {
    plan_draft.replacements = std::move(list);
    publish();
}
bool record(float seconds) {
    if (record_running.load(std::memory_order_acquire) || !(seconds > 0)) return false;
    plan_draft.record_seconds = std::min(seconds, 10.0f);
    plan_draft.record_serial = ++serial;
    publish();
    return true;
}
bool recording() noexcept {
    return record_running.load(std::memory_order_acquire) || (plan_draft.record_seconds > 0 && live().record_serial.load(std::memory_order_acquire) != plan_draft.record_serial);
}
std::shared_ptr<const Clip> take_recording() {
    std::lock_guard lock(recorded_mutex);
    return std::exchange(recorded, {});
}
std::string current_trick() noexcept {
    const auto component = live().component.load(std::memory_order_acquire);
    return component ? trick_of(component) : std::string{};
}

void tick(std::uintptr_t base, std::uintptr_t component, bool allowed) {
    auto& l = live();
    if (component && base) watch_board(base, component);
    if (component != l.component.load(std::memory_order_acquire)) {
        l.base.store(base, std::memory_order_release);
        l.component.store(component, std::memory_order_release);
    }
    if (allowed != plan_draft.allowed) {
        plan_draft.allowed = allowed;
        publish();
    }
    {
        static double next_probe = 0;
        const double t = now_seconds();
        if (plan_draft.play && t >= next_probe) {
            next_probe = t + 2;
            auto& pr = probe();
            std::lock_guard probe_lock(pr.mutex);
            if (pr.updates || pr.drawn || pr.stale || pr.moved)
                logging::log(Level::info, Channel::skater,
                             "Clip pose (2 s): {} updates, {} renders drew it, {} stale, {} on another buffer, {} room hides; root scale {:.4f}..{:.4f}, "
                             "placement {:.4f}..{:.4f}, hips {:.4f}..{:.4f} at height {:.3f}..{:.3f}; clip time {:.3f}..{:.3f}; head to foot {:.3f}..{:.3f} m; "
                             "most in one update: hips {:.3f} m, head to foot {:.3f} m; most changed coming in {}, written {}; live placement {:.3f}..{:.3f} m above the ground, hips {:.3f}..{:.3f} m above it{}",
                             pr.updates, pr.drawn, pr.stale, pr.moved, pr.hidden, pr.root_scale[0], pr.root_scale[1], pr.place_scale[0],
                             pr.place_scale[1], pr.hips_scale[0], pr.hips_scale[1], pr.hips_y[0], pr.hips_y[1], pr.times[0], pr.times[1],
                             pr.size[0], pr.size[1], pr.hips_step, pr.size_step, Probe::worst(pr.in_turn, pr.in_move),
                             Probe::worst(pr.out_turn, pr.out_move), pr.place_above[0], pr.place_above[1], pr.hips_above[0], pr.hips_above[1],
                             room_shown.load(std::memory_order_acquire) ? " (in the room)" : "");
            pr.reset();
        }
    }
    // A play that finished is over.
    if (plan_draft.play && finished_serial.load(std::memory_order_acquire) == plan_draft.serial) {
        plan_draft.play.reset();
        publish();
    }
    const double now = now_seconds();
    const bool wanted = plan_draft.play || !plan_draft.replacements.empty() || recording() ||
                        (plan_draft.reach && now < plan_draft.reach_until) || (plan_draft.carry && now < plan_draft.carry_until) ||
                        now < plan_draft.joints_until || now < preview_until.load(std::memory_order_acquire) ||
                        (!plan_draft.offsets.empty() && now < plan_draft.offsets_until) ||
                        (!plan_draft.others_offsets.empty() && now < plan_draft.others_until) || room_watch.load(std::memory_order_acquire) ||
                        room_shown.load(std::memory_order_acquire) || now < room_restore_until.load(std::memory_order_acquire);
    if (wanted) listen(base);
}

void turn_drawn_body(float yaw, std::uintptr_t base, std::uintptr_t component) {
    if (!std::isfinite(yaw) || yaw == 0) {
        body_turn.store(0, std::memory_order_release);
        body_turn_until.store(0, std::memory_order_release);
        return;
    }
    body_turn.store(yaw, std::memory_order_release);
    body_turn_until.store(now_seconds() + 0.3, std::memory_order_release);
    // (The same skater and board tick() is given, for when no plugin runs it; see turn_drawn_body.)
    auto& l = live();
    if (component && base) watch_board(base, component);
    if (component && base && component != l.component.load(std::memory_order_acquire)) {
        l.base.store(base, std::memory_order_release);
        l.component.store(component, std::memory_order_release);
    }
    listen(l.base.load(std::memory_order_acquire));
}

void set_drawn_pose_listener(DrawnPoseListener listener) noexcept { drawn_pose_listener.store(listener, std::memory_order_release); }

std::string status() {
    if (!hooked) return failure.empty() ? "not hooked (no clip asked for yet)" : failure;
    return std::format("hooked; {}playing, {} replacement(s){}", playing() ? "" : "not ", plan_draft.replacements.size(),
                       recording() ? ", recording" : "");
}
}
