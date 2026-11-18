#include "native_menu.h"
#include "native_menu_internal.h"
#if defined(DINGOSDK_DEV_TOOLS)
#include "native_menu_dump.h"
#endif
#include "throwdown_menu.h"
#include "Extension/UI/own_ui_writes.h"
#include "Extension/UI/score_line_hud.h"
#include "ui_sound.h"
#include "Extension/Multiplayer/Session/session.h"
#include "Extension/Multiplayer/Hud/game_ui_state.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/launcher_support.h"
#include "Extension/Profile/local_profile_runtime.h"
#include "Extension/Splitscreen/splitscreen_service.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/engine.h"
#include "Engine/Game/Build/20260929/native_menu.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <set>

namespace dingosdk::multiplayer {
using namespace menu_data;
using namespace native_menu_detail;
namespace {
using menu_view::page_count, menu_view::tools_page;
// ReSkate has no store: while its tabs are in, the native Store tab is taken out, and it is put
// back before our models are released. Native tabs are found by their label, not index.
constexpr std::string_view store_tab_label = "ID_MENU_STORE", social_tab_label = "ID_MENU_SOCIAL";
constexpr unsigned social_tab_index = 4; // Before the Store is removed.
constexpr std::array<unsigned, page_count> page_slots{0, 1, 2};
// The Store item taken out of the pause menu, its index there, and that menu.
struct RemovedStore { Value item; unsigned index{}; Handle core{}; Address manager{};std::uint32_t key{}; };
RemovedStore removed_store;
// When insert() last left a copy of that Store item last in the menu (0: not there); trim_store drops it.
std::uint64_t store_last_since{};
thread_local State* current_state{};
std::uint32_t menu_key() { return our_key + state().slot * 0x100; }
std::mutex callbacks_mutex;
overlay::CallbacksV3 tools_callbacks{};
MenuLifetime lifetime;
void status(std::string message) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    if (s.status == message) return;
    s.status = std::move(message);
    logging::write(logging::Level::info, logging::Channel::ui, s.status);
}
template<unsigned Slot, std::size_t Index> void activate() noexcept {
    if (lifetime.blocked()) return;
    auto& s = page_state(Slot);
    if (Index >= s.action_count.load(std::memory_order_acquire)) return;
    try {
        // Under the lock: a render pass can hand this slot to another command.
        std::lock_guard lock(s.mutex);
        const auto& action = s.actions[Index].action;
        if (action.generation != s.generation.load(std::memory_order_acquire)) return;
        if (s.pending.size() < 8) s.pending.push_back(action);
    } catch (...) { }
}
template<unsigned Slot, std::size_t... I> auto callbacks(std::index_sequence<I...>) {
    return std::array{&activate<Slot, I>...};
}
} // namespace
namespace native_menu_detail {
State& page_state(unsigned slot) {
    static auto* values = new std::array<State, page_count>;
    return (*values)[slot];
}
State& state() { return current_state ? *current_state : page_state(0); }
Address action(const Context& context, std::string command, std::string argument) {
    auto& s = state();
    const auto generation = s.generation.load();
    const auto count = s.action_count.load();
    const auto slot = action_slot(count, max_actions, [&](std::size_t i) -> const Action& { return s.actions[i].action; },
        command, argument, s.pass);
    require(slot.has_value(), "Native menu action limit reached; restart to refresh the menu.");
    auto& result = s.actions[*slot];
    const bool unused = *slot == count;
    if (unused) {
        static const std::array functions{callbacks<0>(std::make_index_sequence<max_actions>{}),
            callbacks<1>(std::make_index_sequence<max_actions>{}), callbacks<2>(std::make_index_sequence<max_actions>{})};
        // Native void-action descriptor used by this build. Only the invokers are
        // replaced; it is never added to the game's global function registry.
        const auto prototype = context.base + addr::native_menu::action_prototype;
        require(read<Address>(prototype + 0x40) == context.base + addr::native_menu::action_invoker &&
                read<std::uint8_t>(prototype + 0x68) == 0,
                "Native menu action ABI differs.");
        require(memory::read_bytes(prototype, result.descriptor.data(), result.descriptor.size()), "Native menu action template is unavailable.");
        const auto function = reinterpret_cast<Address>(functions[s.slot][count]);
        for (const auto offset : {0x30, 0x40, 0x48}) std::memcpy(result.descriptor.data() + offset, &function, sizeof(function));
        result.info = reinterpret_cast<Address>(result.descriptor.data());
    }
    {
        // activate() reads the slot on the game's own thread.
        std::lock_guard lock(s.mutex);
        if (unused || result.action.command != command || result.action.argument != argument) {
            result.action.command = std::move(command);
            result.action.argument = std::move(argument);
        }
        result.action.generation = generation;
        result.action.pass = s.pass;
    }
    if (unused) s.action_count.store(count + 1, std::memory_order_release);
    return reinterpret_cast<Address>(&result.info);
}
Address blueprint(std::string_view name) {
    const auto& assets = state().assets;
    const auto found = assets.find(name);
    if (found == assets.end()) throw std::runtime_error("Widget not loaded: " + std::string(name));
    require(read<Address>(found->second + 8) == state().base + addr::native_menu::widget_blueprint_type,
            "Native menu widget asset has expired.");
    return found->second;
}
Value make(const Context& context, Schema schema) {
    auto& s = state();
    // The menu root's generation is part of our identity. A later pause-menu
    // instance cannot accidentally acquire another instance's page or inputs.
    const auto value = context.create(schema, (s.owner ^ 0x52534d5000000000ULL) + s.slot * 0x100000 + s.next_id++);
    s.owned_models.track(value);
    return value;
}
} // namespace native_menu_detail
namespace {
void render(const Context& context, const MultiplayerModel& model) {
    auto& s = state();
    ++s.pass;
    // Both pages are drawn by the overlay (Extension/UI/Overlay/hub_page.cpp), their tabs too:
    // here each is one body with nothing in it.
    s.section = Section::browser;
    render_section(context, model, Section::browser);
}
void ensure_body(const Context& context) {
    auto& s = state();
    const auto list = context.path(s.page, {content, items});
    unsigned count{}, stride{};
    const auto current = context.array(list, section_count, count, stride);
    require(stride == stack_item.size, "Native page body schema differs.");
    if (count == s.section_total) return;
    std::vector<std::byte> bytes(stack_item.size * s.section_total);
    for (unsigned i = 0; i < s.section_total; ++i)
        require(memory::read_bytes(context.address(s.bodies[i]), bytes.data() + i * stack_item.size, stack_item.size), "Native menu body is unavailable.");
    context.array(list, bytes, s.section_total);
    context.set(context.path(s.page, {content, 0x18f8355b}), static_cast<int>(s.section));
    context.set(context.path(s.page, {content, 0x55511280}), static_cast<int>(s.section));
}
std::vector<std::byte> removed_store_bytes(const Context& context) {
    require(removed_store.manager==context.manager && removed_store.item.handle &&
            context.type_of(removed_store.item.handle)==removed_store.item.type,
            "Retained native Store item has expired.");
    std::vector<std::byte> result(stack_item.size);
    require(memory::peek_bytes(context.address(removed_store.item),result.data(),result.size()),
            "Retained native Store item is unavailable.");
    return result;
}
void tab_label(const Context& context, Value item, const std::string& name, std::uint32_t key) {
    const auto tab = context.field(item, tab_data);
    context.text(context.path(tab, {label, text_field}), name);
    const auto info = make(context, {0xb50f9e3a, 48});
    context.set(context.field(tab, 0x87a8a504), Ref{0, info.handle});
    context.text(context.field(info, 0x1c1d36ea), name);
    context.text(context.field(info, 0xe538148f), "ReSkate.Multiplayer." + name);
    context.set(context.field(info, 0xd0f2dee5), key);
}
std::optional<unsigned> find_tab(const Context& context, Value list, unsigned count, std::string_view name) {
    for (unsigned i = 0; i < count; ++i)
        if (context.text(context.path(context.element(list, i), {tab_data, label, text_field}), 64) == name) return i;
    return {};
}
unsigned social_index(const Context& context, Value menu) {
    const auto list = context.path(menu, {content, items});
    unsigned count{}, stride{};
    context.array(list, 16, count, stride);
    const auto found = find_tab(context, list, count, social_tab_label);
    if (found) return *found;
    // When Social is absent (offline mode / guest), fall back to any valid resident page
    const auto page_type = context.type(page);
    for (unsigned i = 0; i < count; ++i) {
        try {
            const auto item = context.element(list, i);
            const auto widget = read<Widget>(context.address(context.field(item, content)));
            if (widget.data.handle && context.type_of(widget.data.handle) == page_type) return i;
        } catch (...) {}
    }
    return count > 1 ? 1 : 0;
}
// Each time the pause menu opens the game rebuilds its native tabs (new keys,
// the Store back in place) without ours and selects its default slot. Remember
// the last ReSkate tab the player had open; when our tabs have gone missing,
// keep that memory and select it again once they are re-inserted. Only one
// page slot runs this; the tab stack is shared.
// The pause menu's top bar shows the player's wallets (San Van Bucks,
// Influence) through one presenter on the menu core. ReSkate has no store and
// the wallets' icons live on the retired CDN, so they draw as empty boxes:
// publish an empty presenter instead. Checked each tick; cheap when already empty.
constexpr std::uint32_t top_bar_currency = 0x75320e5f;
void hide_top_bar_currency(const Context& context, Value menu) {
    const auto field = context.field(menu, top_bar_currency);
    const auto current = read<Widget>(context.address(field));
    if (current.blueprint || current.data.record || current.data.handle) context.set(field, Widget{});
}
} // namespace
void update_hub(const Context& context);
bool update_hub_front_page(const Context& context, Value menu, bool in_menu);
// The game's menu room behind the Mod Manager tab, when `ui modbackdrop` asks for it (native_backdrop.cpp).
void update_mod_backdrop(const Context& context, bool mod_manager_shown, bool in_menu);
bool hub_title_blanked() noexcept;
void restore_hub_title(const Context& context) noexcept;
namespace {
// Which of ReSkate's pages is on screen, for the overlay (native_menu_page): when one was last
// seen selected with the pause menu up (GetTickCount64; 0: not now), and which.
std::atomic<std::uint64_t> page_seen{};
std::atomic<int> page_shown{}; // 0: Multiplayer, 1: Mod Options, 2: Mod Manager, overlay::hub_home_section: the game's HUB
std::atomic<bool> game_in_menu{};
std::atomic<bool> back_wanted{}; // hold_native_menu_back
std::atomic<int> page_wanted{-1}; // show_native_menu_page
// Selects the tab of ReSkate's page `slot`, as restore_last_tab does when the menu reopens.
void select_page(const Context& context, Value menu, unsigned slot, bool say = true) {
    const auto list = context.path(menu, {content, items});
    unsigned count{}, stride{};
    const auto values = context.array(list, 16, count, stride);
    if (stride != stack_item.size) return;
    for (unsigned i = 0; i < count; ++i) {
        std::uint32_t key{};
        std::memcpy(&key, values.data() + i * stride + 0x568, 4);
        if (key != our_key + slot * 0x100) continue;
        context.set(context.path(menu, {content, 0x18f8355b}), static_cast<int>(i));
        context.set(context.path(menu, {content, 0x55511280}), static_cast<int>(i));
        if (say) logging::printf(logging::Level::info, logging::Channel::ui, "Pause menu: went to ReSkate tab %u from the front page.", i);
        return;
    }
}
// Returns the key of the tab the pause menu has selected (0: none of ours can be told).
std::uint32_t restore_last_tab(const Context& context, Value menu) {
    static std::uint32_t remembered{};
    static bool reopening{};
    static int previous = -2;
    const auto list = context.path(menu, {content, items});
    const auto target = context.path(menu, {content, 0x18f8355b});
    unsigned count{}, stride{};
    const auto values = context.array(list, 16, count, stride);
    if (stride != stack_item.size) return 0;
    const auto key_at = [&](int index) {
        std::uint32_t key{};
        if (index >= 0 && static_cast<unsigned>(index) < count) std::memcpy(&key, values.data() + index * stride + 0x568, 4);
        return key;
    };
    const auto owned = [](std::uint32_t key) {
        return key >= our_key && key < our_key + page_count * 0x100 && (key - our_key) % 0x100 == 0;
    };
    bool present{};
    for (unsigned i = 0; i < count; ++i) present |= owned(key_at(static_cast<int>(i)));
    if (!present) { reopening = true; previous = -2; return 0; }
    const auto selected = read<int>(context.address(target));
    if (reopening) {
        reopening = false;
        for (unsigned i = 0; remembered && i < count; ++i)
            if (key_at(static_cast<int>(i)) == remembered) {
                if (static_cast<int>(i) != selected) {
                    context.set(target, static_cast<int>(i));
                    context.set(context.path(menu, {content, 0x55511280}), static_cast<int>(i));
                    logging::printf(logging::Level::info, logging::Channel::ui, "Pause menu reopened on ReSkate tab %u.", i);
                }
                previous = static_cast<int>(i);
                return key_at(static_cast<int>(i));
            }
    }
    if (selected != previous) {
        previous = selected;
        if (selected >= 0) remembered = owned(key_at(selected)) ? key_at(selected) : 0;
    }
    return key_at(selected);
}
void build_back_action(const Context& context, State& s);
// The Mod Manager's Back while a mod's page is open: active, with no input and no navigation, so it
// swallows Escape and B (see build_back_action) and the overlay takes them; given back otherwise.
void hold_back(const Context& context, State& s, bool held) {
    if (!held) {
        build_back_action(context, s);
        return;
    }
    const auto base = context.path(s.page, {0x10810f0b, button_field, 0xa704272a, 0xc52416ef, 0xa704272a});
    const auto back = context.field(base, 0xa2b71c93);
    context.set(context.field(back, 0x3d00de27), Address{});
    context.text(context.field(back, 0xb1e14cd6), "");
    context.set(context.field(base, 0x4b3146e9), true);
    s.back_held = true;
}
// Page Back is a button action: input UI_Back, navigation "ToggleMenu", no
// delegate, handled by the shared navigation handler. An active action with
// neither swallows Escape/controller B. Build it directly rather than copying
// Map's: the game rebuilds Map's page on every open, and a copy taken before
// that page is filled in leaves Back inert. Rebuilt whenever our tabs return.
void build_back_action(const Context& context, State& s) {
    const auto base = context.path(s.page, {0x10810f0b, button_field, 0xa704272a, 0xc52416ef, 0xa704272a});
    const auto back = context.field(base, 0xa2b71c93);
    const Address back_input = named_asset(context, blueprint("UI/Foundations/Templates/Page/Page_Widget"),
                                           "Configurations/Input/UI/UI_Back");
    if (!back_input) { status("Native menu: Back input unavailable; waiting for Map's page."); return; }
    context.set(context.field(back, 0x3d00de27), back_input);
    context.text(context.field(back, 0xb1e14cd6), "ToggleMenu");
    context.set(context.field(base, 0x4b3146e9), true);
    s.back_held = false;
}
void insert(const Context& context) {
    auto& s = state();
    const auto list = context.path(s.core, {content, items});
    unsigned count{}, stride{};
    auto values = context.array(list, 16, count, stride);
    require(stride == stack_item.size && count >= 5 && count < 16, "Native pause menu stack differs.");
    std::vector<std::uint32_t> keys(count);
    for (unsigned i = 0; i < count; ++i) std::memcpy(&keys[i], values.data() + i * stride + 0x568, 4);
    for (unsigned i = 0; i < count; ++i) {
        std::uint32_t key{}; std::memcpy(&key, values.data() + i * stride + 0x568, 4);
        if (key == menu_key()) {
            const auto existing = context.element(list, i);
            const auto widget = read<Widget>(context.address(context.field(existing, content)));
            if (widget.data.handle != s.page.handle) context.copy(existing, context.address(s.menu_item));
            else for (const auto hash : {0xd4f0f044U, 0xbc92d1faU, 0xa3c18619U})
                context.copy(context.path(existing, {tab_data, hash}), context.address(context.path(s.menu_item, {tab_data, hash})));
            return;
        }
    }
    bool has_tools{};
    { std::lock_guard callbacks_lock(callbacks_mutex); has_tools = tools_callbacks.read_model != nullptr; }
    const bool offline = launcher::offline_mode() && !splitscreen::is_guest();
    const bool allow_mp = !is_native_menu_option_disabled("Multiplayer") && !is_native_menu_option_disabled("Splitscreen");
    const auto missing = menu_view::missing_tabs(keys, our_key, has_tools, !offline && allow_mp, splitscreen::is_guest());
    // Offline, the Multiplayer tab whose key ends the scan above never exists.
    if (offline && missing.empty()) return;
    // Prepare both pages before exposing either. Their initial insertion is
    // atomic and ordered; never reorder live stack items or their focus bindings.
    for (const auto slot : missing) {
        const auto& candidate = page_state(slot);
        if (candidate.core.handle != s.core.handle || !candidate.page.handle || !candidate.menu_item.handle ||
            context.type_of(candidate.page.handle) != candidate.page.type) return;
    }
    require(count + missing.size() <= 16, "Native pause menu has no room for ReSkate tabs.");
    // Take the Store item out. Pause-menu detection needs at least five items in the stack, so
    // only together with ours.
    bool store_last{};
    if (const auto store = find_tab(context, list, count, store_tab_label);
        store && !missing.empty() && count - 1 + missing.size() >= 5) {
        const auto at = values.begin() + static_cast<std::ptrdiff_t>(*store) * stride;
        // The live Store row is about to disappear. Its TabData includes
        // owned strings/delegates/texture arrays, so retain one typed row for
        // this menu instead of keeping borrowed bytes until level teardown.
        const auto checkpoint=s.owned_models.checkpoint();
        auto retained=removed_store.item;
        if(removed_store.manager!=context.manager || removed_store.core!=s.core.handle ||
           !retained.handle || context.type_of(retained.handle)!=retained.type)retained={};
        try {
            if(!retained.handle)retained=make(context,stack_item);
            context.copy(retained,context.address(context.element(list,*store)));
        } catch(...) {
            s.owned_models.rollback(checkpoint,[&](Value value){context.destroy(value);});
            throw;
        }
        const auto key_offset=context.member(context.type(stack_item),key_field).offset;
        std::uint32_t store_key{};
        std::memcpy(&store_key,values.data()+std::size_t{*store}*stride+key_offset,sizeof(store_key));
        removed_store = {retained, *store, s.core.handle, context.manager, store_key};
        values.erase(at, at + stride);
        --count;
        // The game has already opened the page at its selected index, which it keeps
        // from the player's last visit, before ours were back. Taking the Store out
        // changes the tab at that index if it is the Store's or later, and the stack
        // then shows the new tab's page only if its length changes too: online the
        // Multiplayer tab makes it longer, but offline Mod Options just takes the
        // Store's place, and the old page stays up, blank, with Back dead. Then keep
        // a copy of the Store item last for now, so the length changes, and drop it
        // once the stack has seen that (trim_store).
        const auto selected = read<int>(context.address(context.path(s.core, {content, 0x18f8355b})));
        store_last = missing.size() == 1 && selected >= static_cast<int>(*store);
    }
    if (splitscreen::is_guest()) {
        std::vector<std::byte> guest_values;
        unsigned guest_count = 0;

        for (unsigned i = 0; i < count; ++i) {
            std::string label_str;
            try {
                const auto item = context.element(list, i);
                const auto tab = context.field(item, tab_data);
                label_str = context.text(context.path(tab, {label, text_field}), 64);
            } catch (...) {}
            logging::printf(logging::Level::info, logging::Channel::ui,
                "[Splitscreen] Native pause tab %u: '%s'", i, label_str.c_str());
        }

        // 1. Native Tab 0: Map
        if (count > 0) {
            std::string label_str;
            try {
                const auto item = context.element(list, 0);
                const auto tab = context.field(item, tab_data);
                label_str = context.text(context.path(tab, {label, text_field}), 64);
            } catch (...) {}
            if (!is_native_menu_option_disabled(label_str) && !is_native_menu_option_disabled("Map")) {
                const auto item_begin = values.begin();
                guest_values.insert(guest_values.end(), item_begin, item_begin + stride);
                ++guest_count;
            }
        }

        // 2. Splitscreen Tab (slot 0)
        for (const auto slot : missing) {
            if (is_native_menu_option_disabled("Splitscreen") || is_native_menu_option_disabled("Multiplayer")) continue;
            auto& owned = page_state(slot);
            const auto old_size = guest_values.size();
            guest_values.resize(old_size + stride);
            require(memory::read_bytes(context.address(owned.menu_item), guest_values.data() + old_size, stride),
                    "Native menu item is unavailable.");
            ++guest_count;
        }

        // 3. Native Tab: Skater Customization
        // Native tab 2 in Skate is Skater Customization (CAS).
        unsigned skater_idx = 2;
        for (unsigned i = 1; i < count; ++i) {
            std::string label_str;
            try {
                const auto item = context.element(list, i);
                const auto tab = context.field(item, tab_data);
                label_str = context.text(context.path(tab, {label, text_field}), 64);
            } catch (...) {}
            if (splitscreen::is_tab_allowed_for_guest(label_str) &&
                !is_native_menu_option_disabled(label_str) &&
                label_str.find("Map") == std::string::npos &&
                label_str.find("MAP") == std::string::npos &&
                label_str.find("World") == std::string::npos) {
                skater_idx = i;
                break;
            }
        }

        if (skater_idx < count) {
            std::string label_str;
            try {
                const auto item = context.element(list, skater_idx);
                const auto tab = context.field(item, tab_data);
                label_str = context.text(context.path(tab, {label, text_field}), 64);
            } catch (...) {}
            if (!is_native_menu_option_disabled(label_str) && !is_native_menu_option_disabled("Skater Customization")) {
                const auto item_begin = values.begin() + static_cast<std::ptrdiff_t>(skater_idx * stride);
                guest_values.insert(guest_values.end(), item_begin, item_begin + stride);
                ++guest_count;
            }
        }

        values = std::move(guest_values);
        count = guest_count;
        context.array(list, values, count);
    } else {
        std::vector<std::byte> filtered_values;
        unsigned filtered_count = 0;
        for (unsigned i = 0; i < count; ++i) {
            std::string label_str;
            try {
                const auto item = context.element(list, i);
                const auto tab = context.field(item, tab_data);
                label_str = context.text(context.path(tab, {label, text_field}), 64);
            } catch (...) {}
            if (!is_native_menu_option_disabled(label_str)) {
                const auto item_begin = values.begin() + static_cast<std::ptrdiff_t>(i * stride);
                filtered_values.insert(filtered_values.end(), item_begin, item_begin + stride);
                ++filtered_count;
            }
        }
        values = std::move(filtered_values);
        count = filtered_count;

        static constexpr std::array<const char*, page_count> page_tab_names{"Multiplayer", "Mod Options", "Mod Manager"};
        for (const auto slot : missing) {
            if (slot < page_tab_names.size() && is_native_menu_option_disabled(page_tab_names[slot])) continue;
            auto& owned = page_state(slot);
            const auto old_size = values.size(); values.resize(old_size + stride);
            require(memory::read_bytes(context.address(owned.menu_item), values.data() + old_size, stride),
                    "Native menu item is unavailable.");
            ++count;
        }
        if (store_last && !is_native_menu_option_disabled("Store")) {
            const auto retained=removed_store_bytes(context);
            values.insert(values.end(), retained.begin(), retained.end());
            ++count;
            store_last_since = GetTickCount64();
        }
        context.array(list, values, count);
    }
    // The menu was reopened (our tabs had gone): refresh every page's Back.
    for (unsigned slot = 0; slot < page_count; ++slot) {
        auto& page_owner = page_state(slot);
        if (page_owner.core.handle == s.core.handle && page_owner.page.handle &&
            context.type_of(page_owner.page.handle) == page_owner.page.type) {
            const auto* previous = current_state;
            current_state = &page_owner;
            try { build_back_action(context, page_owner); } catch (...) {}
            current_state = const_cast<State*>(previous);
        }
    }
    // StackTabs observes Content.Items and creates its focus bindings. Existing
    // tab models, identities and callbacks remain in their original order.
}
// The copy is the item last in the stack with the removed Store's key.
bool is_store_copy(std::span<const std::byte> item) {
    if(!removed_store.item.handle || item.size()!=stack_item.size)return false;
    std::uint32_t key{};std::memcpy(&key,item.data()+0x568,sizeof(key));
    return key==removed_store.key;
}
// Drops the Store copy insert() left last, a few frames after the stack saw it there.
void trim_store(const Context& context, Value menu) {
    if (!store_last_since || GetTickCount64() < store_last_since + 50) return;
    const auto list = context.path(menu, {content, items});
    unsigned count{}, stride{};
    auto values = context.array(list, 16, count, stride);
    store_last_since = 0;
    // Not there: the game rebuilt its tabs, the Store back in place, as the menu reopened.
    if (stride != stack_item.size || count < 6 || removed_store.manager!=context.manager ||
        removed_store.core!=menu.handle || !is_store_copy(std::span(values).last(stride))) return;
    const auto target = context.path(menu, {content, 0x18f8355b});
    const auto selected = read<int>(context.address(target));
    if (selected == static_cast<int>(count - 1)) {
        context.set(target, static_cast<int>(count - 2));
        context.set(context.path(menu, {content, 0x55511280}), static_cast<int>(count - 2));
    }
    values.resize(values.size() - stride);
    context.array(list, values, count - 1);
    logging::printf(logging::Level::info, logging::Channel::ui,
        "Pause menu reopened on tab %d with a Store copy last for a moment.", selected);
}
Value owned_style(const Context& context, const char* name, Schema schema) {
    const auto found = state().assets.find(name);
    if (found == state().assets.end()) throw std::runtime_error(std::string("Native menu style has not loaded yet: ") + name);
    const auto record = found->second;
    require(read<Address>(record + 8) == context.base + addr::native_menu::asset_record_type &&
        read<Address>(record + 0x18) == context.type(schema), "Native menu style schema differs.");
    const auto value = make(context, schema);
    context.copy(value, read<Address>(record + 0x20));
    return value;
}
Value make_list(const Context& context, float item_height = 192.f) {
    const auto list = make(context, linear_list);
    context.array(context.field(list, 0x67223da7), std::vector<Ref>{});
    context.set(context.field(list, 0x55ca89f4), blueprint("UI/Foundations/Components/Lists/Shared/AnchoredContentPresenterListItem_Widget"));
    context.set(context.field(list, 0x19ff199a), item_height);
    context.set(context.field(list, 0xebca7354), 32.f);
    context.set(context.field(list, 0x4cb61cac), 1);
    context.set(context.field(list, 0x4554761c), true);
    context.set(context.field(list, 0x8bbf7d67), true); // Scroll with wheel/focus; avoid permanent rails.
    context.set(context.field(list, 0xafe8434b), true); // Scroll bar (believed; set on few native lists).
    context.set(context.field(list, 0xc33d3081), true); // RememberFocusedIndex.
    return list;
}
void initialize(const Context& context, Root root, const MultiplayerModel& model) {
    auto& s = state();
    s.generation.fetch_add(1, std::memory_order_acq_rel);
    s.core = root.model; s.owner = root.model.handle; s.next_id = 1;
    s.rows.clear(); for (auto& displayed : s.displayed) displayed.clear(); s.feedback.clear();
    for (auto& nodes : s.fixed_rows) nodes.clear(); s.selected_player.clear();
    s.copy_code_requested = false;
    s.protected_lobby.clear(); s.feedback_until = 0; s.was_active = false; s.browsing = false;
    s.browser = {}; s.section = Section::browser;
    s.assets.clear();
    for (unsigned slot = 0; slot < page_count && s.assets.empty(); ++slot) {
        const auto& other = page_state(slot);
        if (slot != s.slot && other.manager == context.manager && other.core.handle == root.model.handle &&
            other.page.handle && context.type_of(other.page.handle) == other.page.type) s.assets = other.assets;
    }
    if (s.assets.empty()) s.assets = blueprints(context, root.model);
    // Validate every required widget before exposing the new tab.
    for (const auto* name : {"UI/Foundations/Templates/Page/Page_Widget",
        "UI/Foundations/Components/Lists/LinearList/Widget/LinearList_Widget",
        "UI/Foundations/Components/Lists/Shared/AnchoredContentPresenterListItem_Widget",
        "UI/Foundations/Components/Buttons/LabelButton/LabelButton_Widget",
        "UI/Foundations/Components/Text/InputField/InputField_Widget",
        "UI/Foundations/Components/Text/Label/Widget/Label_Widget", anchored_widget, horizontal_widget, vertical_widget}) blueprint(name);
    s.menu_style = owned_style(context, "ButtonStyleList/TileButton.RoughPartial.Default", {0x3d13ff54, 120});
    s.primary_style = owned_style(context, "ButtonStyleList/ButtonStyle.CTA.Hero", {0x3d13ff54, 120});
    // Hero's authored focus fill is empty. Give our copy the native blue focus
    // treatment while retaining its yellow idle fill; shared styles stay intact.
    const auto focus_field = context.member(s.menu_style.type, 0x343abac3);
    const auto focused_field = context.member(focus_field.type, 0xf622ea66);
    const auto native_row_style = read<Address>(s.assets.at("ButtonStyleList/TileButton.RoughPartial.Default") + 0x20);
    context.copy(context.path(s.primary_style, {0x343abac3, 0xf622ea66}),
                 native_row_style + focus_field.offset + focused_field.offset);
    s.page = make(context, page); s.menu_item = make(context, stack_item);
    // Social's authored page layout is already resident. Borrow it through a
    // typed reference rather than waiting for an unrelated page style to load.
    const auto social_widget = read<Widget>(context.address(context.field(
        context.element(context.path(s.core, {content, items}), social_index(context, s.core)), content)));
    const Value social{social_widget.data.handle, context.type_of(social_widget.data.handle)};
    require(social.type == s.page.type, "Native Social page is unavailable.");
    context.copy(context.field(s.page, 0x22705a14), context.address(context.field(social, 0x22705a14)));
    // A translucent black backdrop over the paused game. The style is our own
    // copy (released with the page), so the shared native style is untouched.
    constexpr Schema background_style{0x9f5f4db5, 64};
    Value backdrop_style;
    try { backdrop_style = owned_style(context, "BackgroundStylesList/BackgroundStyle.Black.Opaque", background_style); }
    catch (const std::exception&) { backdrop_style = owned_style(context, "BackgroundStylesList/BackgroundStyle.Dark", background_style); }
    context.set(context.field(backdrop_style, 0x87638719), false); // Opaque: off, so opacity applies.
    context.set(context.field(backdrop_style, 0x22092eae), 0.75f); // Opacity.
    const auto backdrop = make(context, {0x4d7e89f7, 32});
    context.set(context.field(backdrop, 0xff242844), 11);
    context.set(context.field(backdrop, 0xccf9c3c6), Ref{0, backdrop_style.handle});
    const auto backdrop_item = make(context, stack_item);
    context.set(context.field(backdrop_item, content), Widget{
        blueprint("UI/Foundations/Layers/Backgrounds/Background_Widget"), {0, backdrop.handle}});
    context.set(context.field(backdrop_item, key_field), menu_key() + 16);
    const auto backdrop_stack = context.field(s.page, 0x2d393a3a);
    context.copy(context.field(backdrop_item, 0xd78d240b),
                 context.address(context.field(backdrop_stack, 0x54c9abee)));
    std::vector<std::byte> backdrop_bytes(stack_item.size);
    require(memory::read_bytes(context.address(backdrop_item), backdrop_bytes.data(), backdrop_bytes.size()),
            "Native backdrop is unavailable.");
    context.array(context.field(backdrop_stack, items), backdrop_bytes, 1);
    context.set(context.field(backdrop_stack, 0x18f8355b), 0);
    context.set(context.field(backdrop_stack, 0x369babfe), true);
    context.set(context.field(backdrop_stack, 0x3b14d43c), false);
    context.set(context.field(backdrop_stack, 0x2a98baa3), false);
    build_back_action(context, s);
    static constexpr std::array<const char*, page_count> tab_names{"Multiplayer", "Mod Options", "Mod Manager"};
    // No big brushed title on ReSkate's pages: the icon bar above already names the page, and the
    // overlay (hub_page.cpp) starts its own tabs and body where the title was. The page model is
    // ReSkate's own, so the game's pages keep theirs. A single space, as the body's section label
    // has always been, rather than an empty string the game has never been given there.
    context.text(context.path(s.page, {0x3781b603, text_field}), " ");
    context.set(context.field(s.page, 0xe1d821a3), true);
    context.set(context.field(s.page, 0x616cb924), false);
    // One body for either page: the overlay draws the page and its tabs.
    const std::vector<const char*> sections{" "};
    s.section_total = static_cast<unsigned>(sections.size());
    std::vector<std::byte> body_bytes(stack_item.size * sections.size());
    for (unsigned i = 0; i < sections.size(); ++i) {
        const bool scrolling = scrolling_list(s.slot, i * 2), side_scrolling = scrolling_list(s.slot, i * 2 + 1);
        // Level lists (World, Custom Maps) use the taller rows of a first column.
        const bool level_list = i == 0 || (s.slot == tools_page && i == native_tools::custom_section);
        s.lists[i] = scrolling ? make_list(context, level_list ? 192.f : 112.f) : make(context, vertical_panel);
        s.side_lists[i] = side_scrolling ? make_list(context, 112.f) : make(context, vertical_panel);
        const auto columns = make(context, horizontal_panel);
        const auto partition = context.field(columns, 0x2f1e0746);
        context.set(context.field(partition, 0x51fa3f1c), 0.f);
        context.set(context.field(partition, 0x307f2934), 96.f);
        context.set(context.field(partition, 0x613f2c2), main_width + 48.f);
        context.set(context.field(partition, 0x4fdf869b), 0);
        context.set(context.field(columns, 0xf750f0a2), Widget{blueprint(scrolling ?
            "UI/Foundations/Components/Lists/LinearList/Widget/LinearList_Widget" : vertical_widget), {0, s.lists[i].handle}});
        context.set(context.field(columns, 0x29023866), Widget{blueprint(side_scrolling ?
            "UI/Foundations/Components/Lists/LinearList/Widget/LinearList_Widget" : vertical_widget), {0, s.side_lists[i].handle}});
        const auto body = s.bodies[i] = make(context, stack_item);
        context.set(context.field(body, content), Widget{blueprint(horizontal_widget), {0, columns.handle}});
        context.set(context.field(body, key_field), menu_key() + i + 1);
        // The native push operation supplies Transition. Direct publication
        // must initialize it too, or an active item still renders blank.
        context.copy(context.field(body, 0xd78d240b),
                     context.address(context.path(s.page, {content, 0x54c9abee})));
        tab_label(context, body, sections[i], menu_key() + i + 1);
        require(memory::read_bytes(context.address(body), body_bytes.data() + i * stack_item.size, stack_item.size), "Native menu body is unavailable.");
    }
    context.array(context.path(s.page, {content, items}), body_bytes, static_cast<unsigned>(sections.size()));
    context.set(context.path(s.page, {content, 0x18f8355b}), 0); // TargetIndex.
    context.set(context.path(s.page, {content, 0x55511280}), 0);
    context.set(context.path(s.page, {content, 0x369babfe}), true);
    context.set(context.path(s.page, {content, 0x3b14d43c}), true); // IsInteractable.
    context.set(context.path(s.page, {content, 0xc912aa1d}), false); // Prebuild all four sections.
    context.set(context.path(s.page, {content, 0x10db7267}), false); // Keep native widgets between tab switches.
    context.set(context.path(s.page, {content, 0x2a98baa3}), false); // Our page owns its content across widget teardown.
    context.set(context.field(s.menu_item, content), Widget{blueprint("UI/Foundations/Templates/Page/Page_Widget"), {0, s.page.handle}});
    context.set(context.field(s.menu_item, key_field), menu_key());
    context.copy(context.field(s.menu_item, 0xd78d240b),
                 context.address(context.path(s.core, {content, 0x54c9abee})));
    const std::string tab_name_to_use = (s.slot == 0 && splitscreen::is_guest()) ? "Splitscreen" : tab_names[s.slot];
    tab_label(context, s.menu_item, tab_name_to_use, menu_key());
    // Seed every state with an already-live native fallback: Social for
    // Multiplayer, Hub for ReSkate, and the Store's own art for the Mod Manager
    // (the Store tab ReSkate takes out; Hub's when it is gone already). Optional
    // art must never gate a page. Copy only visual fields; actions remain
    // attached to our own models.
    const auto core_items = context.path(s.core, {content, items});
    Value source_item = context.element(core_items, s.slot ? 1 : social_index(context, s.core));
    if (s.slot == menu_view::mods_page) {
        unsigned core_count{}, core_stride{};
        context.array(core_items, 16, core_count, core_stride);
        if (const auto store = find_tab(context, core_items, core_count, store_tab_label)) source_item = context.element(core_items, *store);
        else if (removed_store.manager == context.manager && removed_store.item.handle &&
                 context.type_of(removed_store.item.handle) == removed_store.item.type) source_item = removed_store.item;
    }
    const auto source_tab = context.field(source_item, tab_data);
    const auto target_tab = context.field(s.menu_item, tab_data);
    for (const auto hash : {0xd4f0f044U, 0xbc92d1faU, 0xa3c18619U})
        context.copy(context.field(target_tab, hash), context.address(context.field(source_tab, hash)));
    // Prefer the exact requested glyph, resolving it from the locked native
    // image registry rather than searching neighboring widget allocations.
    // (The Mod Manager asks for none: the Store's art is what it wants.)
    static constexpr std::array<const char*, page_count> idle_icons{"UI/Textures/Icons/HUB/img_Icon_SocialDefault_512",
        "UI/Textures/Skatepedia/img_Skatepedia_SkateTricks_Idle_1024", nullptr};
    static constexpr std::array<const char*, page_count> focused_icons{"UI/Textures/Icons/HUB/img_Icon_SocialFocused_512",
        "UI/Textures/Skatepedia/img_Skatepedia_SkateTricks_Focused_1024", nullptr};
    const auto* idle = idle_icons[s.slot];
    const auto* focused = focused_icons[s.slot];
    bool requested_icon{};
    if (idle && focused) {
        try { requested_icon = publish_tab_icons(context, target_tab, idle, focused); }
        catch (const std::exception&) { /* The authored fallback is already retained. */ }
        if (!requested_icon) logging::printf(logging::Level::info, logging::Channel::ui,
            "Native %s menu: using native fallback icons; optional pair unavailable: %s / %s",
            tab_names[s.slot], idle, focused);
    }
    render(context, model);
    insert(context);
    status(std::string("Native ") + tab_names[s.slot] + " menu: tab registered.");
}
} // namespace

void tick_page(std::uintptr_t base, bool loading) noexcept {
    auto& s = state();
    if (loading || !base || !game::native_data().models.create) {
        if (s.core.handle) { s.generation.fetch_add(1); s.core = {}; s.page = {}; s.rows.clear(); s.assets.clear(); s.next_scan = 0; s.next_retry = 0; }
        return;
    }
    const auto now = GetTickCount64();
    if (now < s.next_update || now < s.next_retry) return;
    s.next_update = now + 50;
    std::string card_request;
    std::optional<std::string> card_name;
    try {
        const auto ui = read<Address>(base + addr::engine::ui_manager);
        if (!ui) return;
        const auto manager = read<Address>(ui + 0x140);
        if (!manager) return;
        if (s.manager && s.manager != manager) {
            s.owned_models.manager_replaced();
            s.generation.fetch_add(1); s.core = {}; s.page = {}; s.next_scan = 0; s.next_retry = 0;
        }
        s.base = base; s.manager = manager;
        const Context context(base, manager);
        game::ModelWriteLock lock(manager);
        Root active;
        const auto populated = [&](Value candidate) {
            if (!candidate.handle || context.type_of(candidate.handle) != candidate.type) return false;
            const auto list = context.path(candidate, {content, items});
            const auto data = read<Address>(context.address(list));
            const auto count = data ? read<std::uint32_t>(data - 4) & 0x7fffffff : 0;
            return count >= 5 && count <= 16;
        };
        if (populated(s.core)) active = {s.core, context.address(s.core)};
        else if (now >= s.next_scan) {
            // All three page slots look for the same pause-menu core, and finding it copies the
            // whole model registry: one scan serves every slot for its 250 ms. A cached handle is
            // checked against its type again (populated) and its storage looked up afresh.
            static struct { Address manager{}; ULONGLONG at{}; std::vector<Root> roots; } shared;
            if (shared.manager != manager || now - shared.at >= 250) {
                shared.roots = context.roots({core.hash});
                shared.manager = manager;
                shared.at = now;
            }
            for (const auto& candidate : shared.roots) {
                if (populated(candidate.model)) { active = {candidate.model, context.address(candidate.model)}; break; }
            }
            if (!active.model.handle) s.next_scan = now + 250;
        }
        if (!active.model.handle) {
            // No pause menu (it closed for an apply, or the level was loaded again): the menu room
            // ReSkate showed behind the Mod Manager is put back now. Left on, it hid the world behind
            // a blank screen until the pause menu next opened.
            if (!s.slot) update_mod_backdrop(context, false, false);
            return;
        }
        trim_store(context, active.model);
        if (!s.slot) {
            // A tab asked for from the front page (show_native_menu_page). The game often puts its own
            // selection back straight after the first write (the HUB came back and it took a few
            // presses), so it is written again on each pass until that tab is the one shown, for a
            // second and a half at most.
            static int chasing = -1;
            static ULONGLONG chase_until{};
            if (const int wanted = page_wanted.exchange(-1); wanted >= 0 && wanted < static_cast<int>(page_count)) {
                chasing = wanted, chase_until = now + 1500;
                select_page(context, active.model, static_cast<unsigned>(wanted));
            } else if (chasing >= 0) {
                if (now > chase_until) {
                    logging::printf(logging::Level::warning, logging::Channel::ui, "Pause menu: the game kept its own tab over ReSkate tab %d.", chasing);
                    chasing = -1;
                } else {
                    select_page(context, active.model, static_cast<unsigned>(chasing), false);
                }
            }
            const auto shown_tab = restore_last_tab(context, active.model);
            if (chasing >= 0 && shown_tab == our_key + static_cast<unsigned>(chasing) * 0x100) chasing = -1;
            hide_top_bar_currency(context, active.model);
            update_hub(context);
            // Tell the overlay while this page is the one on screen: it draws the body.
            const bool ours = shown_tab >= our_key && shown_tab < our_key + page_count * 0x100 && (shown_tab - our_key) % 0x100 == 0;
            const unsigned shown_slot = ours ? (shown_tab - our_key) / 0x100 : 0;
            const auto& shown_page = page_state(shown_slot);
            bool on_screen = ours && game_in_menu.load(std::memory_order_relaxed) && shown_page.page.handle &&
                             context.type_of(shown_page.page.handle) == shown_page.page.type;
            // The game's side menu (pause pressed again) and what opens from it (Settings...) go
            // over the page without closing it: the page's focused index is -1 for that long,
            // and 0 or more while the page has the player. Not ours to draw over then.
            if (on_screen) {
                try {
                    // (The page's screen record, the part every screen of the game has, and in it the index.)
                    on_screen = read<int>(context.address(context.path(shown_page.page, {0xfafda1a6, 0x20a39d92, 0x6b01fd01}))) >= 0;
                } catch (const std::exception& e) {
                    // A page laid out another way: as before, and said once.
                    static bool said{};
                    if (!std::exchange(said, true)) logging::write(logging::Level::warning, logging::Channel::ui,
                        std::string("Native menu: the page's focus could not be read (") + e.what() + "); it stays up under the game's side menu.");
                } catch (...) {}
            }
            // The game's own HUB tab, with ReSkate's front page drawn over it (native_hub.cpp).
            const bool hub = update_hub_front_page(context, active.model, !ours && game_in_menu.load(std::memory_order_relaxed));
            // (Said at once when another page takes its place, not left to go stale.)
            page_shown.store(hub ? overlay::hub_home_section : static_cast<int>(shown_slot), std::memory_order_relaxed);
            update_mod_backdrop(context, ours && shown_slot == menu_view::mods_page, game_in_menu.load(std::memory_order_relaxed));
            page_seen.store(on_screen || hub ? now : 0, std::memory_order_relaxed);
        }
        if (s.slot == menu_view::mods_page && active.model.handle == s.core.handle && s.page.handle &&
            context.type_of(s.page.handle) == s.page.type && back_wanted.load(std::memory_order_relaxed) != s.back_held)
            hold_back(context, s, !s.back_held);
        bool pending{};
        { std::lock_guard pending_lock(s.mutex); pending = !s.pending.empty(); }
        if (active.model.handle == s.core.handle && s.page.handle && now < s.next_render && !pending &&
            context.type_of(s.page.handle) == s.page.type &&
            read<int>(context.address(context.path(s.page, {content, 0x18f8355b}))) == static_cast<int>(s.section)) return;
        const auto model = multiplayer::model();
        s.next_render = now + 200;
        if (active.model.handle != s.core.handle || !s.page.handle || context.type_of(s.page.handle) != s.page.type) {
            if (now < s.next_retry) return;
            s.next_retry = now + 500;
            initialize(context, active, model);
            s.next_retry = 0; s.failures = 0;
        } else {
            if (!s.slot) process_actions(context, model);
            else if (card_request == "card-name") card_name = input_text(context, "card-name");
            else if (card_request == "card-name-reset") { clear_input(context, "card-name"); card_name.emplace(); }
            ensure_body(context);
            render(context, model);
            insert(context);
        }
    } catch (const std::exception& e) {
        s.generation.fetch_add(1);
        s.core = {}; s.page = {};
        s.failures = std::min(s.failures + 1, 5U);
        s.next_retry = now + std::min<std::uint64_t>(30000, 1000ULL << s.failures);
        status(std::string("Native multiplayer menu: ") + e.what());
    } catch (...) {
        s.generation.fetch_add(1); s.core = {}; s.page = {};
        s.failures = std::min(s.failures + 1, 5U);
        s.next_retry = now + std::min<std::uint64_t>(30000, 1000ULL << s.failures);
        status("Native multiplayer menu: unavailable.");
    }
    if (!card_name) return;
    // Persist outside the native model lock. Only the local card changes.
    try {
        set_local_player_card_name(*card_name);
        s.tools.feedback = local_profile_player_card().feedback;
    } catch (...) { s.tools.feedback = "Couldn't save the card name. Try again."; }
    s.next_render = 0;
}
bool prepare_native_menu_level_load(std::uintptr_t base) noexcept {
    // A plugin's score line goes before the HUD it lies in does (score_line_hud.h).
    score_line::before_level_load(base);
    if (!release_native_throwdown_menu(base, true)) return false;
    // The HUB's own title, blanked under the front page (native_hub.cpp), is the game's again. Only
    // a courtesy: it never holds the level load up.
    if (hub_title_blanked()) {
        try {
            const auto ui = read<Address>(base + addr::engine::ui_manager);
            if (const auto manager = ui ? read<Address>(ui + 0x140) : 0) {
                const Context context(base, manager);
                game::ModelWriteLock lock(manager);
                restore_hub_title(context);
            }
        } catch (...) {}
    }
    if (std::all_of(page_slots.begin(), page_slots.end(), [](unsigned slot) { return page_state(slot).owned_models.empty(); }))
        return true;
    try {
        const auto ui = read<Address>(base + addr::engine::ui_manager);
        const auto manager = ui ? read<Address>(ui + 0x140) : 0;
        require(manager != 0, "Native menu manager is unavailable during level cleanup.");
        const Context context(base, manager);
        game::ModelWriteLock lock(manager);
        for (unsigned slot = 0; slot < page_count; ++slot) {
            auto& s = page_state(slot);
            ++s.generation;
            { std::lock_guard pending_lock(s.mutex); s.pending.clear(); }
            if (s.manager != manager) {
                s.owned_models.manager_replaced();
                continue;
            }
            s.owned_models.release([&] {
                if (!s.core.handle || context.type_of(s.core.handle) != s.core.type) return;
                const auto stack = context.field(s.core, content);
                const auto list = context.field(stack, items);
                unsigned count{}, stride{};
                const auto values = context.array(list, 16, count, stride);
                require(stride == stack_item.size, "Native menu cleanup stack differs.");
                const auto key_offset = context.member(context.type(stack_item), key_field).offset;
                std::vector<std::byte> retained;
                bool ours{};
                for (unsigned i = 0; i < count; ++i) {
                    const auto first = values.data() + i * stride;
                    // A Store copy insert() left last: the Store goes back to its own index below.
                    if (removed_store.manager==manager && removed_store.core == s.core.handle && i + 1 == count &&
                        is_store_copy(std::span(first, stride))) continue;
                    std::uint32_t key{}; std::memcpy(&key, first + key_offset, sizeof(key));
                    if (key >= our_key && key < our_key + page_count * 0x100 && (key - our_key) % 0x100 == 0) {
                        ours = true;
                        continue;
                    }
                    retained.insert(retained.end(), first, first + stride);
                }
                // Put the native Store item back at its original index: it is out while ours are in.
                bool restored_store{};
                if (ours && removed_store.manager==manager && removed_store.core == s.core.handle && removed_store.item.handle &&
                    removed_store.index * stride <= retained.size()) {
                    const auto store=removed_store_bytes(context);
                    retained.insert(retained.begin() + static_cast<std::ptrdiff_t>(removed_store.index) * stride,
                                    store.begin(), store.end());
                    restored_store=true;
                }
                if (retained.size() == values.size() && std::equal(retained.begin(), retained.end(), values.begin())) return;
                // Return focus to the first native tab before removing our
                // appended items. The remaining native tabs keep their order.
                context.set(context.field(stack, 0x18f8355b), 0);
                context.set(context.field(stack, 0x55511280), 0);
                context.array(list, retained, static_cast<unsigned>(retained.size() / stride));
                // Keep the retained source and restoration identity if
                // publication failed, so a cleanup retry can still restore it.
                if(restored_store) {removed_store={};store_last_since=0;}
            }, [&](Value value) { context.destroy(value); });
            s.core = {}; s.page = {}; s.menu_item = {};
            s.rows.clear(); s.assets.clear();
            s.next_scan = s.next_retry = s.next_update = s.next_render = 0;
            s.copy_code_requested = false;
        }
        return true;
    } catch (const std::exception& e) {
        logging::write(logging::Level::warning, logging::Channel::ui,
            std::string("Native menu cleanup failed: ") + e.what());
        return false;
    } catch (...) {
        return false;
    }
}
void native_menu_before_level_transition(std::uintptr_t base, unsigned next) noexcept {
    lifetime.before_transition(next, [&] {
        // Both shutdown and multiplayer pause dumps fault in the engine
        // while destroying a 0x590-byte menu item with an unloaded widget asset.
        // Native level/sublevel exits bypass ReSkate's explicit load scheduler.
        // Release roots before those transitions and block ticks/actions until
        // state 13/21 announces the next active world.
        const bool owned = std::any_of(page_slots.begin(), page_slots.end(),
            [](unsigned slot) { return !page_state(slot).owned_models.empty(); });
        const bool cleaned = prepare_native_menu_level_load(base);
        if (owned || !cleaned) logging::printf(cleaned ? logging::Level::info : logging::Level::warning,
            logging::Channel::ui, cleaned ? "Native ReSkate menu models released before state %u." :
                "Native ReSkate menu cleanup could not finish before state %u.", next);
    });
}
overlay::HubPage native_menu_page() noexcept {
    // Seen every 50 ms while it is up; a little longer than that and it has gone.
    const auto seen = page_seen.load(std::memory_order_relaxed);
    if (!seen || GetTickCount64() - seen > 200) return {};
    return {true, page_shown.load(std::memory_order_relaxed)};
}
void hold_native_menu_back(bool held) noexcept { back_wanted.store(held, std::memory_order_relaxed); }
void show_native_menu_page(int slot) noexcept { page_wanted.store(slot, std::memory_order_relaxed); }
bool native_pause_menu_open() noexcept { return game_in_menu.load(std::memory_order_relaxed); }

namespace {
std::mutex s_disabled_options_mutex;
std::vector<std::string> s_disabled_options;
std::atomic<std::uint64_t> s_disabled_options_generation{1};
}

void disable_native_menu_option(std::string_view name) {
    if (name.empty()) return;
    std::string lower(name);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    std::lock_guard lock(s_disabled_options_mutex);
    if (std::find(s_disabled_options.begin(), s_disabled_options.end(), lower) == s_disabled_options.end()) {
        s_disabled_options.push_back(std::move(lower));
        s_disabled_options_generation.fetch_add(1, std::memory_order_relaxed);
    }
}

void enable_native_menu_option(std::string_view name) {
    std::string lower(name);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    std::lock_guard lock(s_disabled_options_mutex);
    if (std::erase(s_disabled_options, lower) > 0) {
        s_disabled_options_generation.fetch_add(1, std::memory_order_relaxed);
    }
}

void clear_disabled_native_menu_options() noexcept {
    std::lock_guard lock(s_disabled_options_mutex);
    if (!s_disabled_options.empty()) {
        s_disabled_options.clear();
        s_disabled_options_generation.fetch_add(1, std::memory_order_relaxed);
    }
}

bool is_native_menu_option_disabled(std::string_view name) noexcept {
    if (name.empty() || name.size() > 128) return false;
    if (name.find('/') != std::string_view::npos || name.find('\\') != std::string_view::npos) return false;
    std::string lower(name);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower == "back" || lower == "select" || lower == "resume" || lower == "close" ||
        lower == "confirm" || lower == "cancel" || lower == "togglemenu") {
        return false;
    }
    std::lock_guard lock(s_disabled_options_mutex);
    if (lower.find("skatepedia") != std::string::npos) {
        return std::find(s_disabled_options.begin(), s_disabled_options.end(), "skatepedia") != s_disabled_options.end();
    }
    if (lower.find("quit") != std::string::npos || lower.find("drop out") != std::string::npos ||
        lower.find("dropout") != std::string::npos || lower.find("logout") != std::string::npos ||
        lower.find("log out") != std::string::npos) {
        return std::find(s_disabled_options.begin(), s_disabled_options.end(), "quit") != s_disabled_options.end() ||
               std::find(s_disabled_options.begin(), s_disabled_options.end(), "drop out") != s_disabled_options.end() ||
               std::find(s_disabled_options.begin(), s_disabled_options.end(), "dropout") != s_disabled_options.end() ||
               std::find(s_disabled_options.begin(), s_disabled_options.end(), "logout") != s_disabled_options.end() ||
               std::find(s_disabled_options.begin(), s_disabled_options.end(), "log out") != s_disabled_options.end();
    }
    const bool allow_substring =
        !lower.starts_with("id_settings_") &&
        !lower.starts_with("id_replay_settings_") &&
        !lower.starts_with("id_icon_") &&
        !lower.starts_with("id_prompt_") &&
        lower != "applysettings" &&
        lower != "confirmsettings" &&
        lower != "settings_user_agreement" &&
        !lower.starts_with("accessibility_") &&
        !lower.starts_with("accessiblity_") &&
        !lower.starts_with("replay_") &&
        !lower.starts_with("replay)_") &&
        lower != "game_gesture_settings";
    for (const auto& disabled : s_disabled_options) {
        if (disabled.empty()) continue;
        if (lower == disabled) return true;
        if (allow_substring && lower.find(disabled) != std::string::npos) return true;
    }
    return false;
}

std::vector<std::string> disabled_native_menu_options() {
    std::lock_guard lock(s_disabled_options_mutex);
    return s_disabled_options;
}
namespace {
Value resolve_handle(const Context& context, Handle raw_handle) {
    if (!raw_handle) return {};
    if (const auto t = context.type_of(raw_handle)) return {raw_handle, t};
    const auto clean = raw_handle & ~std::uint64_t{1};
    if (clean && clean != raw_handle) {
        if (const auto t = context.type_of(clean)) return {clean, t};
    }
    return {};
}

void add_unique_string(std::vector<std::string>& out, std::string s) {
    if (s.empty() || s.size() > 128) return;
    if (s.find('/') != std::string::npos || s.find('\\') != std::string::npos) return;
    if (std::find(out.begin(), out.end(), s) == out.end()) {
        out.push_back(std::move(s));
    }
}

bool is_style_or_transition_field(std::uint32_t key) noexcept {
    return key == 0x8cc042ef || key == 0xa1e84eb1 || key == 0x25189231 || key == 0xf94d8cc6 ||
           key == 0xfc23a999 || key == 0x8a3e2159 || key == 0x54c9abee || key == 0xd78d240b ||
           key == 0x85b8c3e6 || key == 655725074U;
}

void extract_value_strings(const Context& context, Value value, std::vector<std::string>& out,
                           std::set<Address>& visited_raw, std::set<Handle>& visited_handles, unsigned depth = 0);

void extract_raw_strings(const Context& context, Address type, Address value, std::vector<std::string>& out,
                         std::set<Address>& visited_raw, std::set<Handle>& visited_handles, unsigned depth = 0) {
    if (depth > 12 || !type || !value || visited_raw.size() > 256) return;
    try {
        const auto k = kind(type);
        if (k == 7) {
            add_unique_string(out, string(read<Address>(value), 128));
            return;
        }
        if (k == 18) {
            if (const auto resolved = resolve_handle(context, read<Handle>(value)); resolved.handle) {
                extract_value_strings(context, resolved, out, visited_raw, visited_handles, depth + 1);
            }
            return;
        }
        if (k == 3) {
            const auto asset = read<Address>(value);
            if (asset && read<Address>(asset + 8) == context.base + addr::native_menu::asset_record_type) {
                extract_raw_strings(context, read<Address>(asset + 0x18), read<Address>(asset + 0x20),
                                    out, visited_raw, visited_handles, depth + 1);
            }
            return;
        }
        if (k == 2) {
            const auto meta = read<Address>(type);
            const auto hash = read<std::uint32_t>(meta);
            if (hash == presenter.hash) {
                const auto w = read<Widget>(value);
                if (const auto resolved = resolve_handle(context, w.data.handle); resolved.handle) {
                    extract_value_strings(context, resolved, out, visited_raw, visited_handles, depth + 1);
                }
                if (w.data.record && read<Address>(w.data.record + 8) == context.base + addr::native_menu::asset_record_type) {
                    extract_raw_strings(context, read<Address>(w.data.record + 0x18), read<Address>(w.data.record + 0x20),
                                        out, visited_raw, visited_handles, depth + 1);
                }
                return;
            }
            if (hash == 0x62088281) {
                const auto ref = read<Ref>(value);
                if (const auto resolved = resolve_handle(context, ref.handle); resolved.handle) {
                    extract_value_strings(context, resolved, out, visited_raw, visited_handles, depth + 1);
                }
                if (ref.record && read<Address>(ref.record + 8) == context.base + addr::native_menu::asset_record_type) {
                    extract_raw_strings(context, read<Address>(ref.record + 0x18), read<Address>(ref.record + 0x20),
                                        out, visited_raw, visited_handles, depth + 1);
                }
                return;
            }
            if (!visited_raw.insert(value).second) return;
            const auto fields = read<Address>(meta + 0x60);
            const auto field_count = read<std::uint16_t>(meta + 0x2a);
            if (!fields || field_count > 128) return;
            for (unsigned i = 0; i < field_count; ++i) {
                const auto entry = fields + i * 24;
                const auto key = read<std::uint32_t>(entry);
                if (is_style_or_transition_field(key)) continue;
                const auto f_type = read<Address>(entry + 16);
                const auto offset = read<std::uint16_t>(entry + 8);
                if (f_type) {
                    extract_raw_strings(context, f_type, value + offset, out, visited_raw, visited_handles, depth + 1);
                }
            }
        }
    } catch (...) {}
}

void extract_value_strings(const Context& context, Value value, std::vector<std::string>& out,
                           std::set<Address>& visited_raw, std::set<Handle>& visited_handles, unsigned depth) {
    if (depth > 12 || !value.handle || !value.type || visited_handles.size() > 256) return;
    try {
        const auto k = kind(value.type);
        if (k == 7) {
            add_unique_string(out, context.text(value, 128));
            return;
        }
        if (k == 18) {
            if (const auto resolved = resolve_handle(context, read<Handle>(context.address(value))); resolved.handle) {
                extract_value_strings(context, resolved, out, visited_raw, visited_handles, depth + 1);
            }
            return;
        }
        if (k == 3) {
            const auto asset = read<Address>(context.address(value));
            if (asset && read<Address>(asset + 8) == context.base + addr::native_menu::asset_record_type) {
                extract_raw_strings(context, read<Address>(asset + 0x18), read<Address>(asset + 0x20),
                                    out, visited_raw, visited_handles, depth + 1);
            }
            return;
        }
        const auto meta = read<Address>(value.type);
        const auto hash = read<std::uint32_t>(meta);
        if (hash == presenter.hash) {
            const auto w = read<Widget>(context.address(value));
            if (const auto resolved = resolve_handle(context, w.data.handle); resolved.handle) {
                extract_value_strings(context, resolved, out, visited_raw, visited_handles, depth + 1);
            }
            if (w.data.record && read<Address>(w.data.record + 8) == context.base + addr::native_menu::asset_record_type) {
                extract_raw_strings(context, read<Address>(w.data.record + 0x18), read<Address>(w.data.record + 0x20),
                                    out, visited_raw, visited_handles, depth + 1);
            }
            return;
        }
        if (hash == 0x62088281) {
            const auto ref = read<Ref>(context.address(value));
            if (const auto resolved = resolve_handle(context, ref.handle); resolved.handle) {
                extract_value_strings(context, resolved, out, visited_raw, visited_handles, depth + 1);
            }
            if (ref.record && read<Address>(ref.record + 8) == context.base + addr::native_menu::asset_record_type) {
                extract_raw_strings(context, read<Address>(ref.record + 0x18), read<Address>(ref.record + 0x20),
                                    out, visited_raw, visited_handles, depth + 1);
            }
            return;
        }
        if (!visited_handles.insert(value.handle).second) return;
        if (k == 4) {
            unsigned count{}, stride{};
            const auto bytes = context.array(value, 32, count, stride);
            const auto elem_type = read<Address>(meta + 0x30);
            const auto elem_hash = (elem_type && kind(elem_type) == 2) ? read<std::uint32_t>(read<Address>(elem_type)) : 0u;
            for (unsigned i = 0; i < count && i < 24; ++i) {
                if (stride == sizeof(Handle) && (!elem_type || (kind(elem_type) != 2 && kind(elem_type) != 7))) {
                    Handle h{};
                    std::memcpy(&h, bytes.data() + i * stride, sizeof(Handle));
                    if (const auto resolved = resolve_handle(context, h); resolved.handle) {
                        extract_value_strings(context, resolved, out, visited_raw, visited_handles, depth + 1);
                    }
                } else if (elem_hash == 0x62088281 && stride == sizeof(Ref)) {
                    extract_raw_strings(context, elem_type, reinterpret_cast<Address>(bytes.data() + i * stride),
                                        out, visited_raw, visited_handles, depth + 1);
                } else {
                    try {
                        extract_value_strings(context, context.element(value, i), out, visited_raw, visited_handles, depth + 1);
                    } catch (...) {}
                    if (elem_type) {
                        extract_raw_strings(context, elem_type, reinterpret_cast<Address>(bytes.data() + i * stride),
                                            out, visited_raw, visited_handles, depth + 1);
                    }
                }
            }
            return;
        }
        if (k == 2) {
            const auto fields = read<Address>(meta + 0x60);
            const auto field_count = read<std::uint16_t>(meta + 0x2a);
            if (!fields || field_count > 128) return;
            for (unsigned i = 0; i < field_count; ++i) {
                const auto entry = fields + i * 24;
                const auto key = read<std::uint32_t>(entry);
                if (is_style_or_transition_field(key)) continue;
                try {
                    const auto child = context.field(value, key);
                    extract_value_strings(context, child, out, visited_raw, visited_handles, depth + 1);
                } catch (...) {}
            }
        }
    } catch (...) {}
}

void collect_array_element_strings(const Context& context, Value array_val, const std::vector<std::byte>& bytes,
                                   unsigned index, unsigned stride, std::vector<std::string>& out) {
    std::set<Address> visited_raw;
    std::set<Handle> visited_handles;
    try {
        const auto elem_type = read<Address>(read<Address>(array_val.type) + 0x30);
        const auto elem_hash = (elem_type && kind(elem_type) == 2) ? read<std::uint32_t>(read<Address>(elem_type)) : 0u;
        const auto elem_ptr = reinterpret_cast<Address>(bytes.data() + index * stride);
        if (stride == sizeof(Handle) && (!elem_type || (kind(elem_type) != 2 && kind(elem_type) != 7))) {
            Handle h{};
            std::memcpy(&h, bytes.data() + index * stride, sizeof(Handle));
            if (const auto resolved = resolve_handle(context, h); resolved.handle) {
                extract_value_strings(context, resolved, out, visited_raw, visited_handles, 0);
            }
            return;
        }
        if (elem_hash == 0x62088281 && stride == sizeof(Ref)) {
            extract_raw_strings(context, elem_type, elem_ptr, out, visited_raw, visited_handles, 0);
            return;
        }
        try {
            extract_value_strings(context, context.element(array_val, index), out, visited_raw, visited_handles, 0);
        } catch (...) {}
        if (elem_type) {
            extract_raw_strings(context, elem_type, elem_ptr, out, visited_raw, visited_handles, 0);
        }
    } catch (...) {}
}

void hide_button_in_place(const Context& context, Value btn) {
    if (!btn.handle || !btn.type) return;
    try {
        context.set_if_changed(context.field(btn, 0x38ff5206), false); // HasText
        context.set_if_changed(context.field(btn, 0xd0e76f2a), false); // HasTelemetryId
        const auto lbl_field = context.field(btn, label);
        if (read<std::uint32_t>(read<Address>(lbl_field.type)) == 0x62088281) {
            const auto ref = read<Ref>(context.address(lbl_field));
            if (const auto lbl = resolve_handle(context, ref.handle); lbl.handle) {
                context.text(context.field(lbl, text_field), "");
                context.set_if_changed(context.field(lbl, 0x042924a4), false);
            }
        } else if (kind(lbl_field.type) == 2) {
            context.text(context.field(lbl_field, text_field), "");
            context.set_if_changed(context.field(lbl_field, 0x042924a4), false);
        }
        const auto core_btn = context.field(btn, button_field);
        context.set_if_changed(context.path(core_btn, {0xa704272a, 0xc52416ef, 0xa704272a, 0x1e60b7ff}), false);
        context.set_if_changed(context.path(core_btn, {0xa704272a, 0xc52416ef, 0xa704272a, 0xa2b71c93, 0x9c76b86c}), Address{});
        context.set_if_changed(context.path(core_btn, {0xa704272a, 0xc52416ef, 0x89643a6d, 0xa704272a, 0x26b7a4f7, 0xd78d240b}), Ref{});
    } catch (...) {}
}

void disable_menu_item_tree(const Context& context, Value val, std::set<Handle>& visited, unsigned depth = 0) {
    if (depth > 8 || !val.handle || !val.type || !visited.insert(val.handle).second) return;
    try {
        const auto meta = read<Address>(val.type);
        const auto hash = read<std::uint32_t>(meta);
        if (hash == button.hash) {
            hide_button_in_place(context, val);
            return;
        }
        if (hash == 0x0e3be640) { // AnchoredContentPresenter
            try {
                const auto w_field = context.field(val, 0x214d4984);
                const auto w = read<Widget>(context.address(w_field));
                if (const auto child = resolve_handle(context, w.data.handle); child.handle) {
                    disable_menu_item_tree(context, child, visited, depth + 1);
                }
                context.set_if_changed(w_field, Widget{});
                context.set_if_changed(context.field(val, 0x1cff7243), std::array<float, 2>{0.f, 0.f});
                context.set_if_changed(context.field(val, 0x144aee01), false);
            } catch (...) {}
            return;
        }
        if (hash == 0xcbe47f59 || hash == stack_item.hash) { // ContentPresenterTile or StackItem
            try {
                const auto c_field = context.field(val, content);
                const auto w = read<Widget>(context.address(c_field));
                if (const auto child = resolve_handle(context, w.data.handle); child.handle) {
                    disable_menu_item_tree(context, child, visited, depth + 1);
                }
                context.set_if_changed(c_field, Widget{});
            } catch (...) {}
            return;
        }
        if (hash == presenter.hash) {
            const auto w = read<Widget>(context.address(val));
            if (const auto child = resolve_handle(context, w.data.handle); child.handle) {
                disable_menu_item_tree(context, child, visited, depth + 1);
            }
            return;
        }
        if (hash == 0x62088281) {
            const auto ref = read<Ref>(context.address(val));
            if (const auto child = resolve_handle(context, ref.handle); child.handle) {
                disable_menu_item_tree(context, child, visited, depth + 1);
            }
            return;
        }
        if (kind(val.type) == 2) {
            const auto fields = read<Address>(meta + 0x60);
            const auto field_count = read<std::uint16_t>(meta + 0x2a);
            if (!fields || field_count > 64) return;
            for (unsigned i = 0; i < field_count; ++i) {
                const auto entry = fields + i * 24;
                const auto key = read<std::uint32_t>(entry);
                if (is_style_or_transition_field(key)) continue;
                try {
                    disable_menu_item_tree(context, context.field(val, key), visited, depth + 1);
                } catch (...) {}
            }
        }
    } catch (...) {}
}

bool is_side_menu_keyword(std::string_view str) noexcept {
    if (str.empty() || str.size() > 128) return false;
    if (str.find('/') != std::string_view::npos || str.find('\\') != std::string_view::npos) return false;
    std::string lower(str);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.starts_with("id_settings_") || lower.starts_with("id_replay_settings_") ||
        lower.starts_with("id_icon_") || lower.starts_with("id_prompt_")) {
        return false;
    }
    return lower.find("skatepedia") != std::string::npos ||
           lower.find("quit") != std::string::npos ||
           lower.find("drop out") != std::string::npos ||
           lower.find("dropout") != std::string::npos ||
           lower.find("logout") != std::string::npos ||
           lower.find("log out") != std::string::npos ||
           lower.find("settings") != std::string::npos ||
           lower.find("experimental") != std::string::npos ||
           lower.find("report") != std::string::npos ||
           lower.find("feedback") != std::string::npos ||
           lower.find("credits") != std::string::npos;
}

bool is_side_menu_list(const std::vector<std::vector<std::string>>& elem_strings) noexcept {
    unsigned matching_items = 0;
    bool has_anchor_item = false;
    for (const auto& strings : elem_strings) {
        bool item_matched = false;
        for (const auto& s : strings) {
            std::string lower(s);
            for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (lower.find("skatepedia") != std::string::npos ||
                lower.find("quit") != std::string::npos ||
                lower.find("drop out") != std::string::npos ||
                lower.find("dropout") != std::string::npos ||
                lower.find("logout") != std::string::npos ||
                lower.find("log out") != std::string::npos) {
                has_anchor_item = true;
            }
            if (is_side_menu_keyword(s)) {
                item_matched = true;
            }
        }
        if (item_matched) ++matching_items;
    }
    return has_anchor_item && matching_items >= 2;
}

std::map<Handle, unsigned> s_filtered_list_counts;

void filter_linear_list(const Context& context, Value list_val) {
    try {
        const auto owned_val = context.field(list_val, 0x345b75b1);
        const auto items_val = context.field(list_val, 0x67223da7);
        const auto handles_val = context.field(list_val, 0xf2c90867);
        unsigned owned_n{}, owned_s{}, items_n{}, items_s{}, handles_n{}, handles_s{};
        const auto owned_bytes = context.array(owned_val, 32, owned_n, owned_s);
        const auto items_bytes = context.array(items_val, 32, items_n, items_s);
        const auto handles_bytes = context.array(handles_val, 32, handles_n, handles_s);

        const unsigned max_n = std::max({owned_n, items_n, handles_n});
        if (max_n < 2 || max_n > 24) return;
        if (const auto it = s_filtered_list_counts.find(list_val.handle); it != s_filtered_list_counts.end() && it->second == max_n) {
            return;
        }

        std::vector<std::vector<std::string>> elem_strings(max_n);
        for (unsigned i = 0; i < max_n; ++i) {
            if (i < owned_n && owned_s > 0) {
                collect_array_element_strings(context, owned_val, owned_bytes, i, owned_s, elem_strings[i]);
            }
            if (i < items_n && items_s > 0) {
                collect_array_element_strings(context, items_val, items_bytes, i, items_s, elem_strings[i]);
            }
            if (i < handles_n && handles_s > 0) {
                collect_array_element_strings(context, handles_val, handles_bytes, i, handles_s, elem_strings[i]);
            }
        }

        if (!is_side_menu_list(elem_strings)) {
            s_filtered_list_counts[list_val.handle] = max_n;
            return;
        }

        std::vector<bool> keep(max_n, true);
        unsigned kept_count = 0;
        std::string removed_names;
        std::set<Handle> disabled_visited;
        for (unsigned i = 0; i < max_n; ++i) {
            for (const auto& s : elem_strings[i]) {
                if (is_native_menu_option_disabled(s)) {
                    keep[i] = false;
                    if (!removed_names.empty()) removed_names += ", ";
                    removed_names += s;
                    break;
                }
            }
            if (keep[i]) {
                ++kept_count;
            } else {
                if (i < owned_n) {
                    try { disable_menu_item_tree(context, context.element(owned_val, i), disabled_visited); } catch (...) {}
                }
                if (i < items_n && items_s == sizeof(Ref)) {
                    Ref ref{};
                    std::memcpy(&ref, items_bytes.data() + i * items_s, sizeof(Ref));
                    if (const auto resolved = resolve_handle(context, ref.handle); resolved.handle) {
                        disable_menu_item_tree(context, resolved, disabled_visited);
                    }
                }
                if (i < handles_n && handles_s == sizeof(Handle)) {
                    Handle h{};
                    std::memcpy(&h, handles_bytes.data() + i * handles_s, sizeof(Handle));
                    if (const auto resolved = resolve_handle(context, h); resolved.handle) {
                        disable_menu_item_tree(context, resolved, disabled_visited);
                    }
                }
            }
        }

        if (kept_count < max_n) {
            if (owned_n == max_n && owned_s > 0) {
                std::vector<std::byte> kept;
                for (unsigned i = 0; i < max_n; ++i) {
                    if (keep[i]) {
                        const auto at = owned_bytes.begin() + static_cast<std::ptrdiff_t>(i * owned_s);
                        kept.insert(kept.end(), at, at + owned_s);
                    }
                }
                context.array(owned_val, kept, kept_count);
            }
            if (items_n == max_n && items_s > 0) {
                std::vector<std::byte> kept;
                for (unsigned i = 0; i < max_n; ++i) {
                    if (keep[i]) {
                        const auto at = items_bytes.begin() + static_cast<std::ptrdiff_t>(i * items_s);
                        kept.insert(kept.end(), at, at + items_s);
                    }
                }
                context.array(items_val, kept, kept_count);
            }
            if (handles_n == max_n && handles_s > 0) {
                std::vector<std::byte> kept;
                for (unsigned i = 0; i < max_n; ++i) {
                    if (keep[i]) {
                        const auto at = handles_bytes.begin() + static_cast<std::ptrdiff_t>(i * handles_s);
                        kept.insert(kept.end(), at, at + handles_s);
                    }
                }
                context.array(handles_val, kept, kept_count);
            }
            try {
                context.set_if_changed(context.field(list_val, 0xda410b99), static_cast<std::int32_t>(kept_count));
            } catch (...) {}
            logging::printf(logging::Level::info, logging::Channel::ui,
                "[UI] Filtered LinearList (%llx) from %u to %u items (removed: %s).",
                static_cast<unsigned long long>(list_val.handle), max_n, kept_count, removed_names.c_str());
        }
        s_filtered_list_counts[list_val.handle] = kept_count;
    } catch (...) {}
}

void filter_struct_arrays(const Context& context, Value model, std::set<Handle>& visited, unsigned depth = 0) {
    if (depth > 3 || !model.handle || !model.type || !visited.insert(model.handle).second) return;
    try {
        const auto meta = read<Address>(model.type);
        const auto schema_hash = read<std::uint32_t>(meta);
        if (schema_hash == 0xe6ab1489) return; // Never touch bottom button_bar ("Back", "Settings_Skatepedia")
        if (schema_hash == linear_list.hash) {
            filter_linear_list(context, model);
        }
        const auto fields = read<Address>(meta + 0x60);
        const auto field_count = read<std::uint16_t>(meta + 0x2a);
        if (!fields || field_count > 128) return;

        for (unsigned f = 0; f < field_count; ++f) {
            const auto entry = fields + f * 24;
            const auto f_hash = read<std::uint32_t>(entry);
            const auto f_type = read<Address>(entry + 16);
            if (!f_type || is_style_or_transition_field(f_hash)) continue;
            // Skip the main pause menu top tab stack on core (managed by insert())
            if (schema_hash == core.hash && f_hash == content) continue;

            const auto fk = kind(f_type);
            if (fk == 2) {
                try {
                    const auto child = context.field(model, f_hash);
                    const auto child_hash = read<std::uint32_t>(read<Address>(child.type));
                    if (child_hash == presenter.hash) {
                        const auto w = read<Widget>(context.address(child));
                        if (const auto resolved = resolve_handle(context, w.data.handle); resolved.handle) {
                            filter_struct_arrays(context, resolved, visited, depth + 1);
                        }
                    } else if (child_hash == 0x62088281) {
                        const auto ref = read<Ref>(context.address(child));
                        if (const auto resolved = resolve_handle(context, ref.handle); resolved.handle) {
                            filter_struct_arrays(context, resolved, visited, depth + 1);
                        }
                    } else {
                        filter_struct_arrays(context, child, visited, depth + 1);
                    }
                } catch (...) {}
                continue;
            }
            if (fk != 4) continue;

            try {
                const auto array_val = context.field(model, f_hash);
                unsigned list_count{}, list_stride{};
                auto list_bytes = context.array(array_val, 32, list_count, list_stride);
                if (list_count < 2 || list_count > 24 || list_stride == 0) continue;
                if (const auto it = s_filtered_list_counts.find(array_val.handle);
                    it != s_filtered_list_counts.end() && it->second == list_count) {
                    continue;
                }

                std::vector<std::vector<std::string>> elem_strings(list_count);
                for (unsigned i = 0; i < list_count; ++i) {
                    collect_array_element_strings(context, array_val, list_bytes, i, list_stride, elem_strings[i]);
                }

                if (!is_side_menu_list(elem_strings)) {
                    s_filtered_list_counts[array_val.handle] = list_count;
                    continue;
                }

                std::vector<std::byte> kept_bytes;
                unsigned kept_count = 0;
                std::string removed_names;
                std::set<Handle> disabled_visited;
                for (unsigned i = 0; i < list_count; ++i) {
                    bool should_keep = true;
                    for (const auto& s : elem_strings[i]) {
                        if (is_native_menu_option_disabled(s)) {
                            should_keep = false;
                            if (!removed_names.empty()) removed_names += ", ";
                            removed_names += s;
                            break;
                        }
                    }
                    if (should_keep) {
                        const auto at = list_bytes.begin() + static_cast<std::ptrdiff_t>(i * list_stride);
                        kept_bytes.insert(kept_bytes.end(), at, at + list_stride);
                        ++kept_count;
                    } else {
                        try {
                            if (list_stride == sizeof(Handle)) {
                                Handle h{};
                                std::memcpy(&h, list_bytes.data() + i * list_stride, sizeof(Handle));
                                if (const auto resolved = resolve_handle(context, h); resolved.handle) {
                                    disable_menu_item_tree(context, resolved, disabled_visited);
                                }
                            } else {
                                disable_menu_item_tree(context, context.element(array_val, i), disabled_visited);
                            }
                        } catch (...) {}
                    }
                }

                if (kept_count < list_count) {
                    context.array(array_val, kept_bytes, kept_count);
                    logging::printf(logging::Level::info, logging::Channel::ui,
                        "[UI] Filtered pause menu list (schema %08x, field %08x) from %u to %u items (removed: %s).",
                        schema_hash, f_hash, list_count, kept_count, removed_names.c_str());
                }
                s_filtered_list_counts[array_val.handle] = kept_count;
            } catch (...) {}
        }
    } catch (...) {}
}

bool is_owned_by_reskate_menu(Handle handle) noexcept {
    if (!handle) return false;
    for (unsigned slot = 0; slot < page_count; ++slot) {
        const auto& st = page_state(slot);
        if (st.page.handle == handle || st.list.handle == handle || st.menu_item.handle == handle) return true;
        for (const auto& [id, r] : st.rows) {
            if (r.model.handle == handle || r.presenter.handle == handle) return true;
        }
    }
    return false;
}

void filter_pause_side_menus(const Context& context) {
    const auto disabled = disabled_native_menu_options();
    if (disabled.empty()) return;
    try {
        std::set<Handle> visited;
        const auto pause_roots = context.roots({core.hash, 0x02024827u, 0x9d521e69u, linear_list.hash});
        for (const auto& root : pause_roots) {
            if (!root.model.handle || !root.model.type || is_owned_by_reskate_menu(root.model.handle)) continue;
            filter_struct_arrays(context, root.model, visited, 0);
        }
    } catch (...) {}
}
} // namespace

void tick_native_menu(std::uintptr_t base, bool loading) noexcept {
    const ui::OwnUiWrites own_writes; // Custom labels are not the native trick list.
#if defined(DINGOSDK_DEV_TOOLS)
    run_pending_ui_dump(base); // `ui dump` (development builds)
#endif
    // The menu sounds the overlay's pages asked for (ui_sound.h).
    tick_ui_sounds(base, loading);
    // (Read here: it takes the UI model's lock, which a page's tick then holds.)
    const bool in_menu_now = !loading && sample_game_ui_state(base).in_menu;
    game_in_menu.store(in_menu_now, std::memory_order_relaxed);
    if (lifetime.blocked()) return;
    tick_native_throwdown_menu(base, loading, in_menu_now);
    if (native_throwdown_match_active()) {
        page_seen.store(0,std::memory_order_relaxed);
        return;
    }
    for (unsigned slot = 0; slot < page_count; ++slot) {
        current_state = &page_state(slot);
        current_state->slot = slot;
        tick_page(base, loading);
        // Clipboard ownership can involve other windows; keep it outside the
        // native model write lock and use the latest session code on activation.
        process_clipboard();
    }
    current_state = nullptr;
    static std::uint64_t s_last_filter_ms = 0;
    static std::uint64_t s_last_disabled_gen = 0;
    static unsigned s_menu_open_scans = 0;
    if (!in_menu_now) {
        if (!s_filtered_list_counts.empty()) {
            s_filtered_list_counts.clear();
        }
        s_last_filter_ms = 0;
        s_menu_open_scans = 0;
    } else if (!disabled_native_menu_options().empty()) {
        const auto cur_gen = s_disabled_options_generation.load(std::memory_order_relaxed);
        if (cur_gen != s_last_disabled_gen) {
            s_last_disabled_gen = cur_gen;
            s_filtered_list_counts.clear();
            s_last_filter_ms = 0;
            s_menu_open_scans = 0;
        }
        const auto now_ms = GetTickCount64();
        if (s_menu_open_scans < 3 || now_ms - s_last_filter_ms >= 150) {
            s_last_filter_ms = now_ms;
            ++s_menu_open_scans;
            const auto ui = menu_data::read<Address>(base + addr::engine::ui_manager);
            const auto manager = ui ? menu_data::read<Address>(ui + 0x140) : 0;
            if (manager) {
                try {
                    const Context context(base, manager);
                    game::ModelWriteLock lock(manager);
                    filter_pause_side_menus(context);
                } catch (...) {}
            }
        }
    }
}
void set_native_menu_callbacks(const overlay::CallbacksV3& callbacks) {
    std::lock_guard lock(callbacks_mutex);
    tools_callbacks = callbacks;
}
} // namespace dingosdk::multiplayer
