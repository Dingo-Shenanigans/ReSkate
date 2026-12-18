#include "camera_carry.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/camera_cut.h"
#include "Engine/Game/Build/20260929/engine.h"
#include "Engine/Game/UI/game_view.h"
#include "Engine/Game/Build/supported_build.h"
#include "client_source_spawn.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <initializer_list>
#include <mutex>
#include <numbers>
#include <vector>

namespace dingosdk::camera_carry {
namespace {
namespace build = addr::camera_cut;

// What a cut or a carry asks of the camera is let go of when the camera shown has not updated for this long since
// (a level loading): what it was asked for is long over, and the next camera found is not the one it was asked of.
constexpr std::uint64_t asked_for_ms = 1000;

// Each of these functions of the game's starts as it was read.
bool fingerprints_hold(std::uintptr_t base, std::initializer_list<game::build::Fingerprint> contracts) noexcept {
    for (const auto& contract : contracts) {
        std::array<unsigned char, 32> actual{};
        if (!memory::peek(base + contract.rva, actual) || actual != contract.bytes) return false;
    }
    return true;
}
// The game's code is as it was read: the function that sets the byte, the update that reads it and
// clears it, and both of those places in it.
bool cut_contracts(std::uintptr_t base) noexcept {
    std::remove_const_t<decltype(build::update_reads_cut_bytes)> reads{};
    std::remove_const_t<decltype(build::update_clears_cut_bytes)> clears{};
    return fingerprints_hold(base, {build::request_contract, build::update_contract}) &&
           memory::peek(base + build::update_reads_cut, reads) && reads == build::update_reads_cut_bytes &&
           memory::peek(base + build::update_clears_cut, clears) && clears == build::update_clears_cut_bytes;
}
// The game's code that keeps the yaws a carry turns is as it was read.
bool carry_contracts(std::uintptr_t base) noexcept { return fingerprints_hold(base, {build::follower_contract, build::free_contract}); }

template<class T> bool store(std::uintptr_t address, T value) noexcept {
    __try {
        *reinterpret_cast<volatile T*>(address) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// The game's own camera shown and the manager that updates it, as far as they can be told: the camera of the game's
// own class, its manager naming it back, and the bytes round the cut flags (0 or 1: anything else there, and this is
// not the manager). 0, and why not, otherwise.
std::uintptr_t own_manager(std::uintptr_t base, std::uintptr_t& camera, const char*& why) noexcept {
    const auto refuse = [&](const char* reason) {
        why = reason;
        return std::uintptr_t{0};
    };
    const auto view = latest_game_view();
    if (!view || !view->camera || (view->camera & 7)) return refuse("the game's camera is not known yet");
    std::uintptr_t vtable{}, manager{}, back{};
    if (!memory::peek(view->camera, vtable) || vtable != base + addr::engine::camera_vtable)
        return refuse("the camera shown is not the game's own");
    if (!memory::peek(view->camera + build::camera_manager_offset, manager) || !manager || (manager & 7) ||
        !memory::peek(manager + build::manager_camera_offset, back) || back != view->camera)
        return refuse("the game's camera has nothing updating it");
    std::array<std::uint8_t, 3> flags{};
    if (!memory::peek(manager + build::manager_cut_offset - 1, flags) || flags[0] > 1 || flags[1] > 1 || flags[2] > 1)
        return refuse("the game's camera is not as ReSkate knows it");
    camera = view->camera;
    return manager;
}

constexpr float pi = std::numbers::pi_v<float>;
float wrap(float a) noexcept { return std::isfinite(a) ? std::remainder(a, 2 * pi) : 0.0f; } // (-pi to pi)
struct Carry {
    // A cut asked (cut()): when, 0 for none. The camera's own thread sets the game's byte at its next update, before the
    // update reads it: set from the client thread, it could land after that read and be cleared unused, or in a manager
    // let go of meanwhile.
    std::atomic<std::uint64_t> cut_asked{};
    std::mutex mutex;
    std::atomic<bool> waiting{};
    std::uint64_t owner{}; // (whose the carry waiting or held is: camera_carry::owner_of; under the mutex)
    std::array<float, 4> rotation{0, 0, 0, 1};
    std::uint64_t asked{}, until{};
    bool for_warp{};
    std::uint32_t warps_done{}, warps_refused{};
    std::atomic<unsigned> cuts_left{};  // updates after the carry that are cut too (the skater's place settles for a few)
    unsigned said{};
    int free_sign{};                    // the free yaw's sign against a heading, once it was told for sure
    std::uintptr_t sign_manager{};      // (for the camera of this manager: a new level's camera tells its own)
    // The hold (carry's hold_ms): after a carry of a turn, each follower's own ideal heading (worked out by the game
    // every update from what it follows, which turns after the skater does, smoothed) is still behind by part of the
    // turn; until it has caught up, or hold_until, each update the follower is put where its ideal would be turned whole,
    // so the camera looks the new way at once and does not swing back and round again. hold_ms is set under the mutex;
    // held, held_count, held_turn and held_updates only the camera's own thread touches; hold_until and cuts_left, which
    // stop() clears from the client thread too, are atomic.
    std::uint32_t hold_ms{};
    struct Held {
        std::uintptr_t node{};
        float ideal{}; // the game's ideal heading when it was carried
    };
    std::array<Held, 4> held{};
    std::size_t held_count{};
    float held_turn{};
    std::atomic<std::uint64_t> hold_until{};
    unsigned held_updates{};
};
Carry& carry_state() { static auto* value = new Carry; return *value; }
}

std::string cut(std::uintptr_t base) noexcept {
    try {
        if (!base) return "the game is not ready";
        static const bool sound = cut_contracts(base);
        if (!sound) return "the game's camera is not as ReSkate knows it";
        std::uintptr_t camera{};
        const char* why = "";
        if (!own_manager(base, camera, why)) return why;
        // (The byte itself is set by on_update, on the camera's own thread: see Carry::cut_asked.)
        carry_state().cut_asked.store(GetTickCount64(), std::memory_order_relaxed);
        static std::atomic<unsigned> said{};
        if (said.fetch_add(1, std::memory_order_relaxed) < 8)
            logging::log(logging::Level::info, logging::Channel::plugins, "Camera: a cut asked of the game's camera.");
        return {};
    } catch (...) {
        return "the game's camera could not be reached";
    }
}

// ---- carry ---------------------------------------------------------------------------------------
namespace {
// A node's children, by the two calls of its table. The game's own code, on the thread that updates the camera.
bool children(std::uintptr_t node, std::uintptr_t count_call, std::uintptr_t child_call, std::array<std::uintptr_t, 16>& out, std::uint32_t& count) noexcept {
    __try {
        count = reinterpret_cast<std::uint32_t (*)(std::uintptr_t)>(count_call)(node);
        if (count > out.size()) count = static_cast<std::uint32_t>(out.size());
        for (std::uint32_t i = 0; i < count; ++i) out[i] = reinterpret_cast<std::uintptr_t (*)(std::uintptr_t, std::uint32_t)>(child_call)(node, i);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        count = 0;
        return false;
    }
}
struct Found {
    std::uintptr_t node{};
    bool follower{};
};
// Every node of the camera's that keeps a yaw: the four stacks' entries and what is under them (at most 256 nodes,
// eight deep), into `found`. Nothing is written. Only nodes the game's own lists give are asked for their children,
// through their own table's count and child calls, guarded (the game keeps no type information to check their class
// by; a node not of the camera's would be on none of those lists). (Its lists kept from call to call: the camera's thread walks them every
// update of a hold.)
void yaw_nodes(std::uintptr_t base, std::uintptr_t manager, std::string& why, std::vector<Found>& found) {
    found.clear();
    const std::uintptr_t image_end = base + supported_build::game_image_size;
    const auto in_image = [&](std::uintptr_t p) { return p >= base && p < image_end; };
    std::uintptr_t root{}, root_vtable{};
    if (!memory::peek(manager + build::manager_root_offset, root) || !root || (root & 7) || !memory::peek(root, root_vtable) ||
        root_vtable != base + build::root_vtable) {
        why = "the camera's root is not as ReSkate knows it";
        return;
    }
    thread_local std::vector<std::pair<std::uintptr_t, std::uint32_t>> todo;
    thread_local std::vector<std::uintptr_t> seen;
    todo.clear(), seen.clear();
    for (const auto offset : build::root_stack_offsets) {
        std::uintptr_t stack{}, begin{}, end{};
        if (!memory::peek(root + offset, stack) || !stack || (stack & 7) || !memory::peek(stack + build::stack_begin_offset, begin) ||
            !memory::peek(stack + build::stack_end_offset, end) || begin > end || (end - begin) % build::entry_size || end - begin > 64 * build::entry_size)
            continue;
        for (auto entry = begin; entry < end; entry += build::entry_size) {
            std::uintptr_t node{};
            if (memory::peek(entry + build::entry_node_offset, node) && node && !(node & 7)) todo.emplace_back(node, 0u);
        }
    }
    while (!todo.empty() && seen.size() < 256) {
        const auto [node, depth] = todo.back();
        todo.pop_back();
        if (std::find(seen.begin(), seen.end(), node) != seen.end()) continue;
        seen.push_back(node);
        std::uintptr_t vtable{}, count_call{}, child_call{};
        if (!memory::peek(node, vtable) || !in_image(vtable) || !memory::peek(vtable + build::node_count_slot, count_call) ||
            !memory::peek(vtable + build::node_child_slot, child_call) || !in_image(count_call) || !in_image(child_call))
            continue;
        const std::uintptr_t rva = vtable - base;
        if (std::find(build::follower_vtables.begin(), build::follower_vtables.end(), rva) != build::follower_vtables.end())
            found.push_back({node, true});
        else if (rva == build::free_vtable)
            found.push_back({node, false});
        if (depth >= 8) continue;
        std::array<std::uintptr_t, 16> under{};
        std::uint32_t count{};
        if (!children(node, count_call, child_call, under, count)) continue;
        for (std::uint32_t i = 0; i < count; ++i)
            if (under[i] && !(under[i] & 7)) todo.emplace_back(under[i], depth + 1);
    }
}
}

std::string carry(std::uintptr_t base, const std::array<float, 4>& rotation, std::uint32_t hold_ms, std::uint64_t owner) noexcept {
    try {
        if (!base) return "the game is not ready";
        // (Nothing is asked of the camera where the carry cannot be made: a cut alone, asked before a warp's physics
        // step, would be used up where the skater was.)
        static const bool sound = cut_contracts(base) && carry_contracts(base);
        if (!sound) return "the game's camera is not as ReSkate knows it";
        std::uintptr_t camera{};
        const char* why = "";
        if (!own_manager(base, camera, why)) return why;
        auto& c = carry_state();
        const auto warp = plugin_warp_report();
        std::lock_guard lock(c.mutex);
        const auto now = GetTickCount64();
        if (c.waiting.load(std::memory_order_relaxed) && now - c.asked <= asked_for_ms) {
            // (One not yet carried out goes with this one: the camera turned by it, then by this.)
            const auto& a = rotation;
            const auto b = c.rotation;
            c.rotation = {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
                          a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
        } else {
            c.rotation = rotation;
        }
        c.hold_ms = std::min<std::uint32_t>(hold_ms, 5000);
        c.owner = owner;
        c.asked = now;
        c.until = c.asked + 400;
        c.for_warp = warp.pending;
        c.warps_done = warp.done;
        c.warps_refused = warp.refused;
        c.waiting.store(true, std::memory_order_release);
        return {};
    } catch (...) {
        return "the game's camera could not be reached";
    }
}

void stop(std::uint64_t owner) noexcept {
    try {
        auto& c = carry_state();
        std::lock_guard lock(c.mutex);
        if (c.owner != owner) return;
        c.owner = 0;
        c.waiting.store(false, std::memory_order_release);
        c.hold_until.store(0, std::memory_order_relaxed);
        c.cuts_left.store(0, std::memory_order_relaxed);
    } catch (...) {}
}
void on_update(std::uintptr_t base, std::uintptr_t updating) noexcept {
    auto& c = carry_state();
    try {
        if (!c.cut_asked.load(std::memory_order_relaxed) && !c.cuts_left.load(std::memory_order_relaxed) &&
            !c.hold_until.load(std::memory_order_relaxed) && !c.waiting.load(std::memory_order_relaxed))
            return;
        std::uintptr_t camera{};
        const char* refused = "";
        const auto manager = own_manager(base, camera, refused);
        // Only the update of the camera shown: another manager's update is left alone, and what is asked waits for the
        // shown one's (`updating` 0: not known, taken as the shown one's). With no camera of the game's own shown, what
        // is asked is let go of below: nothing is there to take it.
        if (manager && updating && manager != updating) return;
        // A cut asked (cut()).
        if (const auto asked = c.cut_asked.exchange(0, std::memory_order_relaxed); asked && manager && GetTickCount64() - asked <= asked_for_ms)
            (void)store<std::uint8_t>(manager + build::manager_cut_offset, 1);
        // The updates after a carry: cut again, the skater's place settling for a few steps after it was moved. (Counted
        // down only here: one stop() cleared meanwhile stays cleared.)
        if (auto left = c.cuts_left.load(std::memory_order_relaxed);
            left && c.cuts_left.compare_exchange_strong(left, left - 1, std::memory_order_relaxed) && manager)
            (void)store<std::uint8_t>(manager + build::manager_cut_offset, 1);
        // The hold (see Carry): what the game's ideal has not yet made of the turn, made up for.
        if (const auto until = c.hold_until.load(std::memory_order_relaxed); until) {
            bool holding = GetTickCount64() < until;
            // Each update, only a follower the game's camera still has: one it has let go of (a bail's camera put in its
            // place, a cut) is freed memory, soon the game's for something else, and a yaw written there broke the
            // game's own lists (a crash in its update passes' job lists, 2026-12-16, a slam just after a warp).
            thread_local std::vector<Found> live;
            live.clear();
            if (holding && manager) {
                std::string why;
                yaw_nodes(base, manager, why, live);
            }
            bool lost = false;
            float most_left = 0.0f;
            for (std::size_t i = 0; holding && i < c.held_count; ++i) {
                const auto& h = c.held[i];
                if (std::none_of(live.begin(), live.end(), [&](const Found& n) { return n.follower && n.node == h.node; })) {
                    lost = true;
                    continue;
                }
                float ideal{};
                if (!memory::peek(h.node + build::follower_ideal_yaw_offset, ideal) || !std::isfinite(ideal) || std::abs(ideal) > 7) continue;
                const float left = wrap(c.held_turn - wrap(ideal - h.ideal));
                most_left = std::max(most_left, std::abs(left));
                if (std::abs(left) < 0.03f) continue;
                (void)store(h.node + build::follower_yaw_offset, wrap(ideal + left));
            }
            ++c.held_updates;
            // (Caught up after the first few updates, or the time is up: the game's own easing from here.)
            if (!holding || lost || (c.held_updates > 2 && most_left < 0.03f)) c.hold_until.store(0, std::memory_order_relaxed);
        }
        if (!c.waiting.load(std::memory_order_relaxed)) return;
        std::unique_lock lock(c.mutex, std::try_to_lock);
        // (Looked at again under the lock: stop() may have let it go since.)
        if (!lock || !c.waiting.load(std::memory_order_relaxed)) return;
        const auto now = GetTickCount64();
        if (now - c.asked > asked_for_ms) {
            c.waiting.store(false, std::memory_order_release);
            return;
        }
        if (c.for_warp && now < c.until) {
            // (Whether the warp still waits, then its counts: its physics step counts it before it stops waiting, so
            // counts read after it was seen to stop include it.)
            const bool pending = plugin_warp_report().pending;
            const auto warp = plugin_warp_report();
            if (pending && warp.done == c.warps_done) return; // (its physics step has not come yet)
            if (warp.done == c.warps_done && warp.refused != c.warps_refused) { // (refused: the skater was not moved)
                c.waiting.store(false, std::memory_order_release);
                return;
            }
        }
        c.waiting.store(false, std::memory_order_release);
        std::array<float, 16> m{};
        if (!manager || !memory::peek(camera + build::camera_world_offset, m)) return;
        if (manager != c.sign_manager) c.free_sign = 0, c.sign_manager = manager;
        // How far the rotation turns the way the camera looks, about the upright; the rotation's own turn of the
        // world's forward where the camera looks straight up or down before or after.
        const auto turned = [&](const std::array<float, 3>& v) {
            const auto& q = c.rotation;
            const std::array<float, 3> u{q[0], q[1], q[2]};
            const std::array<float, 3> t{u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
            const std::array<float, 3> tt{u[1] * t[2] - u[2] * t[1], u[2] * t[0] - u[0] * t[2], u[0] * t[1] - u[1] * t[0]};
            return std::array<float, 3>{v[0] + 2 * (q[3] * t[0] + tt[0]), v[1] + 2 * (q[3] * t[1] + tt[1]), v[2] + 2 * (q[3] * t[2] + tt[2])};
        };
        std::array<float, 3> forward{-m[8], -m[9], -m[10]};
        auto after = turned(forward);
        if (std::hypot(forward[0], forward[2]) < 0.2f || std::hypot(after[0], after[2]) < 0.2f) forward = {0, 0, 1}, after = turned(forward);
        if (std::hypot(after[0], after[2]) < 0.2f) forward = {1, 0, 0}, after = turned(forward);
        const float turn = wrap(std::atan2(after[0], after[2]) - std::atan2(forward[0], forward[2]));
        const float heading = std::atan2(-m[8], -m[10]);
        std::string why;
        std::vector<Found> nodes;
        yaw_nodes(base, manager, why, nodes);
        std::size_t turned_count = 0;
        c.held_count = 0, c.held_updates = 0, c.hold_until.store(0, std::memory_order_relaxed);
        for (const auto& n : nodes) {
            if (n.follower) {
                float yaw{}, ideal{};
                if (!memory::peek(n.node + build::follower_yaw_offset, yaw) || !memory::peek(n.node + build::follower_ideal_yaw_offset, ideal)) continue;
                const bool ok = std::isfinite(yaw) && std::isfinite(ideal) && std::abs(yaw) < 7 && std::abs(ideal) < 7 &&
                                store(n.node + build::follower_yaw_offset, wrap(yaw + turn)) && store(n.node + build::follower_ideal_yaw_offset, wrap(ideal + turn));
                if (ok) ++turned_count;
                // (Held while its ideal catches up; a turn of less than about 3 degrees is not.)
                if (ok && c.hold_ms && std::abs(turn) > 0.05f && c.held_count < c.held.size()) c.held[c.held_count++] = {n.node, ideal}, c.held_turn = turn;
            } else {
                std::uintptr_t data{};
                std::uint8_t relative{1};
                float yaw{};
                if (!memory::peek(n.node + build::node_data_offset, data) || !data || !memory::peek(data + build::free_data_relative_offset, relative) ||
                    !memory::peek(n.node + build::free_yaw_offset, yaw))
                    continue;
                // Its sign and unit against a heading, from its value beside the camera's heading now: the same,
                // the other way round, or either half a turn on (the way from what it looks at); radians, or degrees.
                if (!relative && std::isfinite(yaw)) {
                    struct Way { float sign, offset, unit; };
                    static constexpr Way ways[]{{1, 0, 1}, {-1, 0, 1}, {1, pi, 1}, {-1, pi, 1}, {1, 0, 180 / pi}, {-1, 0, 180 / pi}};
                    const Way* is = nullptr;
                    int matches = 0;
                    const float told = static_cast<float>(c.free_sign);
                    for (const auto& w : ways) {
                        if (w.unit != 1 && std::abs(yaw) < 6.4f && std::abs(heading) > 0.2f && std::abs(std::abs(heading) - pi) > 0.2f) continue; // (radians do)
                        if (std::abs(wrap(yaw / w.unit - (w.sign * heading + w.offset))) < 0.08f) {
                            ++matches;
                            // (A way in degrees never in place of one in radians, which are tried first: near a heading
                            // of 0 a small yaw in radians fits degrees too. Between ways of one unit, the sign told before.)
                            if (!is || (w.unit == is->unit && c.free_sign && w.sign == told && is->sign != told)) is = &w;
                        }
                    }
                    if (is) {
                        if (matches == 1) c.free_sign = is->sign > 0 ? 1 : -1;
                        const float value = is->unit == 1 ? wrap(yaw + is->sign * turn) : yaw + is->sign * turn * is->unit;
                        if (store(n.node + build::free_yaw_offset, value)) ++turned_count;
                    }
                }
            }
        }
        (void)store<std::uint8_t>(manager + build::manager_cut_offset, 1);
        c.cuts_left.store(3, std::memory_order_relaxed);
        if (c.held_count) c.hold_until.store(now + c.hold_ms, std::memory_order_relaxed);
        if (c.said++ < 60)
            logging::log(logging::Level::debug, logging::Channel::plugins,
                         "Camera: carried {} ms after it was asked{}, to turn {:.2f}: {} of the {} parts that keep a yaw turned{}{}.",
                         now - c.asked, c.for_warp ? " (after the skater's warp)" : "", turn, turned_count, nodes.size(), why.empty() ? "" : "; ", why);
    } catch (...) {}
}
}
