#include "load_wait_limit.h"
#include "load_wait_policy.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/load_waits.h"
#include "Extension/Profile/local_profile_runtime.h"
#include <Windows.h>
#include <algorithm>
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
StallClock stall;
StallClock shares; // the shares alone, whatever the providers answer; kept from one wait of a black screen to the next
std::array<Address, holders.size()> pending{}; // each holder's wait while it is not over
bool lowered{};                                // this black screen's waits took less than they asked for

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

// Whether one of the holders' waits is not over yet.
bool any_wait(Address manager) noexcept {
    const Lock lock(manager);
    for (const auto& holder : holders) {
        const auto wait = wait_of(holder);
        if (wait && listed(manager, wait) && !at<std::uint8_t>(wait + lw::wait_over)) return true;
    }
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

// Whether the map's sections are in, the meshes and textures are at low or as good as that, and loading
// stands still. A part whose share is not known may still be getting somewhere, so nothing stands still
// while one is behind.
bool stands_still(Address manager, float seconds) {
    bool known = answer(manager, lw::part_sections) >= high;
    if (known)
        each_behind(manager, [&](std::string_view name, std::uint32_t quality) {
            known = known && ((name == lw::mesh_provider && meshes_there(quality, meshes_loaded())) ||
                              (name == lw::texture_provider && textures_there(quality, textures_loaded())));
        });
    if (known) return stall.step(meshes_loaded(), textures_loaded(), seconds);
    stall.reset();
    return false;
}

// Whether the map's sections are in and nothing but textures is short of low, or meshes that are all loaded.
bool only_textures_behind(Address manager) {
    bool only = answer(manager, lw::part_sections) >= high;
    if (only)
        each_behind(manager, [&](std::string_view name, std::uint32_t quality) {
            only = only && (quality >= low || name == lw::texture_provider ||
                            (name == lw::mesh_provider && meshes_there(quality, meshes_loaded())));
        });
    return only;
}

// Whether the map's sections are in and nothing but meshes and textures is short of low, whatever share of those is
// loaded (load_wait_policy.h, stuck).
bool only_streaming_behind(Address manager) {
    bool only = answer(manager, lw::part_sections) >= high;
    if (only)
        each_behind(manager, [&](std::string_view name, std::uint32_t quality) {
            only = only && (quality >= low || name == lw::mesh_provider || name == lw::texture_provider);
        });
    return only;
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
std::string behind(Address manager) {
    std::string text;
    each_behind(manager, [&](std::string_view name, std::uint32_t quality) {
        std::string share;
        if (name == lw::mesh_provider) share = share_text(meshes_loaded());
        if (name == lw::texture_provider) share = share_text(textures_loaded());
        constexpr std::string_view suffix = "LoadStateProvider";
        if (name.ends_with(suffix)) name.remove_suffix(suffix.size());
        text += std::format("{}{} ({}{})", text.empty() ? "" : ", ", name, quality_name(quality), share);
    });
    return text;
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

__declspec(noinline) void note(Address manager, float seconds, bool timed_out) noexcept {
    try {
        // Nothing behind any more: it was all there just as the wait was let go.
        const auto parts = behind(manager);
        if (parts.empty()) return;
        logging::log(logging::Level::info, logging::Channel::level,
                     "Loading wait: the screen was held for {:.1f} s, then {}; short of high: {}; ground at the spot: {}.",
                     seconds, timed_out ? "the game's own limit ended it" : "the world was taken as it was", parts,
                     ground.ground() == Ground::there     ? "there"
                     : ground.ground() == Ground::missing ? "not there"
                                                          : "not known");
    } catch (...) {}
}

// The waits with a longer limit, a map's load: they keep it, but for textures alone (long_quality_taken) and for
// loading that gets no further (stuck). Returns the seconds such a wait has held the screen, 0 while none does.
float update_longer(Address manager, float seconds) {
    static WaitClock held;
    static StallClock shares_held;
    static bool taken{};
    bool waiting{}, ended{};
    {
        const Lock lock(manager);
        for (const auto& holder : holders) {
            const auto wait = wait_of(holder);
            if (!wait || !listed(manager, wait) || shortened(at<float>(wait + lw::wait_limit))) continue;
            (at<std::uint8_t>(wait + lw::wait_over) ? ended : waiting) = true;
        }
    }
    const auto total = held.step(waiting, seconds);
    if (ended && taken) note(manager, total, false);
    if (!waiting) {
        // (A wait can also be dropped before it is over: that is forgotten with its black screen, as in update.)
        taken = taken && !ended && total > 0.0f;
        shares_held.reset();
        return 0.0f;
    }
    const auto meshes = meshes_loaded();
    shares_held.step(meshes, textures_loaded(), seconds);
    const auto stopped = stuck(shares_held.still(), long_stuck_for, meshes, only_streaming_behind(manager), Ground::unknown);
    if (total < long_textures_can_wait && !stopped) return total;
    const auto only_textures = only_textures_behind(manager);
    const Lock lock(manager);
    for (const auto& holder : holders) {
        const auto wait = wait_of(holder);
        if (!wait || !listed(manager, wait) || shortened(at<float>(wait + lw::wait_limit))) continue;
        auto& quality = at<std::uint32_t>(wait + lw::wait_quality);
        const auto now = stopped ? none : long_quality_taken(quality, total, only_textures);
        taken = taken || now < quality;
        quality = now;
    }
    return total;
}

void update(Address manager, float seconds) {
    original(manager, seconds);
    if (!manager) return;
    flow.store(manager, std::memory_order_release);
    const auto longer = update_longer(manager, seconds);
    bool waiting{}, ended{}, timed_out{};
    std::uint32_t begun{}; // a bit for each holder whose wait is new
    {
        const Lock lock(manager);
        for (std::size_t i = 0; i < holders.size(); ++i) {
            const auto wait = wait_of(holders[i]);
            const bool there = wait && listed(manager, wait) && shortened(at<float>(wait + lw::wait_limit));
            const bool over = there && at<std::uint8_t>(wait + lw::wait_over);
            if (over && pending[i] == wait) {
                ended = true;
                timed_out = timed_out || at<std::uint8_t>(wait + lw::wait_timed_out);
            }
            const auto now = there && !over ? wait : 0;
            if (now && now != pending[i]) begun |= 1u << i;
            pending[i] = now;
            waiting = waiting || now;
        }
    }
    const auto total = waited.step(waiting, seconds);
    const auto held = (std::max)(waiting ? total : 0.0f, longer);
    if (held > 0.0f) cover_meshes.store(meshes_loaded(), std::memory_order_relaxed);
    cover_seconds.store(held, std::memory_order_relaxed);
    cover_at.store(GetTickCount64(), std::memory_order_release);
    std::optional<Destination::Point> going;
    {
        const std::lock_guard lock(destination_mutex);
        going = destination.step(begun, waiting, total <= 0.0f, GetTickCount64());
    }
    if (ended && (lowered || timed_out)) note(manager, total, timed_out);
    if (waiting || !going) look_for_ground(going);
    if (ended || total <= 0.0f) lowered = false;
    if (begun || !waiting) stall.reset();
    if (total <= 0.0f) shares.reset();
    if (waiting) {
        const auto there = stands_still(manager, seconds);
        const auto meshes = meshes_loaded();
        const auto still = shares.step(meshes, textures_loaded(), seconds);
        const auto stopped = stuck(shares.still(), stuck_for, meshes, only_streaming_behind(manager), ground.ground());
        const auto stalled = there || stopped;
        const auto grounded = ground.ground() == Ground::there;
        const auto only_textures = total >= textures_can_wait && only_textures_behind(manager);
        // The providers take locks of their own, so they are asked without this one.
        const Lock lock(manager);
        for (const auto wait : pending) {
            if (!wait || !listed(manager, wait)) continue;
            // The next update ends the wait if the world is that far.
            auto& quality = at<std::uint32_t>(wait + lw::wait_quality);
            const auto taken = quality_taken(quality, total, stalled, only_textures, grounded, still);
            lowered = lowered || taken < quality;
            quality = taken;
        }
    }
    held_at.store(any_wait(manager) ? GetTickCount64() : 0, std::memory_order_relaxed);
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
    std::string text;
    {
        const Lock lock(manager);
        for (std::size_t i = 0; i < holders.size(); ++i) {
            const auto wait = wait_of(holders[i]);
            if (!wait || !listed(manager, wait)) continue;
            text += std::format("{}{} waits for {} for up to {:.0f} s{}", text.empty() ? "" : ", ", i ? "the picture" : "the teleport",
                                quality_name(at<std::uint32_t>(wait + lw::wait_quality)), at<float>(wait + lw::wait_limit),
                                at<std::uint8_t>(wait + lw::wait_over) ? " (over)" : "");
        }
        if (text.empty()) text = "neither the teleport nor the picture waits";
        text += std::format("; {} wait(s) in all; the map's sections: {}", (at<Address>(manager + lw::waits_end) - at<Address>(manager + lw::waits_begin)) / sizeof(Address),
                            quality_name(answer(manager, lw::part_sections)));
    }
    const auto parts = behind(manager);
    return text + "; short of high: " + (parts.empty() ? std::string("nothing") : parts) + "; mesh streaming: " + mesh_state();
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
    return true;
}
} // namespace dingosdk::load_wait_limit
