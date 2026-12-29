#include "board_pose.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Vfs/board_shapes.h"
#include "Extension/AnimationStudio/anim_core.h"
#include "Extension/AnimationStudio/pose_math.h"
#include "Extension/Multiplayer/Remote/native_pose_layout.h"
#include "Extension/Multiplayer/Remote/native_skater.h"
#include "Extension/Skater/sent_board.h"
#include "Extension/Skater/skater_animation.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace dingosdk::board_pose {
namespace {
using anim_studio::conjugate;
using anim_studio::multiply;
using anim_studio::normalised;
using anim_studio::rotate;
constexpr int place_bone = 1, mount_bone = 2;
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
template <class T> std::optional<T> read_value(std::uintptr_t address) noexcept {
    T value{};
    if (!peek(address, &value, sizeof(T))) return std::nullopt;
    return value;
}
struct alignas(16) Lane {
    std::array<float, 4> scale, rotation, position;
};
static_assert(sizeof(Lane) == 0x30);
// Rotation and position of one bone; its scale, and each fourth lane, as they are.
bool store(std::uintptr_t address, const Quat& rotation, const Vec3& position) noexcept {
    if (address < 0x10000 || address > highest_user - sizeof(Lane)) return false;
    __try {
        auto* lane = reinterpret_cast<float*>(address);
        lane[4] = rotation[0]; lane[5] = rotation[1]; lane[6] = rotation[2]; lane[7] = rotation[3];
        lane[8] = position[0]; lane[9] = position[1]; lane[10] = position[2];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// A bone's scale, its fourth lane as it is.
bool store_scale(std::uintptr_t address, const Vec3& scale) noexcept {
    if (address < 0x10000 || address > highest_user - sizeof(Lane)) return false;
    __try {
        auto* lane = reinterpret_cast<float*>(address);
        lane[0] = scale[0]; lane[1] = scale[1]; lane[2] = scale[2];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
using anim_studio::pose_math::add;
using anim_studio::pose_math::finite;
using anim_studio::pose_math::length;
using anim_studio::pose_math::scaled;
using anim_studio::pose_math::sub;
Quat about(const Vec3& axis, float angle) {
    const float s = std::sin(angle * 0.5f);
    return normalised({axis[0] * s, axis[1] * s, axis[2] * s, std::cos(angle * 0.5f)});
}
// The pose a bone is written with, as the client tick asked it.
struct Wanted {
    bool hidden{};
    bool everyone{}; // hidden from the other players too
    Quat rotation{0, 0, 0, 1};
    Vec3 position{};
    Space space{};
};
// A piece in flight: its frame in the world, and each of its bones in that frame.
struct Piece {
    std::vector<int> bones;
    Vec3 velocity{}, spin{};
    float ground{};
    bool started{}, landed{};
    Vec3 at{};
    Quat facing{0, 0, 0, 1};
    std::map<int, std::pair<Quat, Vec3>> held; // each bone relative to the piece's frame
    LARGE_INTEGER last{};
};
struct Shared {
    std::mutex mutex;
    std::string owner;
    std::map<int, Wanted> wanted;
    struct Parked {
        std::vector<int> list;
        mods::BoardsWith on;
    };
    std::vector<Parked> parked;   // what is out of sight now, and on which boards
    struct Fitted {
        std::string owner;
        Fit fit;
        mods::BoardsWith on;
    };
    std::vector<Fitted> fits;     // how the boards are fitted now, and which: those for every board first
    template <class T> using ByVariant = std::map<std::string, std::map<std::string, T>, std::less<>>;   // by plugin, then by variant
    ByVariant<std::vector<int>> park_by;
    ByVariant<Fit> fit_by;
    std::optional<Piece> piece;
    std::optional<std::array<Bone, bones>> drawn;
    std::uintptr_t drawn_holder{}; // whose board `drawn` is: a map load or a new board leaves it behind
    // The deck's mount as a plugin's was left in the pose, and the game's own under it. A pose that comes by again still
    // holding it (the game does not set the board anew while it lies still) has not the game's mount to read there.
    struct MountUnder {
        std::uintptr_t holder{};
        std::array<float, sizeof(Lane) / sizeof(float)> written{}; // (all of the bone's lane, as it was read back)
        Bone game;
    };
    std::optional<MountUnder> mount_under;
    std::map<int, std::pair<std::string, Vec3>> sized; // a bone's size, and who holds it
};
Shared& shared() {
    static auto* value = new Shared;
    return *value;
}
std::atomic<std::uintptr_t> base_now{}, holder_now{};
std::atomic<bool> any{};
// A plugin has used reskate.board, so the board's drawing is to be hooked (tick).
std::atomic<bool> used{};
Shared& used_by_plugin() {
    used.store(true, std::memory_order_release);
    return shared();
}
// The bones hidden from everyone, as bits (bone b is bit b), for the sent pose filter without the lock.
std::atomic<std::uint32_t> hidden_from_all{};
// The bones sized (scale) the same way, and each one's size, so the others see them too.
std::atomic<std::uint32_t> sized_bones{};
std::array<std::array<std::atomic<float>, 3>, bones> sized_to{};
// The deck's mount as a plugin has it drawn (set), and as the game had it then, so the others are sent the
// board there (sent_board.h). On the client thread alone, as set, clear and the filter are: the render hook
// leaves the plugins' board out of a frame when it finds the lock taken.
struct SentMount {
    Wanted drawn;
    Bone own;
};
std::optional<SentMount> sent_mount;
struct TruckRest {
    int truck, plate;
    Quat facing; // the truck's bone on the deck's, at rest
    Vec3 at;
    Vec3 effector; // its effector on the truck's bone, at rest (not turned)
};
constexpr std::array<TruckRest, 2> truck_rests{{
    {4, 5, {-0.3641458f, -0.3641458f, -0.6061335f, 0.6061335f}, {0.0005361f, -0.0183003f, -0.2344986f}, {0.0395021f, 0.0f, 0.0f}},
    {8, 9, {-0.6061674f, 0.6061674f, 0.3640894f, 0.3640894f}, {0.0005361f, -0.0182917f, 0.2346680f}, {0.0395677f, 0.0f, 0.0f}},
}};
// The wheels, each on its truck's bone, about 0.0876 m out along the axle.
constexpr std::array<int, 4> wheel_bones{6, 7, 10, 11};
constexpr float wheel_offset = 0.0876f;
bool store_float(std::uintptr_t address, float value) noexcept {
    if (address < 0x10000 || address > highest_user - sizeof(float)) return false;
    __try {
        *reinterpret_cast<float*>(address) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// Which boards each list and each fit is for, now: it changes with the shapes in the game and with the one the player chose.
void gather(Shared& s) {
    using Which = mods::BoardsWith::Which;
    s.parked.clear();
    for (const auto& [who, lists] : s.park_by)
        for (const auto& [variant, list] : lists)
            if (const auto on = mods::boards_with(who, variant); on.which != Which::none) s.parked.push_back({list, on});
    s.fits.clear();
    for (const auto& [who, fits] : s.fit_by)
        for (const auto& [variant, value] : fits)
            if (const auto on = mods::boards_with(who, variant); on.which != Which::none) s.fits.push_back({who, value, on});
    std::ranges::stable_partition(s.fits, [](const auto& each) { return each.on.which == Which::every; });
}
// What a plugin wants of the boards with a variant; no value: no more.
template <class T> void keep(Shared::ByVariant<T>& by, std::string_view owner, std::string_view variant, std::optional<T> value) {
    if (value) {
        by[std::string(owner)].insert_or_assign(std::string(variant), std::move(*value));
    } else if (const auto held = by.find(owner); held != by.end()) {
        held->second.erase(std::string(variant));
        if (held->second.empty()) by.erase(held);
    }
}
void refresh_any(Shared& s) {
    any.store(!s.wanted.empty() || !s.parked.empty() || !s.fits.empty() || s.piece.has_value() || !s.sized.empty(), std::memory_order_release);
    std::uint32_t bits = 0;
    for (const auto& [b, want] : s.wanted)
        if (want.hidden && want.everyone) bits |= 1u << b;
    hidden_from_all.store(bits, std::memory_order_release);
    std::uint32_t sized = 0;
    for (const auto& [b, size] : s.sized) {
        for (std::size_t i = 0; i < 3; ++i) sized_to[static_cast<std::size_t>(b)][i].store(size.second[i], std::memory_order_relaxed);
        sized |= 1u << b;
    }
    sized_bones.store(sized, std::memory_order_release);
    if (const auto mount = s.wanted.find(mount_bone); mount != s.wanted.end() && !mount->second.hidden)
        sent_mount = SentMount{mount->second, s.drawn ? (*s.drawn)[mount_bone] : Bone{}};
    else sent_mount.reset();
}
// The local skater's pose as it is sent: the deck's mount where a plugin has it, the bones hidden from
// everyone out of sight in it too, and the sized ones at their sizes, as they are drawn here (each player's
// game then holds the sizes to the session's bone scale limit: limit_bone_scale, protocol.h). board[0] is
// the board entity's place in the world, then its rig's bones from 0.
void on_sent_pose(std::uintptr_t, multiplayer::Pose& pose) noexcept {
    if (sent_mount && pose.board.size() > static_cast<std::size_t>(mount_bone + 1)) {
        const auto& [want, own] = *sent_mount;
        Mount drawn{want.position, want.rotation};
        if (want.space == Space::world) {
            const auto& place = pose.board[static_cast<std::size_t>(place_bone + 1)];
            const auto back = conjugate(normalised(place.rotation));
            drawn = {rotate(back, sub(want.position, place.position)), normalised(multiply(back, want.rotation))};
        }
        send_mount(pose, drawn, {own.position, own.rotation});
    }
    const auto bits = hidden_from_all.load(std::memory_order_acquire);
    const auto sized = sized_bones.load(std::memory_order_acquire);
    if (!bits && !sized) return;
    for (int b = first_writable; b < bones && static_cast<std::size_t>(b + 1) < pose.board.size(); ++b) {
        auto& bone = pose.board[static_cast<std::size_t>(b + 1)];
        if (sized & (1u << b))
            for (std::size_t i = 0; i < 3; ++i) bone.scale[i] = sized_to[static_cast<std::size_t>(b)][i].load(std::memory_order_relaxed);
        if ((bits & (1u << b)) && length(bone.position) < 100.0f) bone.position[1] -= 2000.0f;
    }
}
std::string take(Shared& s, std::string_view owner) {
    if (!s.owner.empty() && s.owner != owner) return s.owner + " holds the board";
    s.owner = owner;
    return {};
}
std::uintptr_t board_buffer(std::uintptr_t base, std::uintptr_t holder) {
    const auto pose = multiplayer::read_native_pose_layout(peek, base, holder, 64);
    return pose.buffer && pose.count == static_cast<std::uint32_t>(bones) ? pose.buffer : 0;
}
std::uintptr_t bone_at(std::uintptr_t buffer, int index) { return buffer + static_cast<std::uintptr_t>(index) * sizeof(Lane); }

// The piece's flight this frame: gravity, then the ground, where it settles flat the side it came down.
void fly(Piece& p, const Quat& place_rotation, const Vec3& place_at, const std::array<Lane, bones>& lanes) {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    static const double frequency = [] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return static_cast<double>(f.QuadPart); }();
    if (!p.started) {
        p.started = true;
        p.at = place_at;
        p.facing = place_rotation;
        p.last = now;
        for (const int b : p.bones)
            p.held[b] = {Quat{lanes[b].rotation}, Vec3{lanes[b].position[0], lanes[b].position[1], lanes[b].position[2]}};
    }
    const auto dt = static_cast<float>(std::clamp((now.QuadPart - p.last.QuadPart) / frequency, 0.0, 0.05));
    p.last = now;
    if (!p.landed) {
        p.velocity[1] -= 9.81f * dt;
        p.at = add(p.at, scaled(p.velocity, dt));
        if (const float rate = length(p.spin); rate > 1e-4f) p.facing = normalised(multiply(about(scaled(p.spin, 1.0f / rate), rate * dt), p.facing));
        if (p.velocity[1] <= 0 && p.at[1] <= p.ground) {
            // Down: flat, pointing the way it was, a short slide.
            const auto ahead = rotate(p.facing, {0, 0, 1});
            const bool upside = rotate(p.facing, {0, 1, 0})[1] < 0;
            p.facing = about({0, 1, 0}, std::atan2(ahead[0], ahead[2]));
            if (upside) p.facing = normalised(multiply(p.facing, about({0, 0, 1}, 3.14159265f)));
            p.velocity = {p.velocity[0] * 0.3f, 0, p.velocity[2] * 0.3f};
            p.spin = {};
            p.at[1] = p.ground;
            p.landed = true;
        }
    } else {
        p.at = add(p.at, scaled(p.velocity, dt));
        p.velocity = scaled(p.velocity, std::max(0.0f, 1.0f - 7.0f * dt));
        p.at[1] = p.ground;
    }
}
}

std::string set(std::string_view owner, int bone, const Bone& value, Space space) {
    if (bone < first_writable || bone >= bones) return "a board's bone is 2 to 15";
    if (!finite(value.position) || length(value.position) > 1000 ||
        !std::all_of(value.rotation.begin(), value.rotation.end(), [](float v) { return std::isfinite(v); }))
        return "a bone's place is finite";
    auto& s = used_by_plugin();
    std::lock_guard lock(s.mutex);
    if (auto why = take(s, owner); !why.empty()) return why;
    s.wanted[bone] = {false, false, normalised(value.rotation), value.position, space};
    refresh_any(s);
    return {};
}
std::string hide(std::string_view owner, int bone, bool everyone) {
    if (bone < first_writable || bone >= bones) return "a board's bone is 2 to 15";
    auto& s = used_by_plugin();
    std::lock_guard lock(s.mutex);
    if (auto why = take(s, owner); !why.empty()) return why;
    s.wanted[bone] = {true, everyone};
    refresh_any(s);
    return {};
}
void clear(std::string_view owner, int bone) {
    auto& s = shared();
    std::lock_guard lock(s.mutex);
    if (const auto parked = s.park_by.find(owner); parked != s.park_by.end() && bone < 0) {
        s.park_by.erase(parked);
        gather(s);
    }
    std::erase_if(s.sized, [&](const auto& entry) { return entry.second.first == owner && (bone < 0 || entry.first == bone); });
    if (s.owner == owner) {
        if (bone < 0) {
            s.wanted.clear();
            s.piece.reset();
        } else s.wanted.erase(bone);
        if (s.wanted.empty() && !s.piece) s.owner.clear();
    }
    refresh_any(s);
}
std::string scale(std::string_view owner, int bone, std::optional<Vec3> value) {
    if (bone < first_writable || bone >= bones) return "a board's bone is 2 to 15";
    if (value && !std::all_of(value->begin(), value->end(), [](float v) { return v >= 0.25f && v <= 4.0f; }))
        return "a bone's size is 0.25 to 4 on each axis";
    auto& s = used_by_plugin();
    std::lock_guard lock(s.mutex);
    const auto held = s.sized.find(bone);
    if (held != s.sized.end() && held->second.first != owner) return held->second.first + " sizes that bone";
    if (value) s.sized[bone] = {std::string(owner), *value};
    else if (held != s.sized.end()) s.sized.erase(held);
    refresh_any(s);
    return {};
}
void park(std::string_view owner, std::vector<int> list, std::string_view variant) {
    std::erase_if(list, [](int b) { return b < first_writable || b >= bones; });
    auto& s = used_by_plugin();
    std::lock_guard lock(s.mutex);
    keep(s.park_by, owner, variant, list.empty() ? std::nullopt : std::optional(std::move(list)));
    gather(s);
    refresh_any(s);
}
std::string fit(std::string_view owner, std::optional<Fit> value, std::string_view variant) {
    using Which = mods::BoardsWith::Which;
    if (value && !(value->axle >= 0.8f && value->axle <= 1.6f)) return "a board's axle spread is 0.8 to 1.6 (1: the game's own)";
    auto& s = used_by_plugin();
    std::lock_guard lock(s.mutex);
    if (value && mods::boards_with(owner, variant).which == Which::every)
        for (const auto& each : s.fits)
            if (each.on.which == Which::every && each.owner != owner) return each.owner + " fits the boards";
    keep(s.fit_by, owner, variant, value);
    gather(s);
    refresh_any(s);
    return {};
}
void release(std::string_view owner) {
    {
        auto& s = shared();
        std::lock_guard lock(s.mutex);
        if (const auto held = s.fit_by.find(owner); held != s.fit_by.end()) s.fit_by.erase(held);
        gather(s);
    }
    clear(owner);
}
std::string toss(std::string_view owner, std::vector<int> list, Vec3 velocity, Vec3 spin, float ground) {
    std::erase_if(list, [](int b) { return b < first_writable || b >= bones; });
    if (list.empty()) return "a piece is bones 2 to 15";
    if (!finite(velocity) || !finite(spin) || length(velocity) > 50 || length(spin) > 50 || !std::isfinite(ground))
        return "a piece leaves at most 50 m/s, turning at most 50 rad/s";
    auto& s = used_by_plugin();
    std::lock_guard lock(s.mutex);
    if (auto why = take(s, owner); !why.empty()) return why;
    Piece piece;
    piece.bones = std::move(list);
    piece.velocity = velocity;
    piece.spin = spin;
    piece.ground = ground;
    s.piece = std::move(piece);
    refresh_any(s);
    return {};
}
std::optional<std::array<Bone, bones>> read() {
    auto& s = used_by_plugin();
    std::lock_guard lock(s.mutex);
    // Only the board the local skater has now: after a map load the last one drawn is another map's.
    const auto holder = holder_now.load(std::memory_order_acquire);
    if (!holder || s.drawn_holder != holder) return std::nullopt;
    return s.drawn;
}
void tick(std::uintptr_t base, std::uintptr_t component) noexcept {
    std::uintptr_t holder{};
    try {
        // (Another shape chosen, or other mods applied: a list or a fit can be for other boards now.)
        static std::uint32_t shapes{};
        if (const auto revision = mods::board_shapes_revision(); revision != shapes) {
            shapes = revision;
            auto& s = shared();
            std::lock_guard lock(s.mutex);
            gather(s);
            refresh_any(s);
        }
        if (component && base) {
            const auto collection = read_value<std::uintptr_t>(component + 0x18).value_or(0);
            const auto entity = collection ? read_value<std::uintptr_t>(collection).value_or(0) : 0;
            if (entity) holder = multiplayer::read_native_board(peek, base, entity).holder;
        }
    } catch (...) {}
    base_now.store(base, std::memory_order_release);
    holder_now.store(holder, std::memory_order_release);
    static bool sending{};
    if (!sending) {
        multiplayer::set_local_sent_pose_filter(&on_sent_pose);
        sending = true;
    }
    // What is drawn of the board passes through native_skater's render pose hook, and in a solo game
    // nothing else installs it: the multiplayer session does only in a session, and skater poses, the
    // first person camera and AI skaters only once they are used. Without it every map ReSkate loads
    // itself (the start map, the MAP page) went without the plugins' board until one of those
    // happened to run (2026-10-30, logged in game). So it is installed here, once a plugin uses
    // reskate.board and there is a skater.
    static bool hooked{};
    if (!hooked && base && component && used.load(std::memory_order_acquire)) {
        hooked = true;
        std::string detail;
        bool installed{};
        {
            HookBatch batch;
            installed = multiplayer::install_entity_hooks(base, detail);
        }
        if (installed) logging::log(logging::Level::info, logging::Channel::skater, "Plugin board: listening to the board's drawing.");
        else logging::log(logging::Level::warning, logging::Channel::skater, "Plugin board: the board's drawing cannot be hooked: {}", detail);
    }
}

void on_render_pose(std::uintptr_t animation_interface) noexcept {
    if (animation_interface <= 0xc0) return;
    const auto error = GetLastError();
    try {
        const auto base = base_now.load(std::memory_order_acquire);
        const auto holder = animation_interface - 0xc0;
        const bool local = holder == holder_now.load(std::memory_order_acquire) && holder;
        if (!local && !any.load(std::memory_order_acquire)) {
            SetLastError(error);
            return;
        }
        const auto buffer = board_buffer(base, holder);
        if (!buffer) {
            SetLastError(error);
            return;
        }
        std::array<Lane, bones> lanes{};
        if (!peek(buffer, lanes.data(), sizeof(lanes))) {
            SetLastError(error);
            return;
        }
        auto& s = shared();
        std::unique_lock lock(s.mutex, std::try_to_lock);
        if (!lock.owns_lock()) {
            SetLastError(error);
            return;
        }
        // Out of sight: far below the board, from where its animation put it.
        const auto away = [&](int b) {
            const Vec3 at{lanes[b].position[0], lanes[b].position[1], lanes[b].position[2]};
            if (length(at) < 100.0f) (void)store(bone_at(buffer, b), Quat{lanes[b].rotation}, add(at, {0, -2000, 0}));
        };
        std::optional<std::uint64_t> shape;   // the one this board has, looked up once a list or a fit asks for it
        const auto on_this_board = [&](const mods::BoardsWith& on) {
            if (on.which != mods::BoardsWith::Which::shape) return true;
            constexpr auto offset = addr::native_skater::board_embedded_holder_offset;
            if (!shape) shape = holder > offset ? mods::worn_board_shape(holder - offset) : 0;
            return *shape == on.shape;
        };
        for (const auto& parked : s.parked)
            if (on_this_board(parked.on))
                for (const int b : parked.list) away(b);
        Fit fit;
        for (const auto& each : s.fits)
            if (on_this_board(each.on)) fit = each.fit;
        if (fit.plates) {
            // Each baseplate on the deck, from its truck's bone as the animation left it (not while
            // the truck is off its place: a plugin moved it).
            for (const auto& rest : truck_rests) {
                const Quat facing = normalised(Quat{lanes[rest.truck].rotation});
                const Vec3 at{lanes[rest.truck].position[0], lanes[rest.truck].position[1], lanes[rest.truck].position[2]};
                if (!(length(sub(at, rest.at)) < 0.05f)) continue;
                const auto back = conjugate(facing);
                (void)store(bone_at(buffer, rest.plate), normalised(multiply(back, rest.facing)),
                            rotate(back, sub(add(rest.at, rotate(rest.facing, rest.effector)), at)));
            }
        }
        if (fit.axle != 1.0f) {
            // The deck's own trucks: the wheels' place along the axle is set rather than scaled, so a
            // pose that comes by twice is not moved twice.
            for (const int b : wheel_bones) {
                int way = 0; // the axle, in the truck's axes: the largest part of where the wheel sits
                for (int i = 1; i < 3; ++i)
                    if (std::abs(lanes[b].position[i]) > std::abs(lanes[b].position[way])) way = i;
                const float out = std::abs(lanes[b].position[way]);
                if (out > 0.05f && out < 0.16f)
                    (void)store_float(bone_at(buffer, b) + (8 + way) * sizeof(float), std::copysign(wheel_offset * fit.axle, lanes[b].position[way]));
            }
        }
        if (!local) {
            SetLastError(error);
            return;
        }
        std::array<Bone, bones> drawn{};
        for (int b = 0; b < bones; ++b)
            drawn[b] = {{lanes[b].position[0], lanes[b].position[1], lanes[b].position[2]}, Quat{lanes[b].rotation},
                        {lanes[b].scale[0], lanes[b].scale[1], lanes[b].scale[2]}};
        // A plugin's whole-board mount (reskate.board.mount) went on before this ran: what a plugin reads is
        // the board as the game had it, as it is for the bones set here.
        if (std::array<anim_studio::Joint, 16> before; skater_animation::take_board_before_mount(animation_interface, before))
            for (int b = 1; b < bones; ++b)
                drawn[b] = {{before[b].position[0], before[b].position[1], before[b].position[2]}, before[b].rotation,
                            {before[b].scale[0], before[b].scale[1], before[b].scale[2]}};
        if (s.mount_under && s.mount_under->holder == holder && std::memcmp(&s.mount_under->written, &lanes[mount_bone], sizeof(Lane)) == 0)
            drawn[mount_bone] = s.mount_under->game;
        s.drawn = drawn;
        s.drawn_holder = holder;
        // Sizes are set rather than multiplied, so a pose that comes by twice is not sized twice.
        for (const auto& [b, size] : s.sized) (void)store_scale(bone_at(buffer, b), size.second);
        const Quat place_rotation = normalised(Quat{lanes[place_bone].rotation});
        const Vec3 place_at{lanes[place_bone].position[0], lanes[place_bone].position[1], lanes[place_bone].position[2]};
        const auto back = conjugate(place_rotation);
        const auto from_world = [&](const Quat& rotation, const Vec3& at) {
            return std::pair{normalised(multiply(back, rotation)), rotate(back, sub(at, place_at))};
        };
        for (const auto& [b, want] : s.wanted) {
            if (want.hidden) away(b);
            else if (want.space == Space::local) (void)store(bone_at(buffer, b), want.rotation, want.position);
            else {
                const auto [rotation, at] = from_world(want.rotation, want.position);
                (void)store(bone_at(buffer, b), rotation, at);
            }
        }
        s.mount_under.reset();
        if (const auto mount = s.wanted.find(mount_bone); mount != s.wanted.end() && !mount->second.hidden) {
            Shared::MountUnder under{holder, {}, drawn[mount_bone]};
            if (peek(bone_at(buffer, mount_bone), under.written.data(), sizeof(Lane))) s.mount_under = under;
        }
        if (s.piece) {
            auto& p = *s.piece;
            // A piece leaves from where the plugin last put its bones (the pose before this frame's
            // writes can hold them parked out of sight), else from where the animation put them.
            auto start = lanes;
            if (!p.started)
                for (const int b : p.bones)
                    if (const auto want = s.wanted.find(b); want != s.wanted.end() && !want->second.hidden) {
                        auto [rotation, at] = want->second.space == Space::local ? std::pair{want->second.rotation, want->second.position}
                                                                                 : from_world(want->second.rotation, want->second.position);
                        start[b].rotation = rotation;
                        start[b].position = {at[0], at[1], at[2], start[b].position[3]};
                    }
            fly(p, place_rotation, place_at, start);
            for (const auto& [b, rel] : p.held) {
                // The bone in the world: the piece's frame (which was the board's place as it left)
                // times the bone's pose then; written from wherever the board's place is now.
                const auto world_rotation = normalised(multiply(p.facing, rel.first));
                const auto world_at = add(p.at, rotate(p.facing, rel.second));
                const auto [rotation, at] = from_world(world_rotation, world_at);
                (void)store(bone_at(buffer, b), rotation, at);
            }
        }
    } catch (...) {
    }
    SetLastError(error);
}
}
