#include "preset_lookup_guard.h"
#include "Extension/Customization/live_cosmetics.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/live_cosmetics.h"
#include "Engine/Game/Build/20260929/native_cosmetics.h"
#include <format>
#include "Extension/Skater/layer_materials.h"
#include <atomic>
#include <mutex>
#include <set>
#include <string>

namespace dingosdk::preset_lookup_guard {
namespace {
namespace native = addr::native_cosmetics;
using Lookup = void **(*)(void **out, const char *name, void *table, std::uint8_t flag, void *context);
std::atomic<Lookup> original{};

void **lookup(void **out, const char *name, void *table, std::uint8_t flag, void *context) {
    const auto orig = original.load();
    if (table) {
        orig(out, name, table, flag, context);
        if (!out || *out) return out;
    } else if (out) {
        *out = nullptr;
    }

    auto read_name = [name]() -> std::string {
        std::string text;
        if (name) {
            char buffer[160]{};
            memory::read_bytes(reinterpret_cast<std::uintptr_t>(name), buffer, sizeof(buffer) - 1);
            text = buffer;
        }
        return text;
    };

    if (out) {
        for (void *live_table : live_cosmetics::fallback_bundle_ref_tables()) {
            if (!live_table || live_table == table) continue;
            orig(out, name, live_table, flag, context);
            if (*out) {
                static std::mutex resolved_mutex;
                static std::set<std::string> resolved;
                const auto text = read_name();
                std::lock_guard lock(resolved_mutex);
                if (resolved.size() < 16 && resolved.insert(text).second)
                    logging::log(logging::Level::info, logging::Channel::customization,
                                 "Live cosmetics: resolved preset '{}' via fallback BundleRefTable (orig table={}).",
                                 text.empty() ? "unnamed" : text, table);
                return out;
            }
        }
    }

    if (table) {
        const auto &fallbacks = live_cosmetics::fallback_bundle_ref_tables();
        if (out && !*out && !fallbacks.empty()) {
            static std::mutex missed_mutex;
            static std::set<std::string> missed;
            const auto text = read_name();
            std::lock_guard lock(missed_mutex);
            if (missed.size() < 16 && missed.insert(text).second)
                logging::log(logging::Level::info, logging::Channel::customization,
                             "Live cosmetics: preset '{}' not found in orig table={} or {} fallback table(s).",
                             text.empty() ? "unnamed" : text, table, fallbacks.size());
        }
        return out;
    }

    // The callers take an empty result as "not found", as for an empty name.
    if (out) *out = nullptr;
    static std::mutex logged_mutex;
    static std::set<std::string> logged;
    const auto text = read_name();
    std::lock_guard lock(logged_mutex);
    if (logged.size() < 64 && logged.insert(text).second)
        logging::log(logging::Level::warning, logging::Channel::customization,
                     "A cosmetic preset could not be found ({}); it is left out instead of loading.",
                     text.empty() ? "unnamed" : text);
    return out;
}
// item:addEsShaderPreset(material, preset) with a preset that is not there: nothing is added,
// and the script goes on as it does after any other call.
using ScriptFunction = int (*)(void *state);
std::atomic<ScriptFunction> original_add_preset{};
std::atomic<ScriptFunction> original_add_item_preset{};
std::atomic<ScriptFunction> original_get_param_by_key{};
std::atomic<ScriptFunction> original_get_param_by_name{};
std::uintptr_t image{};
// A preset whose parameters the game can apply: every value that is set has a type the game can
// read, as its type check (Skate.exe+0x3dc07e0) reads it: the TypeInfo, its data, a word at +4. A
// preset with one that is null or not an address at all crashed the game when the material was
// next applied, e.g. scrolling shirts onto a mod's (2026-10-17: Yudi-Yuddispack's
// philippleinshirt_ap, a type of 0x0c07010304040502). Catching that crash in this call is not
// enough: the preset is already on the material, and the game reads it again on its next update.
// (Not "a type in the game's image": many of the game's own presets have types built at run time,
// and leaving those out turned every item white.) `bad` is the key of the first parameter that fails.
bool preset_parameters_sound(void *preset, std::uint64_t &bad) {
    const auto at = reinterpret_cast<std::uintptr_t>(preset);
    std::uintptr_t parameters{};
    if (!memory::read_bytes(at + native::preset_parameters, &parameters, sizeof(parameters))) return false;
    if (!parameters) return true;
    std::uint32_t count{};
    if (!memory::read_bytes(parameters - 4, &count, sizeof(count))) return false;
    count &= 0x7fffffff;
    if (count > 4096) return false;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto entry = parameters + i * native::preset_parameter_size;
        std::array<std::uintptr_t, 2> value{}; // the boxed value: TypeInfo*, data*
        if (!memory::read_bytes(entry, value.data(), sizeof(value))) return false;
        if (!value[1]) continue; // the game passes over an entry with no data
        std::uintptr_t type_data{};
        std::uint16_t flags{};
        if (!value[0] || !memory::read_bytes(value[0], &type_data, sizeof(type_data)) || !type_data ||
            !memory::read_bytes(type_data + 4, &flags, sizeof(flags))) {
            memory::read_bytes(entry + native::preset_parameter_key, &bad, sizeof(bad));
            return false;
        }
    }
    return true;
}
std::string preset_name(void *preset) {
    std::uintptr_t text{};
    if (!memory::read_bytes(reinterpret_cast<std::uintptr_t>(preset) + 0x18, &text, sizeof(text)) || !text) return {};
    char buffer[200]{};
    return memory::peek_cstring(text, buffer, sizeof(buffer) - 1) > 0 ? std::string(buffer) : std::string{};
}
// An item worn on top is built by another kind's slot, which puts its preset on that kind's
// material ("Outfit_Top_mat"), one its mesh does not use: the mesh draws with no textures. So the
// preset of such an item (layer_materials.h) goes on the item's own kind's material too ("Bottom_mat"),
// as its own slot would have put it; for the item in its own slot that is the same material, and
// nothing more is done.
bool layers_ready{};
void own_material(void *state, void *preset, void *reference) {
    const auto name = preset_name(preset);
    const char *material_name = name.empty() ? nullptr : layer_materials::material_for(name);
    if (!material_name) return;
    using Userdata = void *(*)(void *, int, const char *);
    const auto userdata = reinterpret_cast<Userdata>(image + native::script_userdata);
    auto *const *item_block = static_cast<void *const *>(userdata(state, 1, "AppearanceItem"));
    void *material = userdata(state, 2, "AppearanceMaterial");
    void *item = item_block ? *item_block : nullptr;
    if (!item || !material) return;
    using ItemMaterial = void *(*)(void *, int, bool, unsigned, const char *, std::uint8_t);
    void *own = reinterpret_cast<ItemMaterial>(image + native::item_material)(
        item, 0, true, layer_materials::name_hash(material_name), material_name, 0xff);
    if (!own || own == material) return;
    std::uintptr_t preset_name_field{};
    memory::read_bytes(reinterpret_cast<std::uintptr_t>(preset) + 0x18, &preset_name_field, sizeof(preset_name_field));
    reinterpret_cast<void (*)(void *, std::uintptr_t)>(image + native::material_preset_name)(own, preset_name_field);
    reinterpret_cast<void (*)(void *, void *)>(image + native::material_item)(own, item);
    reinterpret_cast<void (*)(void *, void *)>(image + native::material_preset)(own, reference);
    static std::mutex logged_mutex;
    static std::set<std::string> logged;
    std::lock_guard lock(logged_mutex);
    if (logged.size() < 64 && logged.insert(name).second)
        logging::log(logging::Level::info, logging::Channel::customization,
                     "Outfit layers: {} is on its own material, {}, as well as its slot's.", name, material_name);
}
std::string describe_missing_reference(void *reference) {
    if (!reference) return "reference=null";
    std::uintptr_t ref_obj{};
    if (!memory::peek(reinterpret_cast<std::uintptr_t>(reference), ref_obj) || !ref_obj) return "ref_obj=null";
    std::uintptr_t vt{};
    if (!memory::peek(ref_obj, vt) || !vt) return "vtable=null";
    if (vt == image + native::bundle_preset_ref_vtable) {
        std::uintptr_t fn_name{};
        std::uintptr_t fn_bundle{};
        std::string asset_name;
        if (memory::peek(vt + 0x20, fn_name) && fn_name) {
            const char *raw = reinterpret_cast<const char *(*)(void *)>(fn_name)(reinterpret_cast<void *>(ref_obj));
            if (raw) {
                char buf[200]{};
                if (memory::peek_cstring(reinterpret_cast<std::uintptr_t>(raw), buf, sizeof(buf) - 1) > 0)
                    asset_name = buf;
            }
        }
        std::uint16_t comp = 0xffff;
        if (memory::peek(vt + 0x28, fn_bundle) && fn_bundle) {
            void *bundle_entry = reinterpret_cast<void *(*)(void *)>(fn_bundle)(reinterpret_cast<void *>(ref_obj));
            if (bundle_entry) {
                std::uintptr_t table_ptr{};
                std::uint32_t slot_off{};
                void *streamer_mgr{};
                if (memory::peek(image + addr::live_cosmetics::bundle_streamer_table, table_ptr) && table_ptr &&
                    memory::peek(image + addr::live_cosmetics::bundle_streamer_offset, slot_off) &&
                    memory::peek(table_ptr + slot_off, streamer_mgr) && streamer_mgr) {
                    const auto get_comp = reinterpret_cast<std::uint16_t (*)(void *, const void *)>(
                        image + addr::live_cosmetics::get_bundle_compartment);
                    comp = get_comp(streamer_mgr, static_cast<const char *>(bundle_entry) + 0x10);
                }
            }
        }
        return comp == 0xbbf
                   ? std::format("asset='{}' comp=unmounted", asset_name.empty() ? "(empty)" : asset_name)
                   : std::format("asset='{}' comp=0x{:x}", asset_name.empty() ? "(empty)" : asset_name, comp);
    }
    if (vt >= image) return std::format("vtable=image+0x{:x}", vt - image);
    return std::format("vtable=0x{:x}", vt);
}
int add_preset(void *state) {
    const auto reference = reinterpret_cast<void *(*)(void *, int)>(image + native::script_preset_reference)(state, 3);
    if (const auto preset = reference ? reinterpret_cast<void *(*)(void *, int)>(image + native::referenced_preset)(reference, 0) : nullptr) {
        std::uint64_t bad{};
        if (preset_parameters_sound(preset, bad)) {
            const auto result = original_add_preset.load()(state);
            if (layers_ready) own_material(state, preset, reference);
            return result;
        }
        // Left out, as a preset that is not there: the item shows without it.
        static std::mutex refused_mutex;
        static std::set<std::string> refused;
        const auto name = preset_name(preset);
        std::lock_guard lock(refused_mutex);
        if (refused.size() < 64 && refused.insert(name).second)
            logging::log(logging::Level::warning, logging::Channel::customization,
                         "The shader preset {} is left out: its parameter 0x{:016x} has a type the game cannot read "
                         "(a mod's preset that is broken or made for another build). The item is shown without it.",
                         name.empty() ? "(unnamed)" : name, bad);
        return 0;
    }
    static std::atomic<unsigned> seen{};
    const auto count = seen.fetch_add(1, std::memory_order_relaxed) + 1;
    if (count <= 5 || count % 500 == 0)
        logging::log(logging::Level::warning, logging::Channel::customization,
                     "An item's shader preset was not loaded when its script used it ({} so far, {}); the item is shown without it.",
                     count, describe_missing_reference(reference));
    return 0;
}
int add_item_preset(void *state) {
    const auto reference = reinterpret_cast<void *(*)(void *, int)>(image + native::script_preset_reference)(state, 2);
    if (const auto preset = reference ? reinterpret_cast<void *(*)(void *, int)>(image + native::referenced_preset)(reference, 0) : nullptr) {
        return original_add_item_preset.load()(state);
    }
    static std::atomic<unsigned> seen{};
    const auto count = seen.fetch_add(1, std::memory_order_relaxed) + 1;
    if (count <= 16 || count % 500 == 0)
        logging::log(logging::Level::warning, logging::Channel::customization,
                     "An item's mesh/asset preset was not loaded when its script used it ({} so far, {}); skipping to avoid crash.",
                     count, describe_missing_reference(reference));
    return 0;
}
int get_param_by_key(void *state) {
    const auto reference = reinterpret_cast<void *(*)(void *, int)>(image + native::script_preset_reference)(state, 1);
    if (const auto preset = reference ? reinterpret_cast<void *(*)(void *, int)>(image + native::referenced_preset)(reference, 0) : nullptr) {
        return original_get_param_by_key.load()(state);
    }
    static std::atomic<unsigned> seen{};
    const auto count = seen.fetch_add(1, std::memory_order_relaxed) + 1;
    if (count <= 16 || count % 500 == 0)
        logging::log(logging::Level::warning, logging::Channel::customization,
                     "A shader preset was not loaded when its parameter was queried by key ({} so far, {}); returning nil to avoid crash.",
                     count, describe_missing_reference(reference));
    reinterpret_cast<void (*)(void *)>(image + native::script_push_nil)(state);
    return 1;
}
int get_param_by_name(void *state) {
    const auto reference = reinterpret_cast<void *(*)(void *, int)>(image + native::script_preset_reference)(state, 1);
    if (const auto preset = reference ? reinterpret_cast<void *(*)(void *, int)>(image + native::referenced_preset)(reference, 0) : nullptr) {
        return original_get_param_by_name.load()(state);
    }
    static std::atomic<unsigned> seen{};
    const auto count = seen.fetch_add(1, std::memory_order_relaxed) + 1;
    if (count <= 16 || count % 500 == 0)
        logging::log(logging::Level::warning, logging::Channel::customization,
                     "A shader preset was not loaded when its parameter was queried by name ({} so far, {}); returning nil to avoid crash.",
                     count, describe_missing_reference(reference));
    reinterpret_cast<void (*)(void *)>(image + native::script_push_nil)(state);
    return 1;
}
template<std::size_t Size> bool matches(std::uintptr_t address, const std::array<unsigned char, Size> &prefix) {
    std::array<unsigned char, Size> bytes{};
    return memory::read_bytes(address, bytes.data(), bytes.size()) && bytes == prefix;
}
bool start_add_preset(std::uintptr_t base) {
    if (!matches(base + native::add_shader_preset, native::add_shader_preset_prefix) ||
        !matches(base + native::script_preset_reference, native::script_preset_reference_prefix) ||
        !matches(base + native::referenced_preset, native::referenced_preset_prefix))
        return false;
    image = base;
    layers_ready = matches(base + native::script_userdata, native::script_userdata_prefix) &&
                   matches(base + native::item_material, native::item_material_prefix) &&
                   matches(base + native::material_preset_name, native::material_preset_name_prefix) &&
                   matches(base + native::material_item, native::material_item_prefix) &&
                   matches(base + native::material_preset, native::material_preset_prefix);
    if (!layers_ready)
        logging::log(logging::Level::warning, logging::Channel::customization,
                     "Items worn on top keep their slot's material: the game's material functions differ from this build's.");
    auto *target = reinterpret_cast<void *>(base + native::add_shader_preset);
    void *previous{};
    if (hook_prepare(target, reinterpret_cast<void *>(&add_preset), &previous) != HookOk) return false;
    original_add_preset = reinterpret_cast<ScriptFunction>(previous);
    if (hook_enable(target) != HookOk) {
        hook_remove(target);
        return false;
    }
    if (matches(base + native::add_item_preset, native::add_item_preset_prefix)) {
        auto *item_target = reinterpret_cast<void *>(base + native::add_item_preset);
        void *item_previous{};
        if (hook_prepare(item_target, reinterpret_cast<void *>(&add_item_preset), &item_previous) == HookOk) {
            original_add_item_preset = reinterpret_cast<ScriptFunction>(item_previous);
            if (hook_enable(item_target) != HookOk) hook_remove(item_target);
        }
    }
    if (matches(base + native::get_shader_preset_param_by_key, native::get_shader_preset_param_by_key_prefix)) {
        auto *key_target = reinterpret_cast<void *>(base + native::get_shader_preset_param_by_key);
        void *key_previous{};
        if (hook_prepare(key_target, reinterpret_cast<void *>(&get_param_by_key), &key_previous) == HookOk) {
            original_get_param_by_key = reinterpret_cast<ScriptFunction>(key_previous);
            if (hook_enable(key_target) != HookOk) hook_remove(key_target);
        }
    }
    if (matches(base + native::get_shader_preset_param_by_name, native::get_shader_preset_param_by_name_prefix)) {
        auto *name_target = reinterpret_cast<void *>(base + native::get_shader_preset_param_by_name);
        void *name_previous{};
        if (hook_prepare(name_target, reinterpret_cast<void *>(&get_param_by_name), &name_previous) == HookOk) {
            original_get_param_by_name = reinterpret_cast<ScriptFunction>(name_previous);
            if (hook_enable(name_target) != HookOk) hook_remove(name_target);
        }
    }
    return true;
}
} // namespace

bool start(std::uintptr_t base) noexcept {
    try {
        std::array<unsigned char, native::named_lookup_prefix.size()> bytes{};
        if (!base || !memory::read_bytes(base + native::named_lookup, bytes.data(), bytes.size()) ||
            bytes != native::named_lookup_prefix)
            return false;
        auto *target = reinterpret_cast<void *>(base + native::named_lookup);
        void *previous{};
        if (hook_prepare(target, reinterpret_cast<void *>(&lookup), &previous) != HookOk) return false;
        original = reinterpret_cast<Lookup>(previous);
        if (hook_enable(target) != HookOk) {
            hook_remove(target);
            return false;
        }
        return start_add_preset(base);
    } catch (...) {
        return false;
    }
}
} // namespace dingosdk::preset_lookup_guard
