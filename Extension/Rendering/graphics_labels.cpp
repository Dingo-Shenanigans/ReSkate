#include "Engine/Core/Log/logging.h"
#include "graphics_labels.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Platform/launcher_support.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Abi/native_string.h"
#include "Engine/Game/Abi/native_string_read.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/engine.h"
#include "Engine/Game/Build/20260929/graphics_labels.h"

#include <Windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dingosdk {
namespace {
using Rebuild = void (*)(std::uintptr_t);
using TierUpdate = void (*)(std::uintptr_t);
using Assign = void* (*)(std::uintptr_t, const char*, std::uint32_t);
using SetUserSetting = void (*)(std::uintptr_t, const void*, const void*, bool, bool);
using EraseUserSetting = void (*)(std::uintptr_t, const void*);
namespace labels = addr::graphics_labels;

// Everything read here is the live tier manager's own data or the image: peeked, without a
// system call per read (profiled 2026-10-01; the rebuild hook runs often).
template<class T> bool read(std::uintptr_t address, T& value) noexcept { return memory::peek(address, value); }

// POD-only Win32 SEH wrappers: C++ try/catch(...) under /EHsc does not catch access violations.
bool seh_erase_user_setting(EraseUserSetting fn, std::uintptr_t map_addr, const void* key_view) noexcept {
    __try {
        fn(map_addr, key_view);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_set_user_setting(SetUserSetting fn, std::uintptr_t mgr, const void* key_view,
                          const void* val_view, bool unused, bool mark_dirty) noexcept {
    __try {
        fn(mgr, key_view, val_view, unused, mark_dirty);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_tier_update(TierUpdate fn, std::uintptr_t mgr) noexcept {
    __try {
        fn(mgr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct Definition {
    std::string_view key, prefix, label, description;
};
// Keys/prefixes come from the installed Common/TierManager/tier-manager asset.
// English fallback copy is deliberately separate from native/server localization.
constexpr Definition definitions[]{
    {"Ambient Occlusion", "ambient_occlusion_", "Ambient occlusion", "Adjust contact shadows around nearby surfaces."},
    {"Antialiasing", "antialiasing_", "Anti-aliasing", "Smooth jagged edges."},
    {"Depth of Field", "depth_of_field_", "Depth of field", "Adjust out-of-focus background blur."},
    {"Effects Quality", "effects_quality_", "Effects quality", "Adjust the detail of visual effects."},
    {"Frame Synthesis Mode", "frame_synthesis_mode_", "Upscaling method", "Choose the image reconstruction method."},
    {"Frame Synthesis Quality DLSS", "frame_synthesis_quality_dlss_", "DLSS quality", "Balance image quality and performance for DLSS."},
    {"Frame Synthesis Quality FSR", "frame_synthesis_quality_fsr3_", "FSR quality", "Balance image quality and performance for FSR."},
    {"Frame Synthesis Quality XeSS", "frame_synthesis_quality_xe_ss_", "XeSS quality", "Balance image quality and performance for XeSS."},
    {"GI Grid", "gi_grid_", "Global illumination detail", "Adjust the detail of indirect lighting."},
    {"GIBS", "gibs_", "Global illumination", "Choose the indirect lighting mode."},
    {"Global Graphics Quality", "global_graphics_quality_", "Graphics preset", "Apply a preset across the graphics settings."},
    {"Lighting", "lighting_", "Lighting quality", "Adjust lighting quality."},
    {"Mesh Quality", "mesh_quality_", "Mesh quality", "Adjust the detail of scene geometry."},
    {"Motion Blur", "motion_blur_", "Motion blur", "Adjust the blur applied to movement."},
    {"Post Process", "post_process_", "Post-processing", "Adjust post-processing effects."},
    {"Resolution", "resolution_scale_", "Render resolution scale", "Choose the internal rendering scale range."},
    {"Resolution Scale Enable", "resolution_scaling_", "Resolution scaling", "Enable or disable render resolution scaling."},
    {"Scalablearchitecture", "scalable_architecture_", "World detail", "Adjust scalable world geometry detail."},
    {"Shadows", "shadows_", "Shadow quality", "Adjust shadow quality."},
    {"Target Framerate", "target_", "Target frame rate", "Choose the target rendering frame rate."},
    {"Target Simulation", "target_", "Simulation rate", "Choose the target simulation rate."},
    {"Texture Filtering", "texture_filtering_", "Texture filtering", "Adjust texture filtering quality."},
    {"Texture Quality", "texture_quality_", "Texture quality", "Adjust texture detail."},
    {"VSync", "v_sync_", "VSync", "Synchronize presentation with the display refresh rate."},
};

const Definition* definition(std::string_view key) {
    for (const auto& value : definitions) if (value.key == key) return &value;
    return nullptr;
}

std::string choice_label(const Definition& def, std::string_view key) {
    if (!key.starts_with(def.prefix)) return {};
    auto value = key.substr(def.prefix.size());
    struct Replacement { std::string_view key, label; };
    constexpr Replacement replacements[]{
        {"xe_ss", "XeSS"}, {"dlss", "DLSS"}, {"fsr", "FSR"}, {"pssr", "PSSR"},
        {"dlaa", "DLAA"}, {"none", "Off"}, {"native", "Native"},
        {"30_present", "30 FPS"}, {"30_present_tltr", "30 FPS"},
        {"60_present", "60 FPS"}, {"60_present_tltr", "60 FPS"},
        {"120_present", "120 FPS"}, {"120_present_tltr", "120 FPS"},
        {"uncapped_present_tltr", "Uncapped"}, {"30_sim", "30 Hz"}, {"60_sim", "60 Hz"},
        {"1_2", "Half refresh rate"}, {"1_3", "One-third refresh rate"}, {"1_4", "Quarter refresh rate"},
        {"0_5_to_0_66_30_fps", "50-66% (30 FPS)"}, {"0_5_to_0_8", "50-80%"},
        {"0_5_to_1", "50-100%"}, {"0_66_to_1", "66-100%"},
        {"0_66_to_1_30_fps", "66-100% (30 FPS)"}, {"0_6_to_1", "60-100%"},
        {"0_7_to_1", "70-100%"}, {"0_8_to_1", "80-100%"}, {"0_9_to_1", "90-100%"},
        {"1", "100%"}, {"max_100", "Up to 100%"},
        {"switch2_30", "Switch 2 / 30 FPS"}, {"switch2_60", "Switch 2 / 60 FPS"},
        {"gtao_cas", "GTAO CAS"}, {"gtao_full", "GTAO Full"}, {"gtao_half", "GTAO Half"},
        {"gtao_half_no_checkerboard", "GTAO Half (no checkerboard)"}, {"ssao", "SSAO"},
        {"ssao_no_ao_fields_capsule_ao", "SSAO (no fields/capsules)"},
        {"fxaa_medium", "FXAA Medium"}, {"temporal", "Temporal"},
        {"on_enlighten_off", "On (Enlighten off)"}, {"on_ps5", "On (PS5)"}, {"on_ps5_pro", "On (PS5 Pro)"},
    };
    for (const auto& r : replacements) if (r.key == value) return std::string(r.label);
    if (value.empty() || value.size() > 96) return {};
    // Preserve compound preset distinctions (e.g. High / Ultra), without guessing
    // numerical quality settings from their ordering.
    std::string text;
    bool capital = true;
    for (const char c : value) {
        if (c == '_') { text += ' '; capital = true; }
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            text += capital && c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
            capital = false;
        } else return {};
    }
    return text;
}

// Native reflected cache: arrays have a 32-bit size immediately before data.
struct Choice { std::uintptr_t key, label; std::uint32_t hash, padding; };
struct Setting {
    Choice current, default_value;
    std::uintptr_t choices, key, description, label;
    std::uint32_t hash, order;
    std::uint8_t enabled;
    std::array<std::uint8_t, 7> padding;
};
struct Category {
    std::uintptr_t settings, label, key;
    std::uint32_t hash, order;
};
static_assert(sizeof(Choice) == 0x18 && sizeof(Setting) == 0x60 && sizeof(Category) == 0x20);
static_assert(offsetof(Setting, key) == 0x38 && offsetof(Setting, label) == 0x48);
struct Patch { std::uintptr_t slot; std::string text; };
struct State {
    std::uintptr_t base{};
    std::atomic<Rebuild> original{};
    std::atomic<TierUpdate> tier_update{};
    std::atomic<Assign> assign{};
    std::atomic<SetUserSetting> set_user_setting{};
    std::atomic<EraseUserSetting> erase_user_setting{};
    std::atomic<bool> active{};
    std::atomic<std::uintptr_t> last_manager{};
    std::atomic<DWORD> client_thread_id{0};
    std::mutex meta_mutex;
    std::string category_title_override;
    std::vector<std::string> discovered_presets;
    std::mutex recorded_mutex;
    std::map<std::string, std::string> recorded_user_settings;
    std::atomic<bool> pending_tier_rebuild{false};
    std::atomic<bool> urgent_tier_rebuild{false};
    std::atomic<std::uint64_t> last_tier_rebuild_ms{0};
} state;

thread_local bool t_in_sdk_tier_apply{false};

bool is_client_thread() noexcept {
    const DWORD expected = state.client_thread_id.load(std::memory_order_acquire);
    return expected != 0 && expected == GetCurrentThreadId();
}

void hooked_set_user_setting(std::uintptr_t manager, const void* key_ptr, const void* val_ptr, bool unused, bool mark_dirty) {
    const auto original = state.set_user_setting.load(std::memory_order_acquire);
    if (original) original(manager, key_ptr, val_ptr, unused, mark_dirty);
    if (t_in_sdk_tier_apply) return;
    try {
        std::string key;
        std::string value;
        if (game::read_native_identifier(reinterpret_cast<std::uintptr_t>(key_ptr), key) &&
            game::read_native_identifier(reinterpret_cast<std::uintptr_t>(val_ptr), value) &&
            is_valid_tier_setting_key(key) && is_valid_tier_setting_value(value)) {
            std::lock_guard lock(state.recorded_mutex);
            state.recorded_user_settings[std::move(key)] = std::move(value);
        }
    } catch (...) {}
}

bool valid_tier_manager(std::uintptr_t manager) noexcept {
    if (!manager || !state.base) return false;
    std::uintptr_t vtable{};
    return read(manager, vtable) && vtable == state.base + labels::tier_manager_vtable;
}

bool read_string(std::uintptr_t address, std::string& value) {
    value.clear();
    char text[512];
    const auto length = memory::peek_cstring(address, text, sizeof(text));
    if (length < 0) return false;
    value.assign(text, static_cast<std::size_t>(length));
    return true;
}
bool writable_slot(std::uintptr_t address) {
    // The slots sit in a few heap arrays: remember the writable regions already asked about
    // rather than calling VirtualQuery for every label on every rebuild.
    static std::array<std::pair<std::uintptr_t, std::uintptr_t>, 8> known{};
    static std::size_t next{};
    for (const auto& [low, high] : known)
        if (address >= low && address + sizeof(std::uintptr_t) <= high) return true;
    MEMORY_BASIC_INFORMATION memory{};
    if (!VirtualQuery(reinterpret_cast<void*>(address), &memory, sizeof(memory)) ||
        memory.State != MEM_COMMIT || memory.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    const auto start = reinterpret_cast<std::uintptr_t>(memory.BaseAddress);
    const auto protection = memory.Protect & 0xff;
    const bool writable = address >= start && address - start <= memory.RegionSize &&
        sizeof(std::uintptr_t) <= memory.RegionSize - (address - start) &&
        (protection == PAGE_READWRITE || protection == PAGE_EXECUTE_READWRITE ||
         protection == PAGE_WRITECOPY || protection == PAGE_EXECUTE_WRITECOPY);
    if (writable) known[next++ % known.size()] = {start, start + memory.RegionSize};
    return writable;
}
bool add_missing(std::vector<Patch>& patches, std::uintptr_t slot,
    std::uintptr_t text, std::string_view fallback) {
    char first{};
    if (!read(text, first)) return false;
    if (first || fallback.empty()) return true;
    if (!writable_slot(slot)) return false;
    patches.push_back({slot, std::string(fallback)});
    return true;
}
bool count_array(std::uintptr_t address, std::uint32_t& count) {
    if (address < 0x10004 || !read(address - 4, count)) return false;
    count &= 0x7fffffff;
    return count <= 64;
}
bool add_choice(std::vector<Patch>& patches, std::uintptr_t slot, const Choice& choice,
    const Definition& def) {
    std::string key;
    if (!read_string(choice.key, key)) return false;
    return add_missing(patches, slot + offsetof(Choice, label), choice.label, choice_label(def, key));
}
bool plan_labels(std::uintptr_t manager, std::vector<Patch>& patches) {
    std::uintptr_t begin{}, end{};
    if (!valid_tier_manager(manager) ||
        !read(manager + labels::tier_categories_begin_offset, begin) ||
        !read(manager + labels::tier_categories_end_offset, end) || end < begin ||
        (end - begin) % sizeof(Category) || (end - begin) / sizeof(Category) > 64) return false;
    std::string title_override;
    {
        std::lock_guard lock(state.meta_mutex);
        title_override = state.category_title_override;
    }
    std::vector<std::string> discovered;
    for (auto address = begin; address != end; address += sizeof(Category)) {
        Category category{};
        std::string key;
        std::uint32_t count{};
        if (!read(address, category) || !read_string(category.key, key) ||
            !count_array(category.settings, count)) return false;
        if (key != "Frame Rate" && key != "Graphics" && key != "Graphics Quality" &&
            key != "GRAPHICS" && key != "GRAPHICS QUALITY" &&
            key != "Resolution Scaling" && key != "Upscaling") continue;
        std::string upper_key = key;
        for (char& c : upper_key) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (!title_override.empty() && (upper_key == "GRAPHICS" || upper_key == "GRAPHICS QUALITY")) {
            if (writable_slot(address + offsetof(Category, label))) {
                patches.push_back({address + offsetof(Category, label), title_override});
            }
        } else if (!add_missing(patches, address + offsetof(Category, label), category.label, key)) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto slot = category.settings + i * sizeof(Setting);
            Setting setting{};
            if (!read(slot, setting) || !read_string(setting.key, key)) return false;
            const auto* def = definition(key);
            if (!def) continue;
            if (!add_missing(patches, slot + offsetof(Setting, label), setting.label, def->label) ||
                !add_missing(patches, slot + offsetof(Setting, description), setting.description, def->description) ||
                !add_choice(patches, slot, setting.current, *def) ||
                !add_choice(patches, slot + offsetof(Setting, default_value), setting.default_value, *def)) return false;
            std::uint32_t choices{};
            if (!count_array(setting.choices, choices)) return false;
            for (std::uint32_t j = 0; j < choices; ++j) {
                const auto choice_slot = setting.choices + j * sizeof(Choice);
                Choice choice{};
                if (!read(choice_slot, choice) || !add_choice(patches, choice_slot, choice, *def)) return false;
                if (key == "Global Graphics Quality") {
                    std::string ckey;
                    if (read_string(choice.key, ckey)) {
                        auto lbl = choice_label(*def, ckey);
                        if (!lbl.empty() && lbl != "Custom") {
                            discovered.push_back(std::move(lbl));
                        }
                    }
                }
            }
        }
    }
    if (!discovered.empty()) {
        std::lock_guard lock(state.meta_mutex);
        state.discovered_presets = std::move(discovered);
    }
    return true;
}

bool is_live_tier_setting_choice(std::uintptr_t manager, std::string_view target_key, std::string_view target_value) noexcept {
    const auto* def = definition(target_key);
    if (!def || !target_value.starts_with(def->prefix)) return false;
    try {
        std::uintptr_t begin{}, end{};
        if (!valid_tier_manager(manager) ||
            !read(manager + labels::tier_categories_begin_offset, begin) ||
            !read(manager + labels::tier_categories_end_offset, end) || end < begin ||
            (end - begin) % sizeof(Category) || (end - begin) / sizeof(Category) > 64) return false;
        for (auto address = begin; address != end; address += sizeof(Category)) {
            Category category{};
            std::uint32_t count{};
            if (!read(address, category) || !count_array(category.settings, count)) continue;
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto slot = category.settings + i * sizeof(Setting);
                Setting setting{};
                std::string skey;
                if (!read(slot, setting) || !read_string(setting.key, skey)) continue;
                if (skey != target_key) continue;
                std::uint32_t choices{};
                if (!count_array(setting.choices, choices)) return false;
                for (std::uint32_t j = 0; j < choices; ++j) {
                    Choice choice{};
                    std::string ckey;
                    if (read(setting.choices + j * sizeof(Choice), choice) && read_string(choice.key, ckey) &&
                        ckey == target_value) {
                        return true;
                    }
                }
                return false;
            }
        }
    } catch (...) {}
    return false;
}

void rebuild(std::uintptr_t manager) {
    state.last_manager.store(manager, std::memory_order_release);
    if (const auto original = state.original.load(std::memory_order_acquire)) original(manager);
    const auto last_error = GetLastError();
    try {
        std::vector<Patch> patches;
        if (plan_labels(manager, patches)) {
            const auto assign = state.assign.load(std::memory_order_acquire);
            // This executes on the native rebuild caller before it notifies the UI.
            // Native string assignment owns allocation/freeing; no pointers survive
            // this invocation and native refresh/destruction remains responsible.
            if (assign) {
                for (const auto& patch : patches)
                    assign(patch.slot, patch.text.c_str(), static_cast<std::uint32_t>(patch.text.size()));
            }
            if (!patches.empty()) {
                const auto event = "{\"event\":\"graphics_labels_fallback\",\"strings\":" +
                    std::to_string(patches.size()) + "}";
                dingosdk::logging::event(dingosdk::logging::Channel::graphics, event.c_str());
            }
        } else dingosdk::logging::event(dingosdk::logging::Channel::graphics, "{\"event\":\"graphics_labels_fallback\",\"guard_rejected\":true}");
    } catch (...) {
        dingosdk::logging::event(dingosdk::logging::Channel::graphics, "{\"event\":\"graphics_labels_fallback\",\"error\":true}");
    }
    SetLastError(last_error);
}
}

bool is_valid_tier_setting_key(std::string_view key) noexcept {
    if (key.empty() || key.size() > 64) return false;
    return definition(key) != nullptr;
}

bool is_valid_tier_setting_value(std::string_view value) noexcept {
    if (value.empty() || value.size() > 64) return false;
    for (const unsigned char ch : value) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' || ch == '-';
        if (!ok) return false;
    }
    return true;
}

void request_tier_rebuild(bool urgent) noexcept {
    if (urgent) state.urgent_tier_rebuild.store(true, std::memory_order_release);
    state.pending_tier_rebuild.store(true, std::memory_order_release);
}

bool consume_pending_tier_rebuild() noexcept {
    state.client_thread_id.store(GetCurrentThreadId(), std::memory_order_release);
    if (!state.pending_tier_rebuild.load(std::memory_order_acquire)) return false;
    const auto mgr = state.last_manager.load(std::memory_order_acquire);
    if (!valid_tier_manager(mgr)) return false;

    const bool urgent = state.urgent_tier_rebuild.load(std::memory_order_acquire);
    const auto now_ms = GetTickCount64();
    if (!urgent && (now_ms - state.last_tier_rebuild_ms.load(std::memory_order_relaxed) < 3000)) {
        return false;
    }
    if (!state.pending_tier_rebuild.exchange(false, std::memory_order_acq_rel)) return false;
    (void)state.urgent_tier_rebuild.exchange(false, std::memory_order_acq_rel);
    state.last_tier_rebuild_ms.store(now_ms, std::memory_order_relaxed);

    if (!memory::poke<std::uint8_t>(mgr + labels::tier_dirty_offset, std::uint8_t{1})) {
        try {
            logging::write(logging::Level::warning, logging::Channel::graphics,
                "[TierManager] Refusing rebuild: dirty flag write failed.");
        } catch (...) {}
        return false;
    }
    try {
        logging::log(logging::Level::info, logging::Channel::graphics,
            "[TierManager] Triggering tier_update on manager=0x{:x}", mgr);
    } catch (...) {}
    const auto update = state.tier_update.load(std::memory_order_acquire);
    if (!update) return false;
    if (!seh_tier_update(update, mgr)) {
        try {
            logging::write(logging::Level::warning, logging::Channel::graphics,
                "[TierManager] Exception caught inside tier_update.");
        } catch (...) {}
        return false;
    }
    return true;
}

bool apply_tier_user_setting(std::string_view key, std::string_view value, bool mark_dirty) noexcept {
    if (!is_valid_tier_setting_key(key) || !is_valid_tier_setting_value(value)) return false;
    if (!is_client_thread()) return false;
    try {
        const auto mgr = state.last_manager.load(std::memory_order_acquire);
        const auto set_fn = state.set_user_setting.load(std::memory_order_acquire);
        const auto erase_fn = state.erase_user_setting.load(std::memory_order_acquire);
        if (!set_fn || !erase_fn || !valid_tier_manager(mgr)) return false;
        // Validate against prefix and live choices BEFORE erasing the existing entry.
        if (!is_live_tier_setting_choice(mgr, key, value)) return false;

        const std::string k(key);
        const std::string v(value);
        const game::NativeStringView k_view(k);
        const game::NativeStringView v_view(v);

        struct ScopedSdkApply {
            bool prev;
            ScopedSdkApply() noexcept : prev(t_in_sdk_tier_apply) { t_in_sdk_tier_apply = true; }
            ~ScopedSdkApply() noexcept { t_in_sdk_tier_apply = prev; }
        } sdk_guard;
        // Erase any existing entry in activeUserSettings so set_user_setting never early-outs
        // when switching back to a value that was previously serialized in DATA.
        if (!seh_erase_user_setting(erase_fn, mgr + labels::tier_active_user_settings_offset, &k_view)) {
            return false;
        }
        if (!seh_set_user_setting(set_fn, mgr, &k_view, &v_view, false, mark_dirty)) {
            return false;
        }
        try {
            logging::log(logging::Level::info, logging::Channel::graphics,
                "[TierManager] Applied tier user setting: key='{}', value='{}'", key, value);
        } catch (...) {}
        return true;
    } catch (...) {
        return false;
    }
}

bool erase_tier_user_setting(std::string_view key) noexcept {
    if (!is_valid_tier_setting_key(key) || !is_client_thread()) return false;
    try {
        const auto mgr = state.last_manager.load(std::memory_order_acquire);
        const auto erase_fn = state.erase_user_setting.load(std::memory_order_acquire);
        if (!erase_fn || !valid_tier_manager(mgr)) return false;
        const std::string k(key);
        const game::NativeStringView k_view(k);
        return seh_erase_user_setting(erase_fn, mgr + labels::tier_active_user_settings_offset, &k_view);
    } catch (...) {
        return false;
    }
}

std::string read_tier_user_setting(std::string_view target_key) noexcept {
    if (!is_valid_tier_setting_key(target_key)) return {};
    try {
        const auto manager = state.last_manager.load(std::memory_order_acquire);
        std::uintptr_t begin{}, end{};
        if (!valid_tier_manager(manager) ||
            !read(manager + labels::tier_categories_begin_offset, begin) ||
            !read(manager + labels::tier_categories_end_offset, end) || end < begin ||
            (end - begin) % sizeof(Category) || (end - begin) / sizeof(Category) > 64) return {};
        for (auto address = begin; address != end; address += sizeof(Category)) {
            Category category{};
            std::uint32_t count{};
            if (!read(address, category) || !count_array(category.settings, count)) continue;
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto slot = category.settings + i * sizeof(Setting);
                Setting setting{};
                std::string skey;
                if (!read(slot, setting) || !read_string(setting.key, skey)) continue;
                if (skey == target_key) {
                    std::string ckey;
                    if (read_string(setting.current.key, ckey)) return ckey;
                    return {};
                }
            }
        }
    } catch (...) {}
    return {};
}

std::vector<std::string> discovered_graphics_presets() {
    std::lock_guard lock(state.meta_mutex);
    if (!state.discovered_presets.empty()) return state.discovered_presets;
    return {"Low", "Medium", "High", "Ultra"};
}

void set_graphics_category_title_override(std::string_view title) {
    std::lock_guard lock(state.meta_mutex);
    state.category_title_override.assign(title.substr(0, std::min<std::size_t>(title.size(), 48)));
}

std::vector<std::pair<std::string, std::string>> recorded_user_tier_settings() noexcept {
    std::vector<std::pair<std::string, std::string>> out;
    try {
        std::lock_guard lock(state.recorded_mutex);
        out.reserve(state.recorded_user_settings.size());
        for (const auto& [k, v] : state.recorded_user_settings) {
            out.emplace_back(k, v);
        }
    } catch (...) {}
    return out;
}

bool is_monitor_windows_hdr_enabled(std::size_t monitor_index) noexcept {
    constexpr std::size_t kMaxCachedMonitors = 16;
    constexpr std::uint64_t kHdrCacheMs = 2000;
    struct HdrCache {
        std::mutex mutex;
        std::array<bool, kMaxCachedMonitors> hdr{};
        std::size_t count{};
        std::uint64_t updated_ms{};
    };
    static HdrCache cache;
    if (monitor_index >= kMaxCachedMonitors) return false;
    try {
        std::lock_guard lock(cache.mutex);
        const auto now_ms = GetTickCount64();
        if (cache.updated_ms != 0 && (now_ms - cache.updated_ms) < kHdrCacheMs) {
            return monitor_index < cache.count ? cache.hdr[monitor_index] : false;
        }
        cache.hdr.fill(false);
        cache.count = 0;
        cache.updated_ms = now_ms;

        struct MonitorList {
            wchar_t names[kMaxCachedMonitors][CCHDEVICENAME]{};
            std::size_t count{};
        } list{};

        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hmon, HDC, LPRECT, LPARAM dwData) -> BOOL {
            auto* out = reinterpret_cast<MonitorList*>(dwData);
            if (out->count >= kMaxCachedMonitors) return FALSE;
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof(MONITORINFOEXW);
            if (GetMonitorInfoW(hmon, &mi)) {
                wcsncpy_s(out->names[out->count], CCHDEVICENAME, mi.szDevice, _TRUNCATE);
                ++out->count;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&list));

        cache.count = list.count;
        if (list.count == 0) return false;

        Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) return false;
        for (UINT adapter_idx = 0;; ++adapter_idx) {
            Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
            if (FAILED(factory->EnumAdapters1(adapter_idx, &adapter))) break;
            for (UINT output_idx = 0;; ++output_idx) {
                Microsoft::WRL::ComPtr<IDXGIOutput> output;
                if (FAILED(adapter->EnumOutputs(output_idx, &output))) break;
                Microsoft::WRL::ComPtr<IDXGIOutput6> output6;
                if (FAILED(output.As(&output6)) || !output6) continue;
                DXGI_OUTPUT_DESC1 desc{};
                if (FAILED(output6->GetDesc1(&desc))) continue;
                const bool is_hdr = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                for (std::size_t i = 0; i < list.count; ++i) {
                    if (std::wcscmp(desc.DeviceName, list.names[i]) == 0) {
                        cache.hdr[i] = is_hdr;
                    }
                }
            }
        }
        return monitor_index < cache.count ? cache.hdr[monitor_index] : false;
    } catch (...) {
        return false;
    }
}

bool initialize_graphics_labels(std::uintptr_t base, bool authored_offline) {
    if (!authored_offline) return false;
    if (state.active.load(std::memory_order_acquire)) return state.base == base;
    try {
        if (reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) != base) return false;
        std::array<wchar_t, 32768> path{};
        const auto size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (!size || size >= path.size()) return false;
        launcher::validate_game_file(path.data());
        std::array<unsigned char, labels::tier_rebuild_prefix.size()> actual_rebuild{};
        std::array<unsigned char, labels::tier_update_prefix.size()> actual_update{};
        std::array<unsigned char, labels::string_assign_prefix.size()> actual_assign{};
        std::array<unsigned char, labels::tier_set_user_setting_prefix.size()> actual_set_setting{};
        std::array<unsigned char, labels::tier_erase_user_setting_prefix.size()> actual_erase_setting{};
        if (!read(base + labels::tier_rebuild, actual_rebuild) || actual_rebuild != labels::tier_rebuild_prefix ||
            !read(base + labels::tier_update, actual_update) || actual_update != labels::tier_update_prefix ||
            !read(base + addr::engine::string_assign, actual_assign) || actual_assign != labels::string_assign_prefix ||
            !read(base + labels::tier_set_user_setting, actual_set_setting) || actual_set_setting != labels::tier_set_user_setting_prefix ||
            !read(base + labels::tier_erase_user_setting, actual_erase_setting) || actual_erase_setting != labels::tier_erase_user_setting_prefix) return false;
        state.base = base;
        state.tier_update.store(reinterpret_cast<TierUpdate>(base + labels::tier_update), std::memory_order_release);
        state.assign.store(reinterpret_cast<Assign>(base + addr::engine::string_assign), std::memory_order_release);
        state.set_user_setting.store(reinterpret_cast<SetUserSetting>(base + labels::tier_set_user_setting), std::memory_order_release);
        state.erase_user_setting.store(reinterpret_cast<EraseUserSetting>(base + labels::tier_erase_user_setting), std::memory_order_release);
        auto* target = reinterpret_cast<void*>(base + labels::tier_rebuild);
        void* original{};
        if (hook_prepare(target, reinterpret_cast<void*>(&rebuild), &original) != HookOk) return false;
        state.original.store(reinterpret_cast<Rebuild>(original), std::memory_order_release);
        if (hook_enable(target) != HookOk) {
            state.original.store(nullptr, std::memory_order_release);
            hook_remove(target);
            return false;
        }

        // Hook TierManager::set_user_setting so live edits made in Settings -> Graphics
        // are observed even before the game flushes settings to disk.
        auto* set_target = reinterpret_cast<void*>(base + labels::tier_set_user_setting);
        void* set_original{};
        if (hook_prepare(set_target, reinterpret_cast<void*>(&hooked_set_user_setting), &set_original) == HookOk) {
            state.set_user_setting.store(reinterpret_cast<SetUserSetting>(set_original), std::memory_order_release);
            if (hook_enable(set_target) != HookOk) {
                state.set_user_setting.store(reinterpret_cast<SetUserSetting>(base + labels::tier_set_user_setting), std::memory_order_release);
                hook_remove(set_target);
            }
        }
        state.active.store(true, std::memory_order_release);
        return true;
    } catch (...) { return false; }
}
}
