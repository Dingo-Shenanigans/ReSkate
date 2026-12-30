#include "load_wait_limit.h"
#include "load_wait_policy.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/load_waits.h"
#include "Extension/Profile/local_profile_runtime.h"
#include <Windows.h>
#include <array>
#include <atomic>
#include <cmath>
#include <format>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace dingosdk::load_wait_limit {
namespace {
namespace lw = addr::load_waits;
using Address = std::uintptr_t;
using Update = void (*)(Address, float);
static_assert(none == lw::quality_none && low == lw::quality_low && high == lw::quality_high);

Update original{};
std::atomic<bool> installed{};
Address image{};

// One of the two managers whose waits hold the screen: where its pointer is, and its wait in it.
struct Holder {
    std::uint32_t manager, wait;
};
constexpr std::array holders{Holder{lw::teleport_manager, lw::teleport_wait},
                             Holder{lw::transition_manager, lw::transition_wait}};

// The client thread's alone: the update runs nowhere else.
WaitClock waited;
StallClock shares;
std::array<Address, holders.size()> pending{};
Fallback requested{};
std::uint64_t next_provider_check{}, next_low_check{};
constexpr std::uint64_t check_every = 1000; // ms

std::atomic<Address> flow{}; // the manager, once its update ran; holding() asks it too

// For covered(): the seconds the screen has been held, 0 while it is not, the share of the meshes loaded, and when the
// update said so. The update runs every frame, so one that has said nothing for longer than `cover_fresh` holds no screen
// any more (the level went); a frame that takes long in the middle of a load is no reason to take the screen down.
std::atomic<float> cover_seconds{}, cover_meshes{};
std::atomic<std::uint64_t> cover_at{};
constexpr std::uint64_t cover_fresh = 3000; // ms

std::mutex destination_mutex;
Destination destination; // under destination_mutex
GroundWatch ground;

// For holds_picture(): when the update last found a wait that is not over, 0 when it found none. It runs every frame, so
// what it said longer ago than `held_fresh` is of a level that went.
std::atomic<std::uint64_t> held_at{};
constexpr std::uint64_t held_fresh = 3000; // ms

template <class T> T& at(Address address) noexcept { return *reinterpret_cast<T*>(address); }

class Lock {
public:
    explicit Lock(Address manager) noexcept : section_(&at<CRITICAL_SECTION>(manager + lw::manager_lock)) {
        EnterCriticalSection(section_);
    }
    ~Lock() { LeaveCriticalSection(section_); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;

private:
    CRITICAL_SECTION* section_;
};

// The wait a holder keeps, 0 when it has none.
Address wait_of(const Holder& holder) noexcept {
    const auto manager = at<Address>(image + holder.manager);
    return manager ? at<Address>(manager + holder.wait) : 0;
}

// With the lock held: a wait in the list is not being freed, its destructor takes it out first.
bool listed(Address manager, Address wait) noexcept {
    const auto end = at<Address>(manager + lw::waits_end);
    for (auto entry = at<Address>(manager + lw::waits_begin); entry != end; entry += sizeof(Address))
        if (at<Address>(entry) == wait) return true;
    return false;
}

// How far a part of the world is, as the update just found it.
std::uint32_t answer(Address manager, std::uint32_t part) noexcept {
    const auto end = at<Address>(manager + lw::answers_end);
    for (auto entry = at<Address>(manager + lw::answers_begin); entry != end; entry += 8)
        if (at<std::uint32_t>(entry) == part) return at<std::uint32_t>(entry + 4);
    return none;
}

// The shares of the meshes and textures loaded, 0 to 1, from where their providers read them; no number
// when they are not known, which is neither all of them nor a stand still.
constexpr float not_known = std::numeric_limits<float>::quiet_NaN();
float meshes_loaded() noexcept {
    const auto streaming = at<Address>(image + lw::mesh_streaming);
    if (!streaming) return not_known;
    const auto copy = at<std::uint32_t>(streaming + lw::mesh_counter) & 1;
    return at<float>(streaming + lw::mesh_copies + copy * lw::mesh_copy_size + lw::mesh_share);
}
float textures_loaded() noexcept {
    const auto streaming = at<Address>(image + lw::texture_streaming);
    if (!streaming) return not_known;
    const auto copy = streaming + lw::texture_copies +
                      (at<std::uint32_t>(streaming + lw::texture_counter) & 1) * lw::texture_copy_size;
    return texture_share(at<std::uint32_t>(copy + lw::textures_wanted), at<std::uint32_t>(copy + lw::textures_loaded),
                         at<std::uint32_t>(copy + lw::textures_waiting));
}

// Calls `part(name, quality)` for each of the game's providers short of high, asked as its own
// update asks them.
template <class Part> void each_behind(Address manager, Part&& part) {
    const auto end = at<Address>(manager + lw::providers_end);
    for (auto entry = at<Address>(manager + lw::providers_begin); entry != end; entry += sizeof(Address)) {
        const auto provider = at<Address>(entry);
        const auto table = at<Address>(provider);
        const auto quality = at<std::uint32_t (*)(Address)>(table + lw::provider_quality)(provider);
        if (quality < high) part(std::string_view(at<const char* (*)(Address)>(table + lw::provider_name)(provider)), quality);
    }
}

// Whether there is ground at the spot this black screen goes to. No lock of the manager's is held: the
// ray takes ReSkate's own.
void look_for_ground(const std::optional<Destination::Point>& spot) noexcept {
    if (!ground.due(spot, GetTickCount64())) return;
    bool there{};
    try {
        const auto& [x, y, z] = *spot;
        there = local_ground_height(x, z, y + ground_above, y - ground_below).has_value();
    } catch (...) {}
    ground.found(there);
}

std::string_view quality_name(std::uint32_t quality) noexcept {
    constexpr std::array<std::string_view, 4> names{"none", "low", "medium", "high"};
    return quality < names.size() ? names[quality] : "unknown";
}

std::string share_text(float share) {
    return std::isnan(share) ? std::string(", share not known") : std::format(", {:.0f}% loaded", 100.0f * share);
}

// The parts short of high, with the share loaded where it is known.
struct Providers {
    std::string behind;
    bool only_streaming{}; // nothing but models and textures is short of low
    bool at_low{};         // nothing but those is short of high, and they are there at low (load_wait_policy.h)
};
Providers providers(Address manager) {
    Providers result;
    if (at<Address>(manager + lw::providers_begin) == at<Address>(manager + lw::providers_end))
        return {"no providers", false, false};
    result.only_streaming = result.at_low = true;
    each_behind(manager, [&](std::string_view name, std::uint32_t quality) {
        std::string share;
        if (name == lw::mesh_provider) {
            const auto loaded = meshes_loaded();
            share = share_text(loaded);
            result.at_low = result.at_low && meshes_there(quality, loaded);
        } else if (name == lw::texture_provider) {
            const auto loaded = textures_loaded();
            share = share_text(loaded);
            result.at_low = result.at_low && textures_there(quality, loaded);
        } else {
            result.at_low = false;
            if (quality < low) result.only_streaming = false;
        }
        constexpr std::string_view suffix = "LoadStateProvider";
        if (name.ends_with(suffix)) name.remove_suffix(suffix.size());
        result.behind += std::format("{}{} ({}{})", result.behind.empty() ? "" : ", ", name, quality_name(quality), share);
    });
    return result;
}

// What the streaming of the meshes says of itself. Its count goes up with every update of it: a count that stands still
// between two lines of the log is a streaming that does not run, one that moves waits for something that does not come.
std::string mesh_state() {
    const auto streaming = at<Address>(image + lw::mesh_streaming);
    if (!streaming) return "not there";
    const auto count = at<std::uint32_t>(streaming + lw::mesh_counter);
    const auto copy = streaming + lw::mesh_copies + (count & 1) * lw::mesh_copy_size;
    const auto done = [&](std::uint32_t byte) { return at<std::uint8_t>(copy + byte) ? "done" : "not done"; };
    return std::format("{}, forced loads {}, all {}, update {}", at<std::uint8_t>(copy + lw::mesh_enabled) ? "on" : "off",
                       done(lw::mesh_forced_done), done(lw::mesh_all_done), count);
}

std::string_view reason(Fallback why) noexcept {
    switch (why) {
        case Fallback::loaded_at_low: return "map there at low quality, loading stopped";
        case Fallback::grounded_teleport: return "stalled teleport with ground";
        case Fallback::screen_limit: return "30 s screen limit";
        default: return "none";
    }
}

std::string percent(float share) {
    return std::isfinite(share) ? std::format("{:.1f}%", 100.0f * share) : "unknown";
}

// Only while a wait actually holds the picture. The map's menu timer is no longer
// watching by the time the player returns to a marker or teleports elsewhere.
void progress(float total, Fallback why, float meshes, float textures, std::string_view details) {
    const auto at_spot = ground.ground() == Ground::there ? "yes" : ground.ground() == Ground::missing ? "no" : "unknown";
    logging::log(logging::Level::info, logging::Channel::level,
                 "Loading wait: {:.1f} s, models {}, textures {}, steady {:.1f} s, ground {}, fallback {}. Wait state: {}.",
                 total, percent(meshes), percent(textures), shares.still(), at_spot, reason(why), details);
}

// Capture the original requirements under the lock. Provider calls, the
// ground ray, formatting and logging must all happen after it is released.
struct ScreenWaits {
    struct Wait {
        Address address{};
        std::uint32_t quality{};
        float limit{};
        bool over{}, timed_out{};
        Address active() const noexcept { return over ? 0 : address; }
    };
    std::array<Wait, holders.size()> waits{};
    std::uint32_t sections{};
    std::size_t count{};
};

ScreenWaits observe(Address manager) noexcept {
    ScreenWaits screen;
    const Lock lock(manager);
    screen.count = (at<Address>(manager + lw::waits_end) - at<Address>(manager + lw::waits_begin)) / sizeof(Address);
    if (!screen.count) return screen;
    for (std::size_t i = 0; i < holders.size(); ++i) {
        const auto wait = wait_of(holders[i]);
        if (!wait || !listed(manager, wait)) continue;
        screen.waits[i] = {wait, at<std::uint32_t>(wait + lw::wait_quality), at<float>(wait + lw::wait_limit),
                           at<std::uint8_t>(wait + lw::wait_over) != 0, at<std::uint8_t>(wait + lw::wait_timed_out) != 0};
    }
    screen.sections = answer(manager, lw::part_sections);
    return screen;
}

std::string describe(const ScreenWaits& screen, const Providers& parts) {
    std::string text;
    for (std::size_t i = 0; i < screen.waits.size(); ++i) {
        const auto& wait = screen.waits[i];
        if (!wait.address) continue;
        text += std::format("{}{} waits for {}{}{}", text.empty() ? "" : ", ", i ? "the picture" : "the teleport",
                            quality_name(wait.quality),
                            wait.limit > 0.f ? std::format(" for up to {:.0f} s", wait.limit) : " without a native limit",
                            wait.over ? " (over)" : "");
    }
    if (text.empty()) text = "neither the teleport nor the picture waits";
    const std::string_view shortfall = parts.behind.empty() ? (parts.only_streaming ? "nothing" : "unknown")
                                                          : std::string_view(parts.behind);
    return std::format("{}; {} wait(s) in all; the map's sections: {}; short of high: {}; mesh streaming: {}",
                       text, screen.count, quality_name(screen.sections), shortfall, mesh_state());
}

// Recheck both holders before changing either. A provider or ground check
// can run other code, and a wait that left the list may already be freed.
bool release_screen(Address manager, const ScreenWaits& screen) noexcept {
    const Lock lock(manager);
    for (std::size_t i = 0; i < holders.size(); ++i) {
        const auto wait = wait_of(holders[i]);
        const auto current = wait && listed(manager, wait) && !at<std::uint8_t>(wait + lw::wait_over) ? wait : 0;
        if (current != screen.waits[i].active()) return false;
        if (current && (at<std::uint32_t>(current + lw::wait_quality) != screen.waits[i].quality ||
                        at<float>(current + lw::wait_limit) != screen.waits[i].limit)) return false;
    }
    if (answer(manager, lw::part_sections) != screen.sections) return false;
    // The game completes the wait on its next update.
    for (const auto& wait : screen.waits)
        if (wait.active() && wait.quality != none) at<std::uint32_t>(wait.address + lw::wait_quality) = none;
    return true;
}

void update(Address manager, float seconds) {
    original(manager, seconds);
    if (!manager) return;
    if (flow.load(std::memory_order_relaxed) != manager) {
        flow.store(manager, std::memory_order_release);
        pending = {};
        waited = {};
        requested = Fallback::none_needed;
    }

    const auto screen = observe(manager);
    std::uint32_t active{}, begun{};
    bool was_waiting{}, timed_out{}, asks_for_quality{}, may_shorten{true};
    for (std::size_t i = 0; i < screen.waits.size(); ++i) {
        const auto& wait = screen.waits[i];
        if (pending[i]) was_waiting = true;
        if (pending[i] && wait.address == pending[i] && wait.over && wait.timed_out) timed_out = true;
        if (wait.active()) {
            active |= 1u << i;
            if (wait.address != pending[i]) begun |= 1u << i;
            if (wait.quality != none) asks_for_quality = true;
            if (!shortened(wait.limit)) may_shorten = false;
        }
        pending[i] = wait.active();
    }
    const bool waiting = active != 0;
    const auto now = GetTickCount64();
    std::optional<Destination::Point> spot;
    if (begun) {
        const std::lock_guard lock(destination_mutex);
        spot = destination.take(begun, GetTickCount64());
    }
    const auto previous = waited.elapsed(now);
    const auto sample_time = waited.since_sample(now);
    const bool fresh = waited.step(active, begun, now, spot);
    if (was_waiting && (!waiting || fresh)) {
        if (previous >= cover_after || timed_out || requested != Fallback::none_needed)
            logging::log(logging::Level::info, logging::Channel::level,
                         "Loading wait: ended after {:.1f} s, fallback {}, native timeout {}.",
                         previous, reason(requested), timed_out ? "yes" : "no");
        requested = Fallback::none_needed;
    }
    const auto total = waited.elapsed(now);
    const auto meshes = waiting ? meshes_loaded() : not_known;
    held_at.store(waiting ? now : 0, std::memory_order_relaxed);
    cover_meshes.store(meshes, std::memory_order_relaxed);
    cover_seconds.store(waiting ? total : 0.0f, std::memory_order_relaxed);
    cover_at.store(now, std::memory_order_release);
    if (!waiting) return;

    // The two stages share a deadline, but a pause in one says nothing about
    // progress in the next. Check the destination again after the move.
    if (fresh || begun) {
        shares.reset();
        ground = {};
        next_provider_check = next_low_check = 0;
    }
    const auto textures = textures_loaded();
    const bool still = shares.step(meshes, textures, sample_time);
    if (total >= teleport_after) look_for_ground(waited.spot());
    const bool report = waited.report_due();
    const bool check_map = asks_for_quality && total >= screen_limit && !waited.spot() &&
                           map_loaded(screen.sections, meshes) && now >= next_provider_check;
    auto action = fallback(total, ground.ground(), still, check_map);
    const bool check_low = asks_for_quality && may_shorten && still && action == Fallback::none_needed &&
                           screen.sections == high && now >= next_low_check;
    if (!report && !check_low && (!asks_for_quality || action == Fallback::none_needed)) return;

    // Read each provider once per report, or once a second after the deadline
    // if something besides streaming is still holding up the map, or while
    // loading stands still and the map may be there at low.
    Providers parts;
    try { parts = providers(manager); } catch (...) {}
    if (check_map) {
        next_provider_check = now + check_every;
        if (!parts.only_streaming) action = Fallback::none_needed;
    }
    if (check_low) {
        next_low_check = now + check_every;
        action = fallback(total, ground.ground(), still, false, parts.at_low);
    }
    const bool release = asks_for_quality && action != Fallback::none_needed && release_screen(manager, screen);
    const bool changed = release && requested != action;
    if (release) requested = action;
    if (report || changed) {
        try {
            progress(total, requested, meshes, textures, describe(screen, parts));
        } catch (...) {}
    }
}

template <class Bytes> bool same(Address base, Address rva, const Bytes& expected) noexcept {
    Bytes found{};
    return memory::peek(base + rva, found) && found == expected;
}
} // namespace

bool holds_picture() noexcept {
    const auto said = held_at.load(std::memory_order_relaxed);
    return said && GetTickCount64() - said <= held_fresh;
}

std::string holding() {
    const auto manager = flow.load(std::memory_order_acquire);
    if (!manager) return "not known";
    return describe(observe(manager), providers(manager));
}

std::optional<Cover> covered() noexcept {
    const auto said = cover_at.load(std::memory_order_acquire);
    if (!said || GetTickCount64() - said > cover_fresh || !wants_cover(cover_seconds.load(std::memory_order_relaxed))) return std::nullopt;
    return Cover{cover_meshes.load(std::memory_order_relaxed)};
}

void going_to(const std::array<float, 3>& spot) noexcept {
    try {
        const std::lock_guard lock(destination_mutex);
        destination.say(spot, GetTickCount64());
    } catch (...) {}
}

bool install(std::uintptr_t base) noexcept {
    if (installed.exchange(true)) return original != nullptr;
    if (!base) return false;
    if (!same(base, lw::update.rva, lw::update.bytes) || !same(base, lw::managers_use, lw::managers_use_bytes) ||
        !same(base, lw::transition_wait_use, lw::transition_wait_use_bytes) ||
        !same(base, lw::teleport_wait_use, lw::teleport_wait_use_bytes) ||
        !same(base, lw::mesh_share_use, lw::mesh_share_use_bytes) ||
        !same(base, lw::texture_share_use, lw::texture_share_use_bytes) ||
        !same(base, lw::texture_counts_use, lw::texture_counts_use_bytes)) {
        logging::log(logging::Level::warning, logging::Channel::level,
                     "Loading wait: this build's code differs; the game's own limits stay.");
        return false;
    }
    image = base;
    const auto target = reinterpret_cast<void*>(base + lw::update.rva);
    if (hook_prepare(target, reinterpret_cast<void*>(&update), reinterpret_cast<void**>(&original)) != HookOk ||
        hook_enable(target) != HookOk) {
        original = nullptr;
        logging::log(logging::Level::warning, logging::Channel::level,
                     "Loading wait: the game's function could not be hooked; its own limits stay.");
        return false;
    }
    logging::log(logging::Level::info, logging::Channel::level,
                 "Loading wait: a map there at low quality ends it after {:.0f} s steady. "
                 "Stalled teleport fallback after {:.0f} s with ground and {:.0f} s steady. General fallback after {:.0f} s "
                 "with ground or map ready.", StallClock::still_for, teleport_after, StallClock::still_for, screen_limit);
    return true;
}
} // namespace dingosdk::load_wait_limit
