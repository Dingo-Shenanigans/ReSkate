#include "world_holes.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/body_motion.h"
#include "Engine/Game/Build/20260929/contact_batches.h"
#include "Engine/Game/Build/20260929/offboard_flight.h"
#include "Engine/Game/Build/20260929/park_editor.h"
#include "Engine/Game/Build/20260929/physics_bodies.h"
#include "Engine/Game/Build/20260929/rigid_bodies.h"
#include "Engine/Game/World/body_contact_read.h"
#include "Extension/World/guarded_bodies.h"
#include "Extension/World/posted.h"
#include "Extension/World/still_side.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <mutex>

namespace dingosdk::world_holes {
namespace {
namespace cb = addr::contact_batches;
namespace rb = addr::rigid_bodies;
// A hole as the contact pass tests it: its axes made square, and its sizes' inverses.
struct Shape {
    float point[3], normal[3], right[3], up[3];
    float inv_w, inv_h, front, back, facing;
    float around[3], near_r2; // (near_r2 0: every body)
    float floor_below;        // (keep_floor) an upright contact (facing up or down) behind the surface lower than this is kept; else -inf
    bool box, facing_front, rays;
    std::uintptr_t ray_query; // (rays) only those cast with it; 0 any
    bool keep;                // a keep region of keep_world's body keep_body, not a hole
    std::uintptr_t keep_world;
    std::uint32_t keep_body;
    bool objects;             // (a hole) actors' still shapes opened too
};
struct Table {
    Shape holes[most];
    std::uint32_t count;
    bool rays; // (any hole's)
    std::uint64_t until;
};
// Posted by the client thread, read on the physics threads (posted.h).
Posted<Table> tables;
const Table no_table{};
std::atomic<std::uint64_t> held_until{0}; // the newest table's `until`: the hooks read no table after it
std::atomic<std::uint64_t> batches{0}, looked{0}, ignored{0}, by_mover{0}, rays_missed{0}, kept{0}, guarded_off{0};
using Pass = void(__fastcall*)(std::uintptr_t);
using Disable = void(__fastcall*)(const void*);
// (offboard_flight.h's skater_ray.)
using Ray = bool(__fastcall*)(const float*, const float*, float, std::uintptr_t, std::uintptr_t, std::uint32_t, std::uint32_t, std::uint32_t);
std::atomic<Pass> original{nullptr};
std::atomic<Disable> disable{nullptr};
std::atomic<Ray> original_ray{nullptr};

struct Owner {
    std::mutex mutex;
    std::string owner;
    std::uint32_t asked{};
    std::uint64_t until{};
    int prepared{}; // 0 not tried, 1 watching, -1 not the known pass
    int rays_prepared{}; // the same of the skater's rays
    std::string why;
    std::uint64_t said_at{}, said_batches{}, said_looked{}, said_ignored{}, said_by_mover{}, said_rays{}, said_kept{}, said_off{};
};
Owner& owner_state() { static auto* value = new Owner; return *value; }

float dot(const float* a, const float* b) noexcept { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
// (`n`: the contact's normal, or null for the place alone; `facing_behind`: the facing test made behind the surface
// too, whatever the hole says)
bool inside_shape(const Shape& s, const float* p, const float* n, bool facing_behind = false) noexcept {
    const float r[3]{p[0] - s.point[0], p[1] - s.point[1], p[2] - s.point[2]};
    const float d = dot(r, s.normal);
    if (!(d <= s.front && d >= -s.back)) return false;
    const float x = dot(r, s.right) * s.inv_w, y = dot(r, s.up) * s.inv_h;
    if (s.box ? !(x > -1.0f && x < 1.0f && y > -1.0f && y < 1.0f) : !(x * x + y * y < 1.0f)) return false;
    if (n && s.facing > 0.0f && !(s.facing_front && !facing_behind && d < -0.05f) && !(std::fabs(dot(n, s.normal)) >= s.facing * std::sqrt(dot(n, n)))) return false;
    // (keep_floor) The ground going on behind the surface, under the opening. (Level within 45 degrees either way up: a
    // contact's normal points from its first body to its second, and the floor is either.)
    if (n && d < -0.05f && p[1] < s.floor_below && std::fabs(n[1]) >= 0.7071f * std::sqrt(dot(n, n))) return false;
    return true;
}
// A contact of a moving body that is itself in the hole, its centre at `m`, whose point is not: a body partly inside a thick
// solid is pushed out of it through whichever side is nearest, which can be well away from the opening. Only for a wall's
// hole, and not a contact that faces up or down (the ground a wheel stands on is under the opening, outside the hole).
bool mover_inside(const Shape& s, const float* m, const float* n) noexcept {
    if (std::fabs(s.normal[1]) > 0.7071f || std::fabs(n[1]) >= 0.7071f * std::sqrt(dot(n, n))) return false;
    return inside_shape(s, m, n);
}
bool shape_of(const Hole& h, Shape& out) noexcept {
    float n[3]{h.normal[0], h.normal[1], h.normal[2]};
    const float nl = std::sqrt(dot(n, n));
    if (!(nl > 0.5f && nl < 1.5f)) return false;
    for (float& v : n) v /= nl;
    float r[3]{h.right[0], h.right[1], h.right[2]};
    const float along = dot(r, n);
    for (int i = 0; i < 3; ++i) r[i] -= n[i] * along;
    const float rl = std::sqrt(dot(r, r));
    if (!(rl > 0.1f)) return false;
    for (float& v : r) v /= rl;
    for (int i = 0; i < 3; ++i) { out.point[i] = h.point[i]; out.normal[i] = n[i]; out.right[i] = r[i]; }
    out.up[0] = n[1] * r[2] - n[2] * r[1];
    out.up[1] = n[2] * r[0] - n[0] * r[2];
    out.up[2] = n[0] * r[1] - n[1] * r[0];
    out.inv_w = 1.0f / h.half_width;
    out.inv_h = 1.0f / h.half_height;
    out.front = h.front;
    out.back = h.back;
    out.facing = h.facing;
    out.box = h.box;
    out.facing_front = h.facing_in_front_only;
    out.keep = h.keep_world != 0;
    out.keep_world = h.keep_world;
    out.keep_body = h.keep_body;
    out.rays = h.rays && !out.keep;
    out.objects = h.objects && !out.keep;
    out.ray_query = h.ray_query;
    if (out.keep) out.facing = 0.0f;
    for (int i = 0; i < 3; ++i) out.around[i] = h.around[i];
    out.near_r2 = h.near_radius * h.near_radius;
    // (The lowest the hole's rectangle reaches; the oval stays inside it.)
    const float lowest = h.point[1] - std::fabs(out.up[1]) * h.half_height - std::fabs(out.right[1]) * h.half_width;
    out.floor_below = h.keep_floor && h.facing > 0.0f && !out.keep ? lowest + 0.05f : -std::numeric_limits<float>::infinity();
    // (The ground found in front, going on behind the face: kept up to 10 cm over it.)
    if (h.keep_floor && h.facing > 0.0f && !out.keep && h.floor_known && h.floor_y < lowest + 0.4f)
        out.floor_below = std::max(out.floor_below, h.floor_y + 0.1f);
    return true;
}
// The newest table as this thread last copied it, and which post it was: a physics step hands the contact pass batch
// after batch and the table changes once a tick, so it is copied again only once another is posted. Null when none
// can be read.
thread_local Table cached_table{};
thread_local std::uint64_t cached_number{};
const Table* newest_table() noexcept {
    if (!cached_number || tables.newest.load(std::memory_order_acquire) != cached_number) {
        std::uint64_t number{};
        if (!tables.read(cached_table, &number)) {
            cached_number = 0;
            return nullptr;
        }
        cached_number = number;
    }
    return &cached_table;
}
void publish(const Table& t) noexcept {
    tables.post(t);
    held_until.store(t.count ? t.until : 0, std::memory_order_relaxed);
}
template<class T> T at(std::uintptr_t p) noexcept { T v; std::memcpy(&v, reinterpret_cast<const void*>(p), sizeof(T)); return v; }
struct Counts { std::uint64_t looked, ignored, by_mover, kept, guarded_off; };
// The batch's contacts of a moving body with a still piece of the world, each switched off when its point
// is inside a hole. Plain reads that stop at the first fault (the arrays are the game's own, live).
Counts pass_holes(std::uintptr_t batch, const Table& t, Disable off) noexcept {
    Counts c{0, 0, 0, 0, 0};
    const bool guards = guarded_bodies::held.load(std::memory_order_acquire) != 0;
    __try {
        const auto world = at<std::uintptr_t>(batch + cb::batch_world);
        const auto group = std::uintptr_t{at<std::uint32_t>(batch + cb::batch_group)};
        const auto first = at<std::uint32_t>(batch + cb::batch_first), end = at<std::uint32_t>(batch + cb::batch_end);
        if (!world || end <= first || end - first > (1u << 20) || group > 1024) return c;
        const auto state = at<std::uintptr_t>(world + addr::physics_bodies::store_offset);
        if (!state) return c;
        const auto shapes = at<std::uintptr_t>(state + cb::shapes + group * cb::small_stride);
        const auto records = at<std::uintptr_t>(state + cb::records + group * cb::small_stride);
        const auto bodies = at<std::uintptr_t>(state + cb::contact_bodies + group * cb::large_stride);
        const auto dynamic = at<std::uintptr_t>(state + rb::dynamic_bits);
        // (Keyframed bodies move too, the skater's capsule on foot among them: moved by the game, not by contacts. Which side
        // of a contact is the still one: still_side.h.)
        const auto keyframed = at<std::uintptr_t>(state + addr::body_motion::keyframed_bits);
        const auto categories = at<std::uintptr_t>(state + rb::shape_categories);
        const auto ring = at<body_contact_read::Ring>(state + rb::position_ring);
        const auto values = ring.values;
        const auto elements = ring.elements;
        const auto current = ring.current, planes = ring.planes;
        if (!shapes || !records || !bodies || !dynamic || !keyframed || !categories || !values || !elements || elements > (1u << 20) || !planes || current >= planes) return c;
        const std::uint64_t stride = (std::uint64_t{elements} * 16 + 60) & ~std::uint64_t{63};
        const auto plane = values + static_cast<std::uintptr_t>(stride * current);
        for (std::uint32_t i = first; i < end; ++i) {
            const std::uintptr_t j = (i & ~3u) + std::uintptr_t{i};
            const auto body_a = at<std::uint32_t>(bodies + j * 4), body_b = at<std::uint32_t>(bodies + (j + 4) * 4);
            if (body_a >= elements || body_b >= elements) continue;
            const auto motion_of = [&](std::uint32_t b) {
                const auto bit = [&](std::uintptr_t bits) { return ((at<std::uint8_t>(bits + (b >> 3)) >> (b & 7)) & 1) != 0; };
                return motion(bit(dynamic), bit(keyframed));
            };
            const int motion_a = motion_of(body_a), motion_b = motion_of(body_b);
            // (Two keyframed ones: whether either is guarded is asked only then, and only while any body is.)
            const bool both_keyframed = motion_a == 1 && motion_b == 1 && guards;
            const bool guarded_a = both_keyframed && guarded_bodies::guarded(world, state, body_a);
            const bool guarded_b = both_keyframed && guarded_bodies::guarded(world, state, body_b);
            const auto still = still_side(motion_a, motion_b, guarded_a, guarded_b);
            if (still == Still::neither) continue;
            const bool still_second = still == Still::second; // the still one's side
            const auto body = still_second ? body_b : body_a;
            const bool is_guarded = guarded_a || guarded_b || (guards && motion_a != motion_b && guarded_bodies::guarded(world, state, body));
            // (No hole held and no guarded body: nothing more of the contact is read.)
            if (!is_guarded && !t.count) continue;
            // (Most moving bodies are near no hole: told before anything else of the contact is read.)
            const auto mover = plane + std::uintptr_t{still_second ? body_a : body_b} * 16;
            const float m[3]{at<float>(mover), at<float>(mover + 4), at<float>(mover + 8)};
            // A guarded body: solid only inside a keep region held for it, to the moving bodies near it; holes leave it be.
            if (is_guarded) {
                bool keep = false;
                const auto arm = records + std::uintptr_t{i} * cb::record_size + (still_second ? cb::second_arm : cb::first_arm);
                const auto centre = plane + std::uintptr_t{body} * 16;
                const float p[3]{at<float>(centre) + at<float>(arm), at<float>(centre + 4) + at<float>(arm + 4), at<float>(centre + 8) + at<float>(arm + 8)};
                for (std::uint32_t h = 0; h < t.count && !keep; ++h) {
                    const auto& s = t.holes[h];
                    if (!s.keep || s.keep_world != world || s.keep_body != body) continue;
                    const float r[3]{m[0] - s.around[0], m[1] - s.around[1], m[2] - s.around[2]};
                    if (s.near_r2 > 0.0f && !(dot(r, r) <= s.near_r2)) continue;
                    keep = std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]) && inside_shape(s, p, nullptr);
                }
                if (keep) { ++c.kept; continue; }
                struct { std::uintptr_t world; std::uint32_t index, stamp, group, pad; } contact{world, i, 0, static_cast<std::uint32_t>(group), 0};
                off(&contact);
                ++c.guarded_off;
                continue;
            }
            std::uint32_t near_holes = 0; // (a bit a hole; a place not read, not finite, is taken for near)
            for (std::uint32_t h = 0; h < t.count; ++h) {
                const auto& s = t.holes[h];
                if (s.keep) continue;
                const float r[3]{m[0] - s.around[0], m[1] - s.around[1], m[2] - s.around[2]};
                if (!(s.near_r2 > 0.0f) || !(dot(r, r) > s.near_r2)) near_holes |= 1u << h;
            }
            if (!near_holes) continue;
            const auto shape = at<std::uint32_t>(shapes + (j + (still_second ? 4 : 0)) * 4);
            const auto category = at<std::uint32_t>(categories + std::uintptr_t{shape} * 4);
            if (!category) continue;
            // (An actor's, an object placed in the level: opened only by the holes that ask for it.)
            if (category & addr::park_editor::named_actor_categories) {
                for (std::uint32_t h = 0; h < t.count; ++h)
                    if (!t.holes[h].objects) near_holes &= ~(1u << h);
                if (!near_holes) continue;
            }
            ++c.looked;
            const auto arm = records + std::uintptr_t{i} * cb::record_size + (still_second ? cb::second_arm : cb::first_arm);
            const auto centre = plane + std::uintptr_t{body} * 16;
            const float p[3]{at<float>(centre) + at<float>(arm), at<float>(centre + 4) + at<float>(arm + 4), at<float>(centre + 8) + at<float>(arm + 8)};
            if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) continue;
            const auto at_normal = records + std::uintptr_t{i} * cb::record_size + cb::contact_normal;
            const float n[3]{at<float>(at_normal), at<float>(at_normal + 4), at<float>(at_normal + 8)};
            for (std::uint32_t h = 0; h < t.count; ++h) {
                const auto& s = t.holes[h];
                if (!((near_holes >> h) & 1)) continue;
                const bool by_point = inside_shape(s, p, n);
                if (!by_point && !mover_inside(s, m, n)) continue;
                struct { std::uintptr_t world; std::uint32_t index, stamp, group, pad; } contact{world, i, 0, static_cast<std::uint32_t>(group), 0};
                off(&contact);
                ++c.ignored;
                if (!by_point) ++c.by_mover;
                break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return c;
}
void __fastcall pass_detour(std::uintptr_t batch) {
    const auto until = held_until.load(std::memory_order_relaxed);
    const bool holding = until && GetTickCount64() < until;
    // (Guarded bodies are switched off with no table held too: then they are kept nowhere.)
    if (holding || guarded_bodies::held.load(std::memory_order_acquire)) {
        const Table* newest = holding ? newest_table() : nullptr;
        const Table& t = newest ? *newest : no_table;
        const auto off = disable.load(std::memory_order_acquire);
        if (off && (t.count || guarded_bodies::held.load(std::memory_order_acquire))) {
            const auto c = pass_holes(batch, t, off);
            batches.fetch_add(1, std::memory_order_relaxed);
            if (c.looked) looked.fetch_add(c.looked, std::memory_order_relaxed);
            if (c.ignored) ignored.fetch_add(c.ignored, std::memory_order_relaxed);
            if (c.by_mover) by_mover.fetch_add(c.by_mover, std::memory_order_relaxed);
            if (c.kept) kept.fetch_add(c.kept, std::memory_order_relaxed);
            if (c.guarded_off) guarded_off.fetch_add(c.guarded_off, std::memory_order_relaxed);
        }
    }
    original.load(std::memory_order_acquire)(batch);
}
// Whether what a skater's ray met is in a hole that opens to rays: then the ray met nothing.
bool ray_in_hole(const Table& t, const float* from, std::uintptr_t query, std::uintptr_t hit) noexcept {
    __try {
        if (!at<std::uint8_t>(hit + addr::offboard_flight::ray_hit_met)) return false;
        const auto at_place = hit + addr::offboard_flight::ray_hit_place, at_normal = hit + addr::offboard_flight::ray_hit_normal;
        const float p[3]{at<float>(at_place), at<float>(at_place + 4), at<float>(at_place + 8)};
        const float n[3]{at<float>(at_normal), at<float>(at_normal + 4), at<float>(at_normal + 8)};
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return false;
        for (std::uint32_t h = 0; h < t.count; ++h) {
            const auto& s = t.holes[h];
            if (!s.rays || s.keep || (s.ray_query && s.ray_query != query)) continue;
            if (s.near_r2 > 0.0f) {
                const float r[3]{from[0] - s.around[0], from[1] - s.around[1], from[2] - s.around[2]};
                if (!(dot(r, r) <= s.near_r2)) continue;
            }
            if (!inside_shape(s, p, n, true)) continue;
            *reinterpret_cast<std::uint8_t*>(hit + addr::offboard_flight::ray_hit_met) = 0;
            return true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}
bool __fastcall ray_detour(const float* from, const float* to, float radius, std::uintptr_t query, std::uintptr_t hit, std::uint32_t a, std::uint32_t b,
                           std::uint32_t mask) {
    const bool met = original_ray.load(std::memory_order_acquire)(from, to, radius, query, hit, a, b, mask);
    if (!met || !from || !hit) return met;
    const auto until = held_until.load(std::memory_order_relaxed);
    if (!until || GetTickCount64() >= until) return met;
    const Table* t = newest_table();
    if (!t || !t->rays || !ray_in_hole(*t, from, query, hit)) return met;
    rays_missed.fetch_add(1, std::memory_order_relaxed);
    return false;
}
template<std::size_t N> bool same_bytes(std::uintptr_t base, const game::build::Fingerprint& f) noexcept {
    std::array<unsigned char, N> bytes{};
    return memory::peek_bytes(base + f.rva, bytes.data(), N) && bytes == f.bytes;
}
bool known(std::uintptr_t base) noexcept {
    for (const auto* f : {&cb::contact_pass, &cb::disable_contact, &cb::first_shape, &cb::normal, &cb::arms, &cb::bodies, &addr::body_motion::dynamic_test,
                          &addr::body_motion::keyframed_test})
        if (!same_bytes<32>(base, *f)) return false;
    return true;
}
std::uintptr_t image() noexcept { return reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)); }
// Under the owner's mutex, client thread: the hook on the contact pass, once.
bool prepare(Owner& o) noexcept {
    if (o.prepared) return o.prepared > 0;
    o.prepared = -1;
    const auto base = image();
    if (!base || !known(base)) {
        o.why = "the game's contact pass is not the one known";
        logging::log(logging::Level::warning, logging::Channel::runtime, "World holes: the game's contact pass is not the one known here; holes are off.");
        return false;
    }
    disable.store(reinterpret_cast<Disable>(base + cb::disable_contact.rva), std::memory_order_release);
    auto* const target = reinterpret_cast<void*>(base + cb::contact_pass.rva);
    void* relay{};
    HookStatus status;
    {
        HookBatch batch; // (the game is running)
        status = hook_prepare(target, reinterpret_cast<void*>(&pass_detour), &relay);
        if (status == HookOk && relay) {
            original.store(reinterpret_cast<Pass>(relay), std::memory_order_release);
            status = hook_enable(target);
            if (status != HookOk) (void)hook_remove(target);
        }
    }
    if (status != HookOk || !relay) {
        o.why = "the hook on the game's contact pass could not be made";
        logging::log(logging::Level::warning, logging::Channel::runtime, "World holes: the hook on the game's contact pass could not be made ({}).", hook_status_string(status));
        return false;
    }
    o.prepared = 1;
    o.why.clear();
    logging::log(logging::Level::info, logging::Channel::runtime,
                 "World holes: the game's contact pass is looked at; contacts of moving bodies with the level inside a hole are switched off.");
    return true;
}
// Under the owner's mutex, client thread: the hook on the skater's rays, once, when a hole first asks for it.
void prepare_rays(Owner& o) noexcept {
    if (o.rays_prepared) return;
    o.rays_prepared = -1;
    const auto base = image();
    const char* why = "the function is not the one known here";
    if (base && same_bytes<32>(base, addr::offboard_flight::skater_ray)) {
        auto* const target = reinterpret_cast<void*>(base + addr::offboard_flight::skater_ray.rva);
        void* relay{};
        HookStatus status;
        {
            HookBatch batch; // (the game is running)
            status = hook_prepare(target, reinterpret_cast<void*>(&ray_detour), &relay);
            if (status == HookOk && relay) {
                original_ray.store(reinterpret_cast<Ray>(relay), std::memory_order_release);
                status = hook_enable(target);
                if (status != HookOk) (void)hook_remove(target);
            }
        }
        if (status == HookOk && relay) {
            o.rays_prepared = 1;
            logging::log(logging::Level::info, logging::Channel::runtime,
                         "World holes: a skater's own rays are looked at; they meet nothing inside a hole that opens to them.");
            return;
        }
        why = hook_status_string(status);
    }
    logging::log(logging::Level::warning, logging::Channel::runtime,
                 "World holes: a skater's own rays are not looked at ({}); a skater on foot stands over a hole in a floor.", why);
}
void say(Owner& o, std::uint64_t now) {
    if (now - o.said_at < 4000) return;
    const auto b = batches.load(std::memory_order_relaxed), l = looked.load(std::memory_order_relaxed), i = ignored.load(std::memory_order_relaxed);
    const auto g = rays_missed.load(std::memory_order_relaxed), y = by_mover.load(std::memory_order_relaxed);
    const auto k = kept.load(std::memory_order_relaxed), f = guarded_off.load(std::memory_order_relaxed);
    if (o.said_at && b != o.said_batches)
        logging::log(logging::Level::info, logging::Channel::runtime,
                     "World holes: in {:.0f} s, {} contact batch(es) with a hole held; {} contact(s) of a moving body with the level looked at, {} inside a hole switched off ({} by the body's own place); "
                     "{} ray(s) of a skater made to miss; {} contact(s) with a guarded copy kept, {} switched off ({} hole(s) and keep region(s) now).",
                     (now - o.said_at) / 1000.0, b - o.said_batches, l - o.said_looked, i - o.said_ignored, y - o.said_by_mover, g - o.said_rays, k - o.said_kept, f - o.said_off, o.asked);
    o.said_at = now;
    o.said_batches = b;
    o.said_looked = l;
    o.said_ignored = i;
    o.said_by_mover = y;
    o.said_rays = g;
    o.said_kept = k;
    o.said_off = f;
}
} // namespace

bool watch() {
    auto& o = owner_state();
    std::lock_guard lock(o.mutex);
    return prepare(o);
}
bool available() noexcept {
    static const bool value = [] { const auto base = image(); return base && known(base); }();
    return value;
}
std::string set_holes(std::string_view owner, std::span<const Hole> holes) {
    if (holes.empty() || holes.size() > most) return "one to eight holes and keep regions";
    Table t{};
    for (const auto& h : holes) {
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(h.point[i]) || !std::isfinite(h.normal[i]) || !std::isfinite(h.right[i])) return "a hole's point, normal and right are finite";
        if (h.keep_world) {
            if (!(h.half_width >= 0.05f && h.half_width <= keep_half_most && h.half_height >= 0.05f && h.half_height <= keep_half_most))
                return std::format("a keep region's half sizes are 0.05 to {} m", keep_half_most);
            if (!(h.front >= keep_front_least && h.front <= hole_front_most && h.back >= 0.0f && h.back <= keep_back_most && h.front > -h.back))
                return std::format("a keep region reaches from {} to {} m in front to 0 to {} m behind, its front before its back", keep_front_least,
                                   hole_front_most, keep_back_most);
        } else {
            if (!(h.half_width >= 0.05f && h.half_width <= hole_half_most && h.half_height >= 0.05f && h.half_height <= hole_half_most))
                return std::format("a hole's half sizes are 0.05 to {} m", hole_half_most);
            if (!(h.front >= 0.0f && h.front <= hole_front_most && h.back >= 0.0f && h.back <= hole_back_most)) return std::format("a hole reaches 0 to {} m in front and 0 to {} m behind", hole_front_most, hole_back_most);
        }
        if (!(h.facing >= 0.0f && h.facing <= 1.0f)) return "a hole's facing is 0 to 1";
        if (h.floor_known && !std::isfinite(h.floor_y)) return "a hole's ground height is finite";
        if (!(h.near_radius >= 0.0f && h.near_radius <= 10.0f) || !std::isfinite(h.around[0]) || !std::isfinite(h.around[1]) || !std::isfinite(h.around[2]))
            return "a hole's near radius is 0 to 10 m, about a finite point";
        if (!shape_of(h, t.holes[t.count])) return "a hole's normal is a direction and its right lies along the surface";
        t.rays = t.rays || t.holes[t.count].rays;
        ++t.count;
    }
    auto& o = owner_state();
    std::lock_guard lock(o.mutex);
    const std::uint64_t now = GetTickCount64();
    if (!o.owner.empty() && o.owner != owner && now <= o.until) return "another plugin's holes hold";
    if (!prepare(o)) return o.why;
    if (t.rays) prepare_rays(o);
    t.until = now + hold_ms;
    publish(t);
    o.owner = std::string(owner);
    o.asked = t.count;
    o.until = t.until;
    say(o, now);
    return {};
}
void end_holes(std::string_view owner) {
    auto& o = owner_state();
    std::lock_guard lock(o.mutex);
    if (o.owner != owner) return;
    Table t{};
    if (tables.newest.load(std::memory_order_relaxed)) publish(t);
    o.until = 0;
    o.asked = 0;
}
} // namespace dingosdk::world_holes
