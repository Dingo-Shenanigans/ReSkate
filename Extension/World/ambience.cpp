#include "ambience.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/mix_groups.h"
#include <Windows.h>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <utility>

namespace dingosdk::ambience {
namespace {
namespace build = addr::mix_groups;
using Update = void (*)(std::uintptr_t system, float elapsed);

constexpr std::uint32_t most_groups = 1024; // (the game's data has 87)
constexpr int deepest = 16;                 // groups above a group
constexpr std::uint64_t look_again_ms = 3000; // a mixer without the group is looked through again, or once it has other groups
constexpr int settle = 4; // updates the groups stay marked once a fade is over: one listed before its parent is an update behind it

struct Limits {
    std::uint8_t on{};
    float least{}, most{};
};
// What the mixer's update alone uses (the game's audio lock is held).
struct Mixer {
    std::uintptr_t system{}, group{}, asset{};
    Limits own{}; // the group's as the game had them
    float level{};
    int marks_left{};
    std::uint64_t at{};
    std::uint32_t looked_count{}; // the groups there were when it was looked for and not found (0: not looked for yet), and when
    std::uint64_t looked_at{};
};
struct State {
    std::mutex mutex; // over the next three
    bool asked{}, started{};
    const char* refused{}; // why the mixer could not be hooked
    std::atomic<Update> original{};
    std::atomic<bool> quiet{}, busy{}; // busy: there is something for the update to do
    std::atomic<bool> missing{};       // the update looked for the group and did not find it (set_quiet says so)
    bool unknown_said{};               // (the update's: the mixer's list was not one it knows)
    Mixer mixer;
};
State& state() {
    static auto* s = new State;
    return *s;
}

bool write(std::uintptr_t at, const void* from, std::size_t size) noexcept {
    __try {
        std::memcpy(reinterpret_cast<void*>(at), from, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool read_limits(std::uintptr_t group, Limits& out) noexcept {
    return memory::peek(group + build::gain_limited, out.on) && memory::peek(group + build::gain_least, out.least) &&
           memory::peek(group + build::gain_most, out.most);
}
bool write_limits(std::uintptr_t group, const Limits& limits) noexcept {
    return write(group + build::gain_least, &limits.least, sizeof(limits.least)) && write(group + build::gain_most, &limits.most, sizeof(limits.most)) &&
           write(group + build::gain_limited, &limits.on, sizeof(limits.on));
}

struct Groups {
    std::uintptr_t list{};
    std::uint32_t count{};
};
bool groups_of(std::uintptr_t system, Groups& out) noexcept {
    std::uint32_t size{};
    return memory::peek(system + build::system_groups, out.list) && out.list && memory::peek(system + build::system_group_count, out.count) &&
           out.count && out.count <= most_groups && memory::peek(system + build::system_group_size, size) && size == build::group_size;
}
std::uintptr_t group_at(const Groups& groups, std::uint32_t index) noexcept {
    std::uintptr_t group{};
    return memory::peek(groups.list + index * sizeof(group), group) ? group : 0;
}
// The ambience's group, its gain one that offsets are added to.
std::uintptr_t find(const Groups& groups, std::uintptr_t& asset) noexcept {
    for (std::uint32_t i = 0; i < groups.count; ++i) {
        const auto group = group_at(groups, i);
        std::uintptr_t name{};
        std::array<char, 9> text{};
        static_assert(sizeof("AMBIANCE") == text.size());
        if (!group || !memory::peek(group + build::group_asset, asset) || !asset || !memory::peek(asset + build::asset_name, name) || !name ||
            !memory::peek(name, text) || std::memcmp(text.data(), build::ambience, text.size()) != 0)
            continue;
        std::uint32_t joined{};
        return memory::peek(group + build::gain_joined, joined) && joined == build::joined_added ? group : 0;
    }
    return 0;
}
bool listed(const Groups& groups, std::uintptr_t group) noexcept {
    for (std::uint32_t i = 0; i < groups.count; ++i)
        if (group_at(groups, i) == group) return true;
    return false;
}
// The group and all under it worked out anew in the update about to run. (Each clears its own mark in its turn, so those
// under it are not reached by its mark alone.)
void mark(const Groups& groups, std::uintptr_t top) noexcept {
    for (std::uint32_t i = 0; i < groups.count; ++i) {
        const auto group = group_at(groups, i);
        auto above = group;
        for (int up = 0; above && above != top && up < deepest; ++up)
            if (!memory::peek(above + build::group_parent, above)) above = 0;
        std::uint8_t marks{};
        if (above != top || !memory::peek(group + build::group_marks, marks)) continue;
        marks |= build::mark_changed;
        (void)write(group + build::group_marks, &marks, sizeof(marks));
    }
}

// Nothing for the update to do until it is asked for again (asked for in between: not missed).
void rest(State& s) noexcept {
    (void)s.busy.exchange(false, std::memory_order_acq_rel);
    if (s.quiet.load(std::memory_order_acquire)) s.busy.store(true, std::memory_order_release);
}

void before_update(State& s, std::uintptr_t system) noexcept {
    auto& m = s.mixer;
    const auto now = GetTickCount64();
    const bool quiet = s.quiet.load(std::memory_order_acquire);
    Groups groups;
    if (!groups_of(system, groups)) {
        // (Nothing is turned down then, and who asks is told so, until a look finds the group after all.)
        if (!quiet && !m.group) rest(s);
        if (!quiet || m.group) return;
        s.missing.store(true, std::memory_order_release);
        if (!std::exchange(s.unknown_said, true))
            logging::printf(logging::Level::warning, logging::Channel::world,
                            "Ambience: the game's mixer has no list of groups that was recognised; its background sounds stay for now.");
        return;
    }
    // The mixer system, or the group in it, is another than before (the game made it anew, with its own limits): from the
    // start. (One no longer in the mixer's list is not the game's any more, whatever its memory still reads.)
    std::uintptr_t asset{};
    if (system != m.system || (m.group && (!listed(groups, m.group) || !memory::peek(m.group + build::group_asset, asset) || asset != m.asset)))
        m = {.system = system, .level = quiet ? m.level : 0.0f}; // (quiet already: not faded again from the top)
    if (!m.group) {
        if (quiet && (groups.count != m.looked_count || now - m.looked_at >= look_again_ms)) {
            const bool first = !m.looked_count;
            m.group = find(groups, m.asset);
            if (m.group && !read_limits(m.group, m.own)) m.group = 0;
            // (Ours, left on one that was out of the list for a while: none of the game's groups has limits.)
            if (m.own.on && m.own.least == quiet_db) m.own = {};
            m.looked_count = groups.count;
            m.looked_at = m.at = now;
            s.missing.store(!m.group, std::memory_order_release);
            if (m.group) logging::printf(logging::Level::info, logging::Channel::world, "Ambience: the game's background sounds' mix group found.");
            else if (first)
                logging::printf(logging::Level::warning, logging::Channel::world,
                                "Ambience: the game's mixer has no group of it that was recognised; its background sounds stay for now.");
        }
        if (!m.group) {
            if (!quiet) rest(s);
            return;
        }
    }
    const float level = faded(m.level, quiet, now - m.at);
    m.at = now;
    Limits there;
    if (!read_limits(m.group, there)) return;
    // (At most the fade's level, not just that: what the game has turned down itself is not brought up by it.)
    const Limits want = level < 0.0f ? Limits{1, quiet_db, level} : m.own;
    if (there.on != want.on || there.least != want.least || there.most != want.most) {
        if (!write_limits(m.group, want)) return;
        m.marks_left = settle;
    }
    m.level = level;
    if (m.marks_left > 0) {
        --m.marks_left;
        mark(groups, m.group);
    } else if (!quiet && level >= 0.0f) {
        m = {};
        rest(s);
    }
}

void update_hook(std::uintptr_t system, float elapsed) {
    auto& s = state();
    if (system && s.busy.load(std::memory_order_acquire)) before_update(s, system);
    s.original.load(std::memory_order_acquire)(system, elapsed);
}

constexpr const char* unknown = "the game's sound mixer is not one ReSkate knows";
// The mixer's update hooked, or why not: the game is running, so in a batch.
const char* start(State& s, std::uintptr_t base) {
    std::array<unsigned char, 32> actual{};
    if (!memory::peek(base + build::update.rva, actual) || actual != build::update.bytes) {
        logging::log(logging::Level::warning, logging::Channel::world, "Ambience: this game's sound mixer is not the one this was made for.");
        return unknown;
    }
    void* const target = reinterpret_cast<void*>(base + build::update.rva);
    void* original{};
    HookStatus status;
    {
        HookBatch batch;
        status = hook_prepare(target, reinterpret_cast<void*>(&update_hook), &original);
        if (status == HookOk && !original) status = HookUnsupportedFunction;
        if (status == HookOk) {
            s.original.store(reinterpret_cast<Update>(original), std::memory_order_release); // published before the hook is on
            status = hook_enable(target);
            if (status != HookOk) (void)hook_remove(target);
        }
    }
    // (In a batch it is only put down to be attached: whether it was is told by asking again.)
    if (status == HookOk && (status = hook_enable(target)) != HookOk) (void)hook_remove(target);
    if (status != HookOk) {
        logging::log(logging::Level::warning, logging::Channel::world, "Ambience: hooking the game's sound mixer failed ({}).", hook_status_string(status));
        return "the game's sound mixer could not be hooked";
    }
    return nullptr;
}
}

std::string set_quiet(bool quiet) noexcept {
    try {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        if (s.refused) return quiet ? s.refused : std::string{};
        s.asked = s.asked || quiet;
        if (s.quiet.load(std::memory_order_acquire) != quiet) {
            // (What an earlier look found is not told to who asks now: the level may have loaded since.)
            s.missing.store(false, std::memory_order_release);
            s.quiet.store(quiet, std::memory_order_release);
            s.busy.store(true, std::memory_order_release);
        }
        if (quiet && s.missing.load(std::memory_order_acquire)) return "the game's background sounds were not found in its mixer; they are looked for again every few seconds";
        return {};
    } catch (...) {
        return "the game's background sounds could not be reached";
    }
}

void tick(std::uintptr_t base) noexcept {
    try {
        auto& s = state();
        {
            std::lock_guard lock(s.mutex);
            if (!base || !s.asked || s.started) return;
            s.started = true;
        }
        const char* const why = start(s, base);
        std::lock_guard lock(s.mutex);
        s.refused = why;
    } catch (...) { /* (the background sounds stay) */ }
}
}
