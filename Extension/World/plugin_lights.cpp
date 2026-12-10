#include "plugin_lights.h"
#include "plugin_lights_ledger.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/light_tables.h"
#include "Extension/World/level_loading.h"
#include <Windows.h>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <format>
#include <mutex>

namespace dingosdk::plugin_lights {
namespace {
namespace lights = addr::light_tables;

struct alignas(16) Info {
    std::array<unsigned char, lights::info_size> bytes{};
    template <class T> void put(std::size_t at, T value) { std::memcpy(bytes.data() + at, &value, sizeof(T)); }
};
using InitFn = void(__fastcall*)(void* info);
using CreateFn = std::uint32_t(__fastcall*)(void* renderer, lights::Description* description);
using TransformFn = void(__fastcall*)(void* renderer, std::uint32_t id, const float* transform);
using UpdateFn = void(__fastcall*)(void* renderer, std::uint32_t id, void* info);
using DestroyFn = void(__fastcall*)(void* renderer, std::uint32_t id);
using ReleaseFn = void(__fastcall*)(void* what);

struct State {
    std::mutex mutex;
    int checked{}; // 0 not yet, 1 known, -1 not this build's
    Ledger ledger;
};
State& state() {
    static auto* s = new State;
    return *s;
}

// The game's calls, each guarded: a fault fails the call, never the game. (No objects to unwind in them.)
bool call_init(std::uintptr_t base, Info* info) noexcept {
    __try {
        reinterpret_cast<InitFn>(base + lights::fn_info_init)(info->bytes.data());
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void call_release(std::uintptr_t base, Info* info) noexcept {
    __try {
        reinterpret_cast<ReleaseFn>(base + lights::fn_release_handle)(info->bytes.data() + lights::info_handle_a);
        reinterpret_cast<ReleaseFn>(base + lights::fn_release_handle)(info->bytes.data() + lights::info_handle_b);
        reinterpret_cast<ReleaseFn>(base + lights::fn_release_ref)(info->bytes.data() + lights::info_reference);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
std::uint32_t call_create(std::uintptr_t base, std::uintptr_t renderer, lights::Description* description) noexcept {
    __try {
        return reinterpret_cast<CreateFn>(base + lights::fn_create)(reinterpret_cast<void*>(renderer), description);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
bool call_transform(std::uintptr_t base, std::uintptr_t renderer, std::uint32_t id, const float* transform) noexcept {
    __try {
        reinterpret_cast<TransformFn>(base + lights::fn_transform)(reinterpret_cast<void*>(renderer), id, transform);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool call_update(std::uintptr_t base, std::uintptr_t renderer, std::uint32_t id, Info* info) noexcept {
    __try {
        reinterpret_cast<UpdateFn>(base + lights::fn_update)(reinterpret_cast<void*>(renderer), id, info->bytes.data());
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool call_destroy(std::uintptr_t base, std::uintptr_t renderer, std::uint32_t id) noexcept {
    __try {
        reinterpret_cast<DestroyFn>(base + lights::fn_destroy)(reinterpret_cast<void*>(renderer), id);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// The renderer, when it is one of the class known (none while the game has none).
std::uintptr_t renderer_now(std::uintptr_t base) noexcept {
    std::uintptr_t renderer{}, vtable{};
    if (!memory::peek(base + lights::renderer, renderer) || !renderer || !memory::peek(renderer, vtable) || vtable != base + lights::renderer_vtable)
        return 0;
    return renderer;
}
// Whether this build's light renderer is the one known: the info's defaults, the spot lights' change and the two releases
// by their first bytes, and the renderer's four slots by the functions they hold (read from its class, which needs no
// renderer made). Every function this calls is one of those.
bool check(State& s, std::uintptr_t base) noexcept {
    if (s.checked) return s.checked > 0;
    bool ok = true;
    std::string why;
    std::array<unsigned char, lights::info_init_prefix.size()> init{};
    std::array<unsigned char, lights::update_prefix.size()> update{};
    std::array<unsigned char, lights::release_handle_prefix.size()> handle{};
    std::array<unsigned char, lights::release_ref_prefix.size()> reference{};
    if (!memory::peek(base + lights::fn_info_init, init) || init != lights::info_init_prefix) ok = false, why = "the info's defaults";
    if (ok && (!memory::peek(base + lights::fn_update, update) || update != lights::update_prefix)) ok = false, why = "its spot lights' change";
    if (ok && (!memory::peek(base + lights::fn_release_handle, handle) || handle != lights::release_handle_prefix)) ok = false, why = "the info's handles' release";
    if (ok && (!memory::peek(base + lights::fn_release_ref, reference) || reference != lights::release_ref_prefix)) ok = false, why = "the info's reference's release";
    const std::array<std::pair<std::uintptr_t, std::uintptr_t>, 4> slots{{{lights::slot_destroy, lights::fn_destroy}, {lights::slot_create, lights::fn_create},
                                                                          {lights::slot_transform, lights::fn_transform}, {lights::slot_update, lights::fn_update}}};
    for (const auto& [slot, fn] : slots) {
        std::uintptr_t at{};
        if (ok && (!memory::peek(base + lights::renderer_vtable + slot, at) || at != base + fn)) ok = false, why = std::format("its slot +0x{:x}", slot);
    }
    s.checked = ok ? 1 : -1;
    if (!ok)
        logging::log(logging::Level::warning, logging::Channel::graphics,
                     "Plugin lights: this game build's light renderer is not the one known ({} differs); plugins make no lights.", why);
    return ok;
}
void fill(Info& info, const Light& w) {
    info.put(lights::info_colour, w.colour[0]);
    info.put(lights::info_colour + 4, w.colour[1]);
    info.put(lights::info_colour + 8, w.colour[2]);
    info.put(lights::info_intensity, std::max(w.lumens, 0.0f));
    info.put(lights::info_unit, std::uint32_t{0}); // lumens
    info.put(lights::info_radius, std::clamp(w.range, 0.5f, 200.0f));
    const float beam = std::clamp(w.beam, 1.0f, 179.0f);
    info.put(lights::info_outer, beam);
    info.put(lights::info_inner, std::clamp(w.core, 0.0f, beam));
    info.put(lights::info_cast_shadows, w.shadows ? lights::shadows_from_low : lights::shadows_never);
    info.put(lights::info_shadows_on, static_cast<std::uint8_t>(w.shadows ? 1 : 0));
    info.put(lights::info_shadow_near, 0.05f);
    info.put(lights::info_enabled, static_cast<std::uint8_t>(1));
    info.put(lights::info_mobility, std::uint32_t{0}); // dynamic: it moves
}
// The renderer's four slots as the ledger calls them, as the PbrSpotLight entity calls them (light_tables.h).
class GameRenderer final : public Renderer {
public:
    explicit GameRenderer(std::uintptr_t base) noexcept : base_(base) {}
    std::uint32_t make(std::uintptr_t renderer, const Light& light) override {
        Info info;
        lights::Extra extra;
        if (!call_init(base_, &info)) return 0;
        info.put(lights::info_marks_a, lights::made_marks_a);
        info.put(lights::info_marks_b, lights::made_marks_b);
        info.put(lights::info_marks_c, lights::made_marks_c);
        fill(info, light);
        lights::Description description;
        description.name = "ReSkate plugin light";
        description.kind = lights::kind_pbr_spot;
        description.transform = light.transform;
        description.shown = 1;
        description.flag = lights::world_light;
        description.extra = &extra;
        description.info = info.bytes.data();
        const auto id = call_create(base_, renderer, &description);
        call_release(base_, &info);
        return id;
    }
    bool change(std::uintptr_t renderer, std::uint32_t id, const Light& light, Marks marks) override {
        Info info;
        if (!call_init(base_, &info)) return false;
        fill(info, light);
        info.put(lights::info_marks_a, marks.a);
        info.put(lights::info_marks_b, marks.b);
        info.put(lights::info_marks_c, std::uint8_t{0});
        const bool sent = call_update(base_, renderer, id, &info);
        call_release(base_, &info);
        return sent;
    }
    bool move(std::uintptr_t renderer, std::uint32_t id, const std::array<float, 16>& transform) override {
        return call_transform(base_, renderer, id, transform.data());
    }
    bool destroy(std::uintptr_t renderer, std::uint32_t id) override { return call_destroy(base_, renderer, id); }
    void warn(const std::string& line) override { logging::log(logging::Level::warning, logging::Channel::graphics, "Plugin lights: {}", line); }

private:
    std::uintptr_t base_;
};
Now now(std::uintptr_t base) noexcept { return {base ? renderer_now(base) : 0, level_changes()}; }
} // namespace

std::string set(std::uintptr_t base, std::string_view owner, std::string_view name, std::optional<Light> light) noexcept {
    try {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        if (light && (!base || !check(s, base))) return "this game build's light renderer is not the one known";
        // (Without the hook the ledger is never told a level started either, and makes none.)
        if (light && !level_transitions_followed()) return "the game's level changes are not followed (no transition hook), so no lights are made";
        GameRenderer game(base);
        return s.ledger.set(game, now(base), owner, name, light);
    } catch (...) {
        return "it could not be made";
    }
}

void clear(std::uintptr_t base, std::string_view owner) noexcept {
    try {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        GameRenderer game(base);
        (void)s.ledger.clear(game, now(base), owner);
    } catch (...) {}
}

void before_level_transition(std::uintptr_t base, unsigned next) noexcept {
    try {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        GameRenderer game(base);
        if (const auto taken = s.ledger.before_transition(game, now(base), next))
            logging::log(logging::Level::info, logging::Channel::graphics, "Plugin lights: {} light(s) destroyed before native state {}.", taken, next);
    } catch (...) {}
}

void tick(std::uintptr_t base) noexcept {
    try {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        if (!s.ledger.size()) return;
        const auto at = now(base);
        if (const auto gone = s.ledger.forget(at))
            logging::log(logging::Level::info, logging::Channel::graphics, "Plugin lights: {} light(s) forgotten with the level (renderer {:#x}, level change {}).", gone,
                         at.renderer, at.level);
    } catch (...) {}
}
} // namespace dingosdk::plugin_lights
