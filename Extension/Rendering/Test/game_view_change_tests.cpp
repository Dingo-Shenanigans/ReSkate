#include "Extension/Rendering/game_view_change.h"
#include "Extension/Rendering/game_view_list.h"
#include "Extension/Rendering/view_requests.h"
#include <cmath>
#include <chrono>
#include <cstring>
#include <future>
#include <iostream>
#include <stdexcept>

namespace {
using namespace dingosdk::zoomed_view;
namespace shift = dingosdk::shifted_view;
void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
bool near(std::optional<float> value, float want) { return value && std::abs(*value - want) < 1e-5f; }

// The game sets its view's field of view again every frame: each frame is zoomed from the game's own.
void zooms_the_games_own_every_frame() {
    Zoomed z;
    check(!step(z, 0x1000, 1.0f, 1.0f), "No zoom: the view left alone");
    check(near(step(z, 0x1000, 1.0f, 0.8f), 0.8f), "Zoomed from the game's own");
    check(near(step(z, 0x1000, 1.0f, 0.8f), 0.8f), "The game set its own again: zoomed from it again");
    check(near(step(z, 0x1000, 1.2f, 0.5f), 0.6f), "The game's own changed: zoomed from the new one");
}
// The game leaves its view as it was (its setter has nothing new): what was written here is never zoomed again.
void never_zooms_its_own_zoom() {
    Zoomed z;
    check(near(step(z, 0x1000, 1.0f, 0.8f), 0.8f), "Zoomed");
    check(!step(z, 0x1000, 0.8f, 0.8f), "Its own zoom found again: left as it is, not zoomed twice");
    check(near(step(z, 0x1000, 0.8f, 0.5f), 0.5f), "A new zoom is on the game's own, not on the zoomed one");
}
// The zoom ends: the game's own given back, unless the game set it itself.
void gives_the_games_own_back() {
    Zoomed z;
    (void)step(z, 0x1000, 1.0f, 0.8f);
    check(near(step(z, 0x1000, 0.8f, 1.0f), 1.0f), "The game's own given back");
    check(!step(z, 0x1000, 1.0f, 1.0f), "And then left alone");
    (void)step(z, 0x1000, 1.0f, 0.8f);
    check(!step(z, 0x1000, 1.0f, 1.0f), "The game set its own: nothing to give back");
}
// Another view, or none, or a field of view that is no number: started again from what is there.
void starts_again_on_another_view() {
    Zoomed z;
    (void)step(z, 0x1000, 1.0f, 0.8f);
    check(near(step(z, 0x2000, 0.8f, 0.5f), 0.4f), "Another view: its own is what it has");
    check(!step(z, 0, 0.0f, 0.5f), "No view: nothing");
    check(!step(z, 0x2000, std::nanf(""), 0.5f), "No number: nothing");
    check(near(step(z, 0x2000, 1.0f, 0.5f), 0.5f), "Then from the view's own again");
}
// The overlay and camera.get must agree with the drawn view even at both limits. A frame
// holding a clamped value still belongs to this zoom, so releasing restores the original.
void projection_matches_clamped_zoom() {
    constexpr auto radians = std::numbers::pi_v<float> / 180.0f;
    const auto check_limit = [&](float degrees, float scale, float limit) {
        Zoomed z;
        const float own = degrees * radians;
        const auto snapshot = dingosdk::adjusted_game_view({{}, degrees}, {scale, {}});
        const float projected = snapshot.vertical_fov;
        check(near(projected / snapshot.change.zoom, degrees), "Clamped camera metadata recovers the native FOV");
        check(dingosdk::valid_view_fov(projected) && std::tan(projected * radians / 2) > 0, "A usable projection");
        check(near(projected * radians, limit), "Projected FOV is clamped");
        check(near(step(z, 0x1000, own, scale), limit), "Drawn FOV is clamped");
        check(!step(z, 0x1000, limit, scale), "A held limit is not scaled again");
        check(near(step(z, 0x1000, limit, 1.0f), own), "Release restores the FOV at the limit");
    };
    check_limit(120.0f, 2.0f, 3.1f);
    check_limit(2.0f, 0.25f, 0.01f);
    check(near(dingosdk::adjusted_game_view({{}, 72.0f}, {}).vertical_fov, 72.0f), "Unzoomed FOV");
}
// What the overlay is told was put on (drawn): the zoom written, and 1 whenever nothing was: no zoom, no view, a step that
// changed nothing (a zoom asked for at the limit the view is at already), and once the zoom ends.
void the_drawn_zoom_is_what_was_put_on() {
    Zoomed z;
    check(!step(z, 0x1000, 1.0f, 1.0f) && drawn(z) == 1.0f, "No zoom: 1 drawn");
    check(near(step(z, 0x1000, 1.0f, 0.8f), 0.8f) && near(drawn(z), 0.8f), "Zoomed: 0.8 drawn");
    check(!step(z, 0x1000, 0.8f, 0.8f) && near(drawn(z), 0.8f), "Held: still 0.8 drawn");
    check(near(step(z, 0x1000, 0.8f, 1.0f), 1.0f) && drawn(z) == 1.0f, "Let go: 1 drawn");
    Zoomed limit;
    check(!step(limit, 0x1000, dingosdk::view_fov_max_rad, 2.0f), "Wider asked for at the widest: nothing changed");
    check(drawn(limit) == 1.0f, "Nothing changed: 1 drawn");
    Zoomed none;
    check(!step(none, 0, 0.0f, 0.5f) && drawn(none) == 1.0f, "No view: 1 drawn");
}
// A camera looking along -z from (1, 2, 3), its origin at (1, 0, 0): its rows right, up, back and position.
shift::Camera camera_at(float y) {
    shift::Camera c{};
    const float world[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, y, 3, 1};
    for (int i = 0; i < 16; ++i) c[16 + i] = c[i] = world[i];
    c[12] = 0; // (measured from the origin)
    c[32] = 1;
    return c;
}
// The game sets its camera every frame: each frame moved from the game's own, along the camera's own axes.
void shifts_the_games_own_every_frame() {
    shift::Shifted z;
    check(!shift::step(z, 0x1000, camera_at(2), {0, 0, 0}), "No shift: the camera left alone");
    auto set = shift::step(z, 0x1000, camera_at(2), {0, 0.3f, 0.5f});
    check(set && std::abs((*set)[16 + 13] - 2.3f) < 1e-5f && std::abs((*set)[16 + 14] - 3.5f) < 1e-5f, "Moved up and back, in the world");
    check(std::abs((*set)[13] - 2.3f) < 1e-5f && std::abs((*set)[12] - 0.0f) < 1e-5f, "And measured from the origin");
    check(std::abs((*set)[32] - 1.0f) < 1e-6f, "The origin as it was");
    set = shift::step(z, 0x1000, camera_at(2.5f), {0, 0.3f, 0});
    check(set && std::abs((*set)[16 + 13] - 2.8f) < 1e-5f, "The game moved its own: moved from the new one");
}
// What was written here is never moved again, and the game's own comes back as the shift ends.
void never_shifts_its_own_shift() {
    shift::Shifted z;
    const auto moved = *shift::step(z, 0x1000, camera_at(2), {0, 0.3f, 0});
    check(!shift::step(z, 0x1000, moved, {0, 0.3f, 0}), "Its own found again: left as it is");
    const auto back = shift::step(z, 0x1000, moved, {0, 0, 0});
    check(back && std::abs((*back)[16 + 13] - 2.0f) < 1e-5f, "The game's own given back");
    check(!shift::step(z, 0x1000, camera_at(2), {0, 0, 0}), "And then left alone");
    shift::Camera broken = camera_at(2);
    broken[5] = std::nanf("");
    check(!shift::step(z, 0x1000, broken, {0, 0.3f, 0}), "A camera that is no number: left alone");
}
// The shift asked for is the shift read; and the drawn camera (camera.get, the overlay) is moved by the shift put on the view,
// along its own axes, not by the one asked for.
void the_drawn_camera_takes_the_shift() {
    const std::array<float, 3> offset{0.5f, 0.3f, -0.2f};
    check(dingosdk::drawn_view_change().shift == std::array<float, 3>{}, "Asked for, not yet put on: none drawn");
    dingosdk::set_drawn_view_change({1.0f, offset});
    // A camera turned a quarter round (right along -z, up along y, back along x) at (1, 2, 3).
    const std::array<float, 16> world = {0, 0, -1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 1, 2, 3, 1};
    const auto drawn = dingosdk::adjusted_game_view({world, 60}, dingosdk::drawn_view_change()).world;
    check(std::abs(drawn[12] - 0.8f) < 1e-6f && std::abs(drawn[13] - 2.3f) < 1e-6f && std::abs(drawn[14] - 2.5f) < 1e-6f,
          "Moved along its own right, up and back");
    dingosdk::set_drawn_view_change({});
    check(dingosdk::adjusted_game_view({world, 60}, dingosdk::drawn_view_change()).world == world, "No shift: as it is");
}
// The fourth number of each row is nothing the game keeps and is often no number at all: the camera is still shifted, its
// own still told from the one written here, and given back as the shift ends.
void shifts_with_no_number_in_the_fourths() {
    shift::Shifted z;
    shift::Camera c = camera_at(2);
    for (std::size_t i = 3; i < c.size(); i += 4) c[i] = std::nanf("");
    const auto moved = shift::step(z, 0x1000, c, {0, 0.3f, 0});
    check(moved && std::abs((*moved)[16 + 13] - 2.3f) < 1e-5f, "Shifted with no number in the fourths");
    check(!shift::step(z, 0x1000, *moved, {0, 0.3f, 0}), "Its own found again, the fourths no number: left as it is");
    const auto back = shift::step(z, 0x1000, *moved, {0, 0, 0});
    check(back && std::abs((*back)[16 + 13] - 2.0f) < 1e-5f, "The game's own given back");
    shift::Camera broken = c;
    broken[16 + 13] = std::nanf("");
    check(!shift::step(z, 0x1000, broken, {0, 0.3f, 0}), "A number it keeps that is no number: left alone");
}

using dingosdk::ViewChange, dingosdk::GameView;
namespace views = dingosdk::world_views;
constexpr ViewChange effect{0.5f, {0, 0.5f, 0}};
constexpr float rad = std::numbers::pi_v<float> / 180.0f;
constexpr std::uintptr_t player = 0x1000;

GameView gameplay(float degrees = 60, float height = 1.5f) {
    const auto camera = camera_at(height);
    GameView view{};
    std::copy_n(camera.begin() + 16, 16, view.world.begin());
    view.vertical_fov = degrees;
    view.camera = 0x2000;
    return view;
}

void spectate_and_cached_camera() {
    for (const bool release_before : {true, false}) {
        dingosdk::set_drawn_view_change(effect);
        const auto learned = dingosdk::publish_game_view(gameplay());
        const auto cached = dingosdk::latest_game_view().value();
        check(learned.vertical_fov == 60 && learned.world[13] == 1.5f, "Spectate learns the original camera");
        check(cached.vertical_fov == 30 && cached.world[13] == 2, "Gameplay projects the drawn camera");
        if (release_before) dingosdk::set_drawn_view_change({});
        dingosdk::publish_game_view(learned);
        const auto spectating = dingosdk::latest_game_view().value();
        check(spectating.vertical_fov == (release_before ? 60 : 30) && spectating.world[13] == (release_before ? 1.5f : 2.0f),
              "Entering Spectate applies any remaining adjustment once");
        dingosdk::set_drawn_view_change({});
        dingosdk::publish_game_view(learned);
        const auto released = dingosdk::latest_game_view().value();
        check(released.world[13] == 1.5f && released.vertical_fov == 60, "Unloading during Spectate restores the framing");

        for (const auto later : {ViewChange{}, ViewChange{1.5f, {1, -1, 1}}}) {
            dingosdk::set_drawn_view_change(later);
            const auto fallback = dingosdk::refreshed_game_view(cached, [](auto, auto& m, float&) {
                m[13] = 42;
                return false;
            });
            const auto& m = fallback.world;
            const auto& offset = fallback.change.shift;
            check(near(fallback.vertical_fov / fallback.change.zoom, 60), "Cached FOV and zoom are from the same frame");
            for (int i = 0; i < 3; ++i)
                check(near(m[12 + i] - m[i] * offset[0] - m[4 + i] * offset[1] - m[8 + i] * offset[2], learned.world[12 + i]),
                      "The documented camera.get formula recovers the native position after a failed read");
            const auto live = dingosdk::refreshed_game_view(cached, [&](auto address, auto& world, float& fov) {
                world = learned.world;
                fov = learned.vertical_fov;
                return address == learned.camera;
            });
            check(live.change == later && live.world[13] == 1.5f + later.shift[1] && near(live.vertical_fov, 60 * later.zoom),
                  "A live read uses a single new adjustment");
        }
    }
    dingosdk::set_drawn_view_change({});
}

// A retained player description with independently fallible reads and setters.
struct Description {
    views::ViewAdjustments<2> changes;
    float fov = 60 * rad;
    shift::Camera camera = camera_at(1.5f), copy = camera;
    enum Failure { none, read_fov, read_main, read_copy, bad_main, bad_copy, write_fov, write_main, write_copy, rollback };
    unsigned main_writes{}, copy_writes{};

    ViewChange build(ViewChange change, Failure fail = none, std::uintptr_t view = player) {
        auto* entry = changes.for_build(view, change);
        if (!entry) return {};
        if (fail != read_fov) entry->apply_zoom(view, fov, change.zoom, [&](float value) {
            if (fail == write_fov) return false;
            fov = value;
            return true;
        });
        auto first = camera, second = copy;
        if (fail == bad_main) first[5] = std::nanf("");
        if (fail == bad_copy) second[5] = std::nanf("");
        unsigned attempts{};
        entry->apply_shift(view, fail == read_main ? nullptr : &first, fail == read_copy ? nullptr : &second, change.shift,
            [&](const auto& value) {
                ++main_writes;
                if (fail == write_main || (fail == rollback && attempts++)) return false;
                camera = value;
                return true;
            },
            [&](const auto& value) {
                ++copy_writes;
                if (fail == write_copy || fail == rollback) return false;
                copy = value;
                return true;
            });
        return entry->drawn();
    }
    void expect(float degrees, float height) const {
        check(near(fov, degrees * rad) && near(camera[29], height) && near(copy[29], height), "Unexpected FOV or camera pair");
    }
};

void selects_the_screen_view_before_adjusting() {
    namespace build = dingosdk::addr::world_views;
    std::array<unsigned char, 2 * build::description_size> bytes{};
    const auto a = reinterpret_cast<std::uintptr_t>(bytes.data());
    const auto b = a + build::description_size;
    std::uintptr_t pointers[]{a + build::description_pointer_offset, b + build::description_pointer_offset};
    views::ViewList list{a, pointers, 2};
    const auto put = [](std::uintptr_t address, auto value) {
        std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(value));
    };
    const auto select = [&](std::uintptr_t unreadable = 0) {
        return views::game_view_in(list, [&](std::uintptr_t address, auto& value) {
            if (address == unreadable) return false;
            std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
            return true;
        });
    };

    // A texture can say screen 0 and even id 0. Only the second view draws to the screen.
    put(a + build::description_target_offset, std::uintptr_t{1});
    put(b + build::description_id_offset, std::uint16_t{1});
    const auto selected = select();
    check(selected.description == b && selected.id == 1 && !selected.why, "The sole screen view can have a nonzero id");
    Description d;
    const ViewChange aim{0.8f, {-0.35f, 0.8f, 0}};
    for (int frame = 0; frame < 60; ++frame) {
        const auto drawn = d.build(aim, Description::none, select().description);
        check(near(drawn.zoom, aim.zoom) && drawn.shift == aim.shift, "Hold zoom and shift on the selected view");
        d.expect(48, 2.3f);
        check(near(d.camera[28], 0.65f) && near(d.copy[28], 0.65f), "Both cameras moved left once");
    }
    put(b + build::description_screen_offset, std::int32_t{1});
    check(!select().description, "Neither a texture nor a different screen can receive the restore");
    d.build({}, Description::none, select().description);
    d.expect(48, 2.3f);
    put(b + build::description_screen_offset, std::int32_t{0});
    d.build({}, Description::none, select().description);
    d.expect(60, 1.5f);
    check(near(d.camera[28], 1) && near(d.copy[28], 1), "The returning screen view restores both cameras");

    put(a + build::description_target_offset, std::uintptr_t{0});
    check(select().description == a, "Prefer the player id before another screen view");
    put(a + build::description_id_offset, std::uint16_t{2});
    check(!select().description, "Two alternate ids are ambiguous");
    put(b + build::description_id_offset, std::uint16_t{0});
    check(select().description == b, "Prefer the player id after another screen view");
    put(a + build::description_id_offset, std::uint16_t{0});
    check(!select().description, "Duplicate player ids are ambiguous");
    put(a + build::description_id_offset, std::uint16_t{1});
    for (auto address : {reinterpret_cast<std::uintptr_t>(&pointers[1]), b + build::description_screen_offset,
                         b + build::description_target_offset, b + build::description_id_offset}) {
        const auto failed = select(address);
        check(!failed.description && failed.why, "A failed read cannot make the first view unique");
    }
    ++pointers[1];
    check(!select().description, "A pointer mismatch invalidates the list");
    for (const auto invalid : {views::ViewList{a, pointers, 0}, views::ViewList{a, pointers, static_cast<std::uint32_t>(build::most_views + 1)},
                               views::ViewList{0, pointers, 1}, views::ViewList{a, nullptr, 1}}) {
        unsigned reads{};
        const auto failed = views::game_view_in(invalid, [&](auto, auto&) { ++reads; return false; });
        check(!failed.description && failed.why && !reads, "Reject invalid lists before touching the entries");
    }
}

void native_input_can_equal_the_last_write() {
    for (const float degrees : {29.f, 30.f, 31.f}) {
        Description d;
        d.build(effect);
        d.expect(30, 2);
        for (int frame = 0; frame < 60; ++frame) {
            auto* pending = d.changes.find(player);
            check(pending != nullptr, "The description still has a pending change");
            d.fov = degrees * rad;
            pending->native_fov();
            d.camera = d.copy = camera_at(2);
            pending->native_camera(&d.camera);
            const auto projected = dingosdk::adjusted_game_view(gameplay(degrees, 2), d.build(effect));
            d.expect(degrees * 0.5f, 2.5f);
            check(near(projected.vertical_fov * rad, d.fov) && projected.world[13] == d.camera[29], "Projection follows the owner");
        }
        d.build({});
        d.expect(degrees, 2);
    }
}

void restores_after_interruptions() {
    using D = Description;
    for (const auto fail : {D::none, D::read_fov, D::read_main, D::read_copy, D::bad_main, D::bad_copy}) {
        for (const bool release : {false, true}) {
            D d;
            d.build(effect);
            const auto during = release ? ViewChange{} : effect;
            d.build(during, fail, fail == D::none ? 0 : player);
            check(!d.changes.for_build(0x2000, {}), "A different description cannot restore the held camera");
            d.build(during);
            if (!release) d.expect(30, 2);
            d.build({});
            d.expect(60, 1.5f);
            check(!d.changes.find(player), "A successful release settles both writes");
        }
    }
    D d;
    d.build(effect);
    check(d.build({}, D::write_fov).zoom == 0.5f, "Failed FOV restore remains drawn");
    d.expect(30, 1.5f);
    d.build({});
    d.expect(60, 1.5f);
    check(d.build(effect, D::write_fov).zoom == 1, "An unsuccessful initial zoom never owns the FOV");
}

void shift_is_a_pair() {
    using D = Description;
    for (const auto fail : {D::bad_main, D::bad_copy, D::write_main, D::write_copy, D::rollback}) {
        for (const bool release : {false, true}) {
            D d;
            if (release) d.build(effect);
            d.main_writes = d.copy_writes = 0;
            const auto request = release ? ViewChange{} : effect;
            const auto actual = d.build(request, fail);
            if (fail == D::bad_main || fail == D::bad_copy) check(!d.main_writes && !d.copy_writes, "Validate both before writing");
            if (fail == D::write_main) check(!d.copy_writes, "Stop if the first write fails");
            check(d.copy[29] == (release ? 2.f : 1.5f), "Failed pair preserves the copy");
            check(d.camera[29] == (fail == D::rollback ? (release ? 1.5f : 2.f) : d.copy[29]), "Restore main where possible");
            check(actual.shift[1] == d.camera[29] - 1.5f, "Report the actual main shift even after a failed rollback");
            d.build(request);
            if (!release) d.expect(30, 2);
            d.build({});
            d.expect(60, 1.5f);
        }
    }
}

void requests_expire_independently() {
    std::uint64_t now{};
    const auto clock = [&] { return now; };
    views::ViewRequests requests;
    for (const unsigned delay : {0u, 299u, 300u, 301u, 500u, 1000u}) {
        now = 10;
        views::Requests zooms{{"one", {{0.5f, {}}, now}}}, shifts{{"one", {{1, effect.shift}, now}}};
        requests.publish(zooms, shifts, true, clock, [&] { now += delay; return true; });
        check(zooms.empty() == (delay >= 300) && shifts.empty() == zooms.empty(), "Hook installation counts towards expiry");
        Description d;
        d.build(requests.current(clock));
        if (delay < 300) d.expect(30, 2);
        else d.expect(60, 1.5f);
        now += 1000;
        d.build(requests.current(clock));
        d.expect(60, 1.5f);
    }
    now = 250;
    views::Requests zooms{{"one", {{0.5f, {}}, 0}}, {"two", {{1.5f, {}}, 150}}};
    views::Requests shifts{{"one", {{1, {0, 1, 0}}, 50}}, {"two", {{1, {0, 1.5f, 0}}, 200}}};
    requests.publish(zooms, shifts, true, clock, [] { return true; });
    check(requests.current(clock) == ViewChange{0.75f, {0, 2, 0}}, "Combine and clamp at the draw");
    now = 300;
    check(requests.current(clock) == ViewChange{1.5f, {0, 2, 0}}, "The first zoom expires before its shift");
    now = 350;
    check(requests.current(clock) == ViewChange{1.5f, {0, 1.5f, 0}}, "Only the second plugin remains");
    now = 450;
    check(requests.current(clock) == ViewChange{1, {0, 1.5f, 0}}, "The last shift outlives the last zoom");
    now = 500;
    check(requests.current(clock) == ViewChange{}, "The renderer stops even without a client tick");
}
// The view hook publishes the default every frame. That must not take the lock the overlay and client
// tick share, but the frame that ends a change must still clear it.
void the_default_change_skips_the_lock() {
    using namespace std::chrono_literals;
    const auto publish_while_locked = [](dingosdk::ViewChange change) {
        std::unique_lock lock(dingosdk::game_view_detail::mutex);
        auto done = std::async(std::launch::async, [change] { dingosdk::set_drawn_view_change(change); });
        const bool skipped = done.wait_for(200ms) == std::future_status::ready;
        lock.unlock();
        done.wait();
        return skipped;
    };
    dingosdk::set_drawn_view_change({});
    check(publish_while_locked({}), "Nothing changed: the lock is not taken");
    check(!publish_while_locked({0.5f, {}}), "A change takes the lock");
    check(dingosdk::drawn_view_change() == dingosdk::ViewChange{0.5f, {}}, "And is published");
    check(!publish_while_locked({}), "The frame that ends it takes the lock");
    check(dingosdk::drawn_view_change() == dingosdk::ViewChange{}, "And clears it");
    check(publish_while_locked({}), "Then the lock is skipped again");
}
} // namespace

int main() {
    try {
        zooms_the_games_own_every_frame();
        never_zooms_its_own_zoom();
        gives_the_games_own_back();
        starts_again_on_another_view();
        projection_matches_clamped_zoom();
        shifts_the_games_own_every_frame();
        never_shifts_its_own_shift();
        the_drawn_camera_takes_the_shift();
        shifts_with_no_number_in_the_fourths();
        the_drawn_zoom_is_what_was_put_on();
        spectate_and_cached_camera();
        selects_the_screen_view_before_adjusting();
        native_input_can_equal_the_last_write();
        restores_after_interruptions();
        shift_is_a_pair();
        requests_expire_independently();
        the_default_change_skips_the_lock();
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
    std::cout << "game view change tests passed\n";
    return 0;
}
