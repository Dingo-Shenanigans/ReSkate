#include "sun.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/sun.h"
#include <Windows.h>
#include <atomic>
#include <cstring>
#include <mutex>

namespace dingosdk::sun {
namespace {
namespace build = addr::sun;
using Solve = void (*)(void* self, void* context);
using Renew = void (*)(std::uintptr_t values, std::uintptr_t light);

constexpr std::uint32_t most_buckets = 4096; // (a view each: a handful)
constexpr int most_records = 64;

// What of a light is changed, as it lies in it.
struct Fields {
    std::array<float, 3> color{};
    float height{}, heading{}, shadow_height{}, shadow_heading{}, intensity{};
    std::uint8_t enabled{};
    bool operator==(const Fields&) const = default;
};
struct State {
    std::mutex mutex;
    bool asked{}, started{}, refused{};
    std::uintptr_t base{};
    std::atomic<Solve> original{};
    std::string owner;
    std::optional<Change> change;
    bool putting_back{}; // let go of, and the level's own not yet given back
    bool said{};
    std::optional<Now> level;
};
State& state() {
    static auto* s = new State; // (the game's threads call in until the end)
    return *s;
}

bool read(std::uintptr_t light, Fields& f) noexcept {
    const auto at = light + build::light_values;
    return memory::peek(at + build::color, f.color) && memory::peek(at + build::height, f.height) && memory::peek(at + build::heading, f.heading) &&
           memory::peek(at + build::shadow_height, f.shadow_height) && memory::peek(at + build::shadow_heading, f.shadow_heading) &&
           memory::peek(at + build::intensity, f.intensity) && memory::peek(at + build::enabled, f.enabled);
}
// The fields written into the view's light, and what the renderer works out from it made again by the game's own call.
bool write(std::uintptr_t base, std::uintptr_t values, std::uintptr_t light, const Fields& f) noexcept {
    const auto at = light + build::light_values;
    const auto put = [at](std::size_t offset, const auto& value) { std::memcpy(reinterpret_cast<void*>(at + offset), &value, sizeof(value)); };
    __try {
        put(build::color, f.color);
        put(build::height, f.height);
        put(build::heading, f.heading);
        put(build::shadow_height, f.shadow_height);
        put(build::shadow_heading, f.shadow_heading);
        put(build::intensity, f.intensity);
        put(build::enabled, f.enabled);
        // (Its textures are as they were: not taken again.)
        auto* const changed = reinterpret_cast<std::uint32_t*>(at + build::changed);
        const std::uint32_t before = *changed;
        *changed = 0;
        reinterpret_cast<Renew>(base + build::renew.rva)(values, at);
        *changed = before;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

Fields changed(Fields f, const Change& c) noexcept {
    if (c.toward) {
        const auto a = angles_of(*c.toward);
        f.height = f.shadow_height = a.height;
        f.heading = f.shadow_heading = a.heading;
    }
    if (c.intensity) {
        f.intensity = *c.intensity;
        if (*c.intensity > 0) f.enabled = 1;
    }
    if (c.color) f.color = *c.color;
    return f;
}

// Each view's light, the level's own just worked out: the change put on it, or the level's own given back.
void after_solve(State& s) {
    std::lock_guard lock(s.mutex);
    s.level.reset(); // (not the level's before this one, where this one's cannot be read)
    std::uintptr_t values{}, owner{}, buckets{};
    std::uint32_t id{}, bucket_count{}, count{};
    if (!memory::peek(s.base + build::values_pointer, values) || !values || !memory::peek(values + build::values_owner, owner) || !owner ||
        !memory::peek(s.base + build::light_id, id) || id >= build::most_kinds)
        return;
    const auto map = owner + build::owner_map;
    if (!memory::peek(map + build::map_buckets, buckets) || !buckets || !memory::peek(map + build::map_bucket_count, bucket_count) || !bucket_count ||
        bucket_count > most_buckets || !memory::peek(map + build::map_count, count) || !count)
        return;
    int seen = 0, done = 0;
    std::optional<Now> level;
    for (std::uint32_t i = 0; i < bucket_count && seen < most_records; ++i) {
        std::uintptr_t node{};
        if (!memory::peek(buckets + i * sizeof(node), node)) return;
        for (; node && seen < most_records; ++seen) {
            std::uintptr_t record{}, next{}, own{}, used{}, own_table{}, used_table{};
            if (!memory::peek(node + build::node_record, record) || !memory::peek(node + build::node_next, next)) break;
            node = next;
            if (!record || !memory::peek(record + build::record_worked_out + id * sizeof(own), own) || !own ||
                !memory::peek(record + build::record_values + id * sizeof(used), used) || !used || !memory::peek(own, own_table) ||
                !memory::peek(used, used_table) || own_table != s.base + build::light_vtable || used_table != own_table)
                continue;
            Fields natural, there;
            if (!read(own, natural) || !read(used, there)) continue;
            if (!level) level = Now{toward_of({natural.height, natural.heading}), natural.enabled ? natural.intensity : 0.0f, natural.color};
            if (!s.change && !s.putting_back) continue;
            const Fields want = s.change ? changed(natural, *s.change) : natural;
            if (there == want) continue;
            if (write(s.base, record + build::record_values, used, want)) ++done;
        }
    }
    s.level = level;
    s.putting_back = false;
    if (done && s.change && !s.said) {
        s.said = true;
        logging::printf(logging::Level::info, logging::Channel::world,
                        "Sun: a plugin's is on, in %d of %d views (the level's own: direction %.3f %.3f %.3f, intensity %.3f, colour %.3f %.3f %.3f).", done,
                        seen, level->toward[0], level->toward[1], level->toward[2], level->intensity, level->color[0], level->color[1], level->color[2]);
    }
}

void solve_hook(void* self, void* context) {
    auto& s = state();
    s.original.load(std::memory_order_acquire)(self, context);
    try {
        after_solve(s);
    } catch (...) { /* A light left as it is is never worth the game's frame. */ }
}

// The working out hooked: the game is running, so in a batch.
bool start(State& s, std::uintptr_t base) {
    for (const auto& one : {build::solve, build::solve_record, build::renew}) {
        std::array<unsigned char, 32> actual{};
        if (memory::peek(base + one.rva, actual) && actual == one.bytes) continue;
        logging::log(logging::Level::warning, logging::Channel::world, "Sun: this game's outdoor light is not the one this was made for.");
        return false;
    }
    s.base = base;
    void* const target = reinterpret_cast<void*>(base + build::solve.rva);
    void* original{};
    HookStatus status;
    {
        HookBatch batch;
        status = hook_prepare(target, reinterpret_cast<void*>(&solve_hook), &original);
        if (status == HookOk && !original) status = HookUnsupportedFunction;
        if (status == HookOk) {
            s.original.store(reinterpret_cast<Solve>(original), std::memory_order_release); // published before the hook is on
            status = hook_enable(target);
            if (status != HookOk) (void)hook_remove(target);
        }
    }
    // (In a batch it is only put down to be attached: whether it was is told by asking again.)
    if (status == HookOk && (status = hook_enable(target)) != HookOk) (void)hook_remove(target);
    if (status != HookOk) {
        logging::log(logging::Level::warning, logging::Channel::world, "Sun: hooking the game's outdoor light failed ({}).", hook_status_string(status));
        return false;
    }
    return true;
}
constexpr const char* unknown = "the game's sun is not one ReSkate knows";
}

std::string set(std::string_view owner, std::optional<Change> change) noexcept {
    try {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        if (!change) {
            if (!s.change || s.owner != owner) return {};
            s.change.reset();
            s.owner.clear();
            s.putting_back = true;
            return {};
        }
        if (s.refused) return unknown;
        if (s.change && s.owner != owner) return "another plugin's sun is on";
        s.asked = true;
        s.owner = std::string(owner);
        s.change = std::move(change);
        s.putting_back = false;
        return {};
    } catch (...) {
        return "the sun could not be changed";
    }
}

std::optional<Now> level() noexcept {
    try {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        s.asked = true;
        return s.level;
    } catch (...) {
        return std::nullopt;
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
        // (Without the lock: putting the hook in holds the game's threads, and one of them may have it.)
        if (start(s, base)) return;
        std::lock_guard lock(s.mutex);
        s.refused = true;
        s.change.reset();
        s.owner.clear();
    } catch (...) { /* (the level's own sun stays) */ }
}
}
