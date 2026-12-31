#include "Extension/Multiplayer/Remote/native_pose_layout.h"
#include "Extension/Multiplayer/Remote/native_creation_list.h"
#include "Extension/Multiplayer/Hud/native_indicator_slots.h"
#include "Extension/Multiplayer/Hud/native_nametag_context.h"
#include "Extension/Multiplayer/Remote/native_cosmetics_layout.h"
#include "Extension/Multiplayer/Remote/stand_ins.h"
#include "Extension/Multiplayer/Remote/native_audio_layout.h"
#include "Extension/Multiplayer/Remote/native_audio_binding.h"
#include "Extension/Multiplayer/Net/protocol.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/engine.h"
#include "Engine/Game/Build/20260929/native_indicators.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace dingosdk::multiplayer;
namespace {
namespace engine = dingosdk::addr::engine;
namespace indicators = dingosdk::addr::native_indicators;
void check(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}
struct Memory {
    std::map<std::uintptr_t, std::uint8_t> bytes;
    template <class T> void put(std::uintptr_t address, T value) {
        std::array<std::uint8_t, sizeof(T)> data{};
        std::memcpy(data.data(), &value, sizeof(T));
        for (std::size_t i = 0; i < data.size(); ++i)
            bytes[address + i] = data[i];
    }
    bool operator()(std::uintptr_t address, void *output, std::size_t size) const {
        auto *data = static_cast<std::uint8_t *>(output);
        for (std::size_t i = 0; i < size; ++i) {
            const auto found = bytes.find(address + i);
            if (found == bytes.end())
                return false;
            data[i] = found->second;
        }
        return true;
    }
};
constexpr std::uintptr_t fixture_base = 0x140000000, fixture_holder = 0x20000, fixture_rig = 0x30000,
                         fixture_definition = 0x40000, fixture_vtable = 0x50000, fixture_resource = 0x60000,
                         fixture_header = 0x80000, fixture_table = 0x70000;
Memory fixture() {
    Memory m;
    m.put(fixture_holder + 0x78, fixture_rig);
    m.put(fixture_rig + 0x18, fixture_definition);
    m.put(fixture_definition, fixture_vtable);
    m.put(fixture_vtable + 0x78, fixture_base + engine::animation_count_getter);
    m.put(fixture_definition + 0x1a0, fixture_resource);
    m.put(fixture_resource + 0xc, std::uint32_t{395});
    m.put(fixture_rig + 0x20, fixture_header);
    m.put(fixture_header + 0x10, fixture_table);
    m.put(fixture_header + 0x1c, std::uint16_t{0x30});
    m.put(fixture_table, std::int32_t{-1});
    m.put(fixture_table + 18 * 4, std::uint32_t{0x8c0});
    return m;
}
void indicator_slot_regression() {
    Memory m;
    constexpr std::uintptr_t parent = 0x100000, metadata = 0x200000, slots = 0x300000, inputs = 0x400000,
                             outputs = 0x500000, data = 0x600000;
    m.put(parent + 0x44, std::uint32_t{});
    m.put(parent + 0x78, metadata);
    m.put(parent + 0x58, slots);
    m.put(metadata, inputs);
    m.put(metadata + 8, inputs + 40);
    m.put(metadata + 0x80, outputs);
    m.put(metadata + 0x88, outputs + 24);
    for (auto record : {inputs, outputs}) {
        m.put(record, data);
        m.put(record + 8, std::uint32_t{0x161286ea});
    }
    m.put(inputs + 36, std::uint32_t{3});
    m.put(slots, std::uintptr_t{0x700003});
    m.put(slots + 24, std::uintptr_t{0x800001});
    check(indicator_property(m, parent, data, 0x161286ea, true) == 0x700000,
          "Indicator output slots use ordered indices and clear pointer tags");
    check(indicator_property(m, parent, data, 0x161286ea, false) == 0x800000,
          "Indicator input slots use the connection's explicit index");
    check(indicator_property(m, parent, data + 8, 0x161286ea, true) == 0,
          "Indicator bindings must match the exact blueprint interface");
    constexpr std::uintptr_t child = 0x900000;
    m.put(child + 0x44, std::uint32_t{0x08000000});
    m.put(child + 0x10, parent);
    check(indicator_property(m, child, data, 0x161286ea, false) == 0x800000,
          "Delegating sublevels expose their parent bindings");
    auto rejected = [&](const Memory &bad, std::uintptr_t p, bool output) {
        try {
            indicator_property(bad, p, data, 0x161286ea, output);
        } catch (const std::exception &) {
            return true;
        }
        return false;
    };
    auto bad = m;
    bad.put(inputs + 36, std::uint32_t{UINT32_MAX});
    check(rejected(bad, parent, false), "Reject out-of-range native input slot indices");
    bad = m;
    bad.put(metadata + 0x88, outputs + 25);
    check(rejected(bad, parent, true), "Reject partial native property records");
    bad = m;
    bad.put(metadata + 0x88, outputs + 24 * 8193);
    check(rejected(bad, parent, true), "Bound native property scans");
    bad = m;
    bad.put(child + 0x10, child);
    check(rejected(bad, child, true), "Reject cyclic native property parent chains");
}
void indicator_asset_argument_regression() {
    // Mirrors the crash: a class slot stores an icon reference, but the native
    // setter consumes the icon object, not a pointer to that reference. A
    // primitive slot containing the same bits must keep its storage address.
    constexpr std::uintptr_t slot = 0x100000, type = 0x200000, metadata = 0x300000, storage = 0x400000,
                             icon = 0x500000;
    Memory m;
    m.put(slot, storage);
    m.put(slot + 8, type);
    m.put(slot + 0x24, std::uint32_t{0x68});
    m.put(type, metadata);
    m.put(metadata + 4, std::uint16_t{0x63});
    m.put(metadata + 0x88, fixture_base + indicators::class_reference_getter);
    m.put(storage, icon | 4);
    check(indicator_property_argument(m, fixture_base, slot, type) == icon,
          "Native class setter receives the asset object, with its reference tag removed");
    auto plain = m;
    plain.put(metadata + 4, std::uint16_t{0x300});
    check(indicator_property_argument(plain, fixture_base, slot, type) == storage,
          "Native scalar setter receives value storage, never the handle interpreted as a pointer");
    plain.put(metadata + 4, std::uint16_t{0x45});
    check(indicator_property_argument(plain, fixture_base, slot, type) == storage,
          "Native struct setter also receives value storage");
    auto empty = m;
    empty.put(storage, std::uintptr_t{});
    check(indicator_property_argument(empty, fixture_base, slot, type) == 0,
          "A null asset remains null rather than becoming an address of temporary storage");
    for (unsigned test = 0; test != 4; ++test) {
        auto bad = m;
        if (test == 0)
            bad.put(slot + 8, type + 8);
        if (test == 1)
            bad.put(slot + 0x24, std::uint32_t{0x28});
        if (test == 2)
            bad.put(slot, std::uintptr_t{});
        if (test == 3)
            bad.put(metadata + 0x88, fixture_base + indicators::class_reference_getter + 0x10);
        bool rejected{};
        try {
            indicator_property_argument(bad, fixture_base, slot, type);
        } catch (const std::exception &) {
            rejected = true;
        }
        check(rejected, "Reject unready/mistyped properties and unsupported class-reference layouts");
    }
}
void nametag_context_regression() {
    constexpr std::uintptr_t type = 0x100000, meta = 0x110000, fields = 0x120000, inherited = 0x130000,
                             inherited_meta = 0x140000, inherited_fields = 0x150000, value = 0x160000;
    constexpr std::uint64_t template_player = 0x17dc60000, remote_player = 0x200010000;
    Memory m;
    m.put(type, meta);
    m.put(meta, std::uint32_t{0xfc296756});
    m.put(meta + 6, std::uint16_t{0x5a0});
    m.put(meta + 0x2a, std::uint16_t{5});
    m.put(meta + 0x60, fields);
    m.put(fields, std::uint32_t{0xbd35f1ed});
    m.put(fields + 8, std::uint16_t{});
    m.put(fields + 16, inherited);
    m.put(inherited, inherited_meta);
    m.put(inherited_meta, std::uint32_t{0xf78df8b4});
    m.put(inherited_meta + 6, std::uint16_t{0x570});
    m.put(inherited_meta + 0x2a, std::uint16_t{11});
    m.put(inherited_meta + 0x60, inherited_fields);
    m.put(inherited_fields, std::uint32_t{0x81d5aa57});
    m.put(inherited_fields + 8, std::uint16_t{});
    m.put(inherited_fields + 16, fixture_base + engine::uint64_type);
    std::array<std::byte, 0x5a0> original;
    for (unsigned i = 0; i < original.size(); ++i)
        original[i] = std::byte((i * 17) & 255);
    std::memcpy(original.data(), &template_player, 8);
    m.put(value, original);
    const auto copy = nametag_context_copy(m, fixture_base, type, value, remote_player);
    std::uint64_t copied_player{};
    std::memcpy(&copied_player, copy.data(), 8);
    check(copied_player == remote_player, "Nametag context references the remote player's own record");
    check(std::memcmp(copy.data() + 8, original.data() + 8, original.size() - 8) == 0,
          "Preserve every authored style/string/model reference after the inherited player handle");
    std::array<std::byte, 0x5a0> unchanged;
    check(m(value, unchanged.data(), unchanged.size()) && unchanged == original,
          "Nametag preparation must not mutate the native session marker context");
    for (unsigned test = 0; test < 6; ++test) {
        auto bad = m;
        if (test == 0)
            bad.put(meta, std::uint32_t{0x5c53e5e2}); // Previous crashing UIPlayerInfo binding.
        if (test == 1)
            bad.put(meta + 6, std::uint16_t{0x108});
        if (test == 2)
            bad.put(inherited_fields + 8, std::uint16_t{8});
        if (test == 3)
            bad.put(inherited_fields + 16, fixture_base + engine::string_type);
        if (test == 4)
            bad.bytes.erase(value + 0x59f);
        bool rejected{};
        try {
            nametag_context_copy(bad, fixture_base, type, value, test == 5 ? 0 : remote_player);
        } catch (const std::exception &) {
            rejected = true;
        }
        check(rejected, "Reject wrong context type, layout, truncated data, or missing player handle");
    }
}
void creation_regression() {
    constexpr std::uintptr_t page = 0x90000, tail = 0xa0000;
    Memory m;
    NativeCreationList list{0, page, tail, 0, 2, 0};
    m.put(page, std::uintptr_t{0});
    m.put(page + 8, tail);
    for (unsigned i = 0; i < 60; ++i)
        m.put(page + 0x10 + i * 8, std::uintptr_t{0xb0000 + i * 0x100});
    m.put(tail, page | 1);
    m.put(tail + 8, std::uint32_t{2});
    m.put(tail + 0x10, std::uintptr_t{0xc0000});
    m.put(tail + 0x18, std::uintptr_t{0xd0000});
    const auto created = read_native_creation_list(m, list);
    check(created.pages == std::vector<std::uintptr_t>{page, tail} && created.entities.size() == 62 &&
              created.entities[59] == 0xb3b00 && created.entities[60] == 0xc0000 &&
              created.entities[61] == 0xd0000,
          "Blueprint initialization lost entities at a page boundary");
    check(read_native_creation_list(m, {0, tail, tail, 0, 1, 0}).entities.size() == 2,
          "Single blueprint creation page rejected");
    check(read_native_creation_list(m, {}).entities.empty(), "Empty creation list rejected");
    for (unsigned test = 0; test < 10; ++test) {
        auto invalid = m;
        auto bad_list = list;
        if (test == 0)
            invalid.put(tail + 8, std::uint32_t{61});
        if (test == 1)
            invalid.put(tail + 8, std::uint32_t{0});
        if (test == 2)
            invalid.put(page + 8, page);
        if (test == 3)
            invalid.put(page + 8, std::uintptr_t{});
        if (test == 4)
            invalid.put(tail, page);
        if (test == 5)
            invalid.put(tail + 0x18, std::uintptr_t{0xb0000});
        if (test == 6)
            invalid.bytes.erase(tail + 0x10);
        if (test == 7)
            bad_list.pages = 65;
        if (test == 8)
            bad_list.pages = 3;
        if (test == 9)
            bad_list.spare = tail;
        bool rejected{};
        try {
            (void)read_native_creation_list(invalid, bad_list);
        } catch (const std::exception &) {
            rejected = true;
        }
        check(rejected, "Invalid blueprint creation list reached the native initializer");
    }
}
void regression() {
    auto m = fixture();
    auto pose = read_native_pose_layout(m, fixture_base, fixture_holder, max_skater_bones);
    check(pose.count == 395 && pose.buffer == fixture_header + 0x8f0,
          "Live signed -1 fixture_table layout was rejected");
    const auto relative =
        static_cast<std::int64_t>(fixture_table) - static_cast<std::int64_t>(fixture_header + 0x10);
    m.put(fixture_header + 0x10,
          (std::uint64_t{1} << 60) | (static_cast<std::uint64_t>(relative) & 0x0fffffffffffffffULL));
    check(read_native_pose_layout(m, fixture_base, fixture_holder, max_skater_bones).buffer == pose.buffer,
          "Negative relative fixture_table address was not sign extended");
    m.put(fixture_header + 0x10, fixture_table);
    m.put(fixture_table, std::int32_t{1});
    m.put(fixture_table + 8, std::uint32_t{0x8c0});
    check(read_native_pose_layout(m, fixture_base, fixture_holder, max_skater_bones).buffer == pose.buffer,
          "Positive fixture_table index failed");
    for (unsigned test = 0; test < 5; ++test) {
        auto invalid = fixture();
        if (test == 0)
            invalid.put(fixture_table, std::int32_t{-4097});
        if (test == 1)
            invalid.put(fixture_table, std::int32_t{4097});
        if (test == 2)
            invalid.put(fixture_header + 0x10, std::uint64_t{2} << 60);
        if (test == 3)
            invalid.put(fixture_resource + 0xc, std::uint32_t{513});
        if (test == 4)
            invalid.bytes.erase(fixture_table + 18 * 4);
        bool rejected{};
        try {
            (void)read_native_pose_layout(invalid, fixture_base, fixture_holder, max_skater_bones);
        } catch (const std::exception &) {
            rejected = true;
        }
        check(rejected, "Invalid or unreadable animation layout accepted");
    }
    m = fixture();
    m.put(fixture_holder + 0x78, std::uintptr_t{});
    check(!read_native_pose_layout(m, fixture_base, fixture_holder, max_skater_bones).buffer,
          "Streaming fixture_rig not handled");
}
void component_regression() {
    Memory m;
    constexpr std::uintptr_t entity = 0x90000, collection = 0xa0000, component = 0xb0000;
    m.put(entity + 0x70, collection);
    m.put(collection, entity);
    m.put(collection + 8, std::uint8_t{1});
    m.put(collection + 0x20, component);
    m.put(component, fixture_base + engine::skater_component_vtable);
    m.put(component + 0x18, collection);
    m.put(entity + 0x628, std::uintptr_t{});
    check(read_native_skater_component(m, fixture_base, entity) == component,
          "Fresh factory component was rejected before its cache was populated");
    m.put(entity + 0x628, component);
    check(read_native_skater_component(m, fixture_base, entity) == component,
          "Initialized component rejected");
    for (unsigned test = 0; test < 3; ++test) {
        auto invalid = m;
        if (test == 0)
            invalid.put(entity + 0x628, component + 0x100);
        if (test == 1)
            invalid.put(component + 0x18, collection + 0x100);
        if (test == 2)
            invalid.put(collection + 8, std::uint8_t{129});
        bool rejected{};
        try {
            (void)read_native_skater_component(invalid, fixture_base, entity);
        } catch (const std::exception &) {
            rejected = true;
        }
        check(rejected, "Invalid component ownership accepted");
    }
}
void board_regression() {
    Memory m;
    constexpr std::uintptr_t skater = 0x90000, skater_collection = 0xa0000, skater_component = 0xb0000,
                             board = 0xc0000, collection = 0xd0000, component = 0xe0000, blueprint = 0xf0000,
                             data = blueprint + 0x70, name = 0x100000;
    m.put(skater + 0x70, skater_collection);
    m.put(skater_collection, skater);
    m.put(skater_collection + 8, std::uint8_t{1});
    m.put(skater_collection + 0x20, skater_component);
    m.put(skater_component, fixture_base + engine::skater_component_vtable);
    m.put(skater_component + 0x18, skater_collection);
    m.put(skater + 0x628, skater_component);
    m.put(skater_component + 0x60, component);
    m.put(component, fixture_base + engine::board_component_vtable);
    m.put(component + 0x18, collection);
    m.put(component + 0x58, skater_component);
    m.put(collection, board);
    m.put(collection + 8, std::uint8_t{1});
    m.put(collection + 0x20, component);
    m.put(board, fixture_base + engine::board_entity_vtable);
    m.put(board + 0x70, collection);
    m.put(board + 0x20, std::uintptr_t{0x110000});
    m.put(skater + 0x20, std::uintptr_t{0x110000});
    m.put(board + 0xf0, fixture_holder);
    m.put(board + 0x48, data);
    m.put(data, fixture_base + engine::board_data_vtable);
    m.put(blueprint, fixture_base + engine::blueprint_vtable);
    m.put(blueprint + 8, fixture_base + engine::board_blueprint_type);
    m.put(blueprint + 0x68, data | 4);
    m.put(blueprint + 0x18, name);
    constexpr char expected[] = "Gameplay/Skateboard/Skateboard";
    for (std::size_t i = 0; i < sizeof(expected); ++i)
        m.put(name + i, expected[i]);
    const auto found = read_native_board(m, fixture_base, skater);
    check(found.entity == board && found.component == component && found.holder == fixture_holder,
          "Owned skateboard association rejected");
    check(read_native_board_blueprint(m, fixture_base, board) == blueprint,
          "Typed skateboard blueprint rejected");
    for (unsigned test = 0; test < 6; ++test) {
        auto invalid = m;
        if (test == 0)
            invalid.put(component + 0x58, std::uintptr_t{});
        if (test == 1)
            invalid.put(board + 0x20, std::uintptr_t{0x120000});
        if (test == 2)
            invalid.put(collection, skater);
        if (test == 3)
            invalid.put(blueprint + 0x68, data + 8);
        if (test == 4)
            invalid.put(blueprint + 8, fixture_base + engine::board_blueprint_type + 8);
        if (test == 5)
            invalid.put(name, 'X');
        bool rejected{};
        try {
            const auto candidate = read_native_board(invalid, fixture_base, skater);
            (void)read_native_board_blueprint(invalid, fixture_base, candidate.entity);
        } catch (const std::exception &) {
            rejected = true;
        }
        check(rejected, "Foreign or invalid skateboard accepted");
    }
    m.put(skater_component + 0x60, std::uintptr_t{});
    check(!read_native_board(m, fixture_base, skater).entity, "Absent skateboard not handled");

    constexpr std::uintptr_t mesh = 0x130000, mesh_list = 0x140000, parent = 0x150000;
    m.put(collection + 8, std::uint8_t{2});
    m.put(collection + 0x40, mesh);
    m.put(mesh, fixture_base + engine::skater_appearance_vtable);
    m.put(mesh + 0x18, collection);
    m.put(mesh + 0x90, std::uintptr_t{});
    m.put(mesh + 0x98, std::uintptr_t{});
    m.put(mesh + 0xa0, std::uintptr_t{});
    m.put(board + 0x40, parent);
    m.put(fixture_holder, fixture_base + engine::board_holder_vtable);
    m.put(fixture_holder + 0x20, std::uintptr_t{0x110000});
    m.put(fixture_holder + 0x30, parent);
    m.put(fixture_holder + 0x28, std::uint64_t{0x8006});
    m.put(fixture_holder + 0x94, std::uint8_t{});
    auto visual = read_native_board_visual(m, fixture_base, board);
    check(!visual.initialized && !visual.enabled && !visual.meshes,
          "Uninitialized board incorrectly reported render-ready");
    m.put(fixture_holder + 0x28, std::uint64_t{0x900e});
    m.put(fixture_holder + 0x94, std::uint8_t{1});
    m.put(mesh + 0x90, mesh_list);
    m.put(mesh + 0x98, mesh_list + 3 * 8);
    m.put(mesh + 0xa0, mesh_list + 4 * 8);
    visual = read_native_board_visual(m, fixture_base, board);
    check(visual.initialized && visual.enabled && visual.meshes == 3,
          "Initialized board meshes not recognized");
    // Relocate the constructed holder into the board allocation, as observed in both live actors.
    const auto embedded = board + dingosdk::addr::native_skater::board_embedded_holder_offset;
    auto render = m;
    for (const auto& [address, byte] : m.bytes)
        if (address >= fixture_holder && address < fixture_holder + 0x100)
            render.bytes[embedded + address - fixture_holder] = byte;
    render.put(board + 0xf0, embedded);
    check(read_native_board_render_owner(render, fixture_base, embedded) == board, "Render owner not resolved");
    for (unsigned test = 0; test < 5; ++test) {
        auto invalid = render;
        if (test == 0) invalid.put(board, fixture_base + engine::board_entity_vtable + 8);
        if (test == 1) invalid.put(board + 0xf0, fixture_holder);
        if (test == 2) invalid.put(embedded + 0x20, std::uintptr_t{0x120000});
        if (test == 3) invalid.put(embedded + 0x30, parent + 8);
        if (test == 4) invalid.put(mesh + 0x18, skater_collection);
        bool rejected{};
        try { (void)read_native_board_render_owner(invalid, fixture_base, embedded); }
        catch (const std::exception&) { rejected = true; }
        check(rejected, "Unowned render board accepted");
    }
    for (unsigned test = 0; test < 7; ++test) {
        auto invalid = m;
        if (test == 0)
            invalid.put(fixture_holder + 0x20, std::uintptr_t{0x120000});
        if (test == 1)
            invalid.put(fixture_holder + 0x30, parent + 8);
        if (test == 2)
            invalid.put(fixture_holder, fixture_base + engine::board_holder_vtable + 8);
        if (test == 3)
            invalid.put(mesh + 0x98, mesh_list - 8);
        if (test == 4)
            invalid.put(mesh + 0xa0, mesh_list + 65 * 8);
        if (test == 5)
            invalid.put(mesh + 0x98, mesh_list + 3);
        if (test == 6)
            invalid.put(mesh + 0x18, skater_collection);
        bool rejected{};
        try {
            (void)read_native_board_visual(invalid, fixture_base, board);
        } catch (const std::exception &) {
            rejected = true;
        }
        check(rejected, "Unsafe skateboard render resource accepted");
    }
}
void probe(DWORD pid, std::uintptr_t entity) {
    const auto process = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    check(process != nullptr, "Cannot open game for read-only inspection");
    struct Close {
        HANDLE handle;
        ~Close() { CloseHandle(handle); }
    } close{process};
    auto read = [&](std::uintptr_t address, void *out, std::size_t size) {
        SIZE_T done{};
        return ReadProcessMemory(process, reinterpret_cast<const void *>(address), out, size, &done) &&
               done == size;
    };
    auto pointer = [&](std::uintptr_t address) {
        return native_pose_detail::value<std::uintptr_t>(read, address, "live pointer");
    };
    check(pointer(entity) == fixture_base + engine::skater_entity_vtable, "Live entity type differs");
    const auto component = read_native_skater_component(read, fixture_base, entity);
    check(pointer(component) == fixture_base + engine::skater_component_vtable, "Live skater component type differs");
    const auto pose =
        read_native_pose_layout(read, fixture_base, pointer(component + 0xa0), max_skater_bones);
    check(pose.buffer && pose.count, "Live pose not ready");
    struct Bone {
        std::array<float, 4> scale, rotation, position;
    };
    static_assert(sizeof(Bone) == 0x30);
    std::vector<Bone> bones(pose.count);
    check(read(pose.buffer, bones.data(), bones.size() * sizeof(Bone)), "Live pose is unreadable");
    for (const auto &bone : bones) {
        const Transform t{{bone.position[0], bone.position[1], bone.position[2]},
                          bone.rotation,
                          {bone.scale[0], bone.scale[1], bone.scale[2]}};
        check(valid_transform(t), "Live pose contains an invalid transform");
    }
    std::cout << "Read-only live probe: " << pose.count << " valid bone transforms; pose buffer=0x"
              << std::hex << pose.buffer << ". No game memory was changed.\n";
    const auto board = read_native_board(read, fixture_base, entity);
    check(board.entity != 0, "Live skateboard not ready");
    const auto blueprint = read_native_board_blueprint(read, fixture_base, board.entity);
    const auto board_pose = read_native_pose_layout(read, fixture_base, board.holder, max_board_bones - 1);
    check(board_pose.buffer && board_pose.count, "Live skateboard rig not ready");
    bones.resize(board_pose.count);
    check(read(board_pose.buffer, bones.data(), bones.size() * sizeof(Bone)),
          "Live skateboard pose unreadable");
    for (const auto &bone : bones)
        check(valid_transform({{bone.position[0], bone.position[1], bone.position[2]},
                               bone.rotation,
                               {bone.scale[0], bone.scale[1], bone.scale[2]}}),
              "Invalid live skateboard bone");
    std::cout << "Read-only skateboard probe: " << std::dec << board_pose.count << " valid bones; entity=0x"
              << std::hex << board.entity << "; blueprint=0x" << blueprint << ".\n";
    const auto visual = read_native_board_visual(read, fixture_base, board.entity);
    std::cout << "Skateboard render resources: initialized=" << visual.initialized
              << ", enabled=" << visual.enabled << ", meshes=" << std::dec << visual.meshes << ".\n";
    const CosmeticMemory cosmetics{read, fixture_base};
    Appearance appearance{cosmetics.capture(entity), cosmetics.capture(board.entity)};
    check(valid_appearance(appearance), "Live cosmetic recipes are invalid");
    Packet packet;
    packet.kind = PacketKind::cosmetics;
    packet.session = 1;
    packet.epoch = 1;
    packet.map = 1;
    packet.appearance = appearance;
    const auto bytes = encode(packet);
    const auto decoded = decode(bytes);
    check(decoded && decoded->appearance == appearance, "Live cosmetic packet does not round trip");
    std::cout << "Read-only cosmetics probe: " << appearance.skater.items.size() << " skater slots, "
              << appearance.board.items.size() << " board slots, " << bytes.size()
              << " wire bytes. Slot/category/parameter definitions validated against loaded assets.\n";
}
void cosmetic_layout_regression() {
    const CosmeticRecipe recipe{
        skater_recipe_key, 2, {0, 0x3f000000}, {{11, "Own_Shirt", {5}}, {12, "", {}}}};
    BorrowedCosmeticRecipe borrowed(recipe);
    const auto read_self = [](std::uintptr_t p, void *out, std::size_t size) {
        SIZE_T done{};
        return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void *>(p), out, size, &done) &&
               done == size;
    };
    const CosmeticMemory live{read_self, fixture_base};
    check(live.array<std::uint32_t>(reinterpret_cast<std::uintptr_t>(borrowed.value.scalars), 64) ==
              recipe.scalars,
          "Borrowed native scalar header/layout differs");
    const auto items =
        live.array<NativeCosmeticItem>(reinterpret_cast<std::uintptr_t>(borrowed.value.items), 64);
    check(items.size() == 2 && items[0].hash == cosmetic_asset_hash("Own_Shirt") && items[0].slot == 11 &&
              items[1].asset && !*items[1].asset && items[1].parameters && !items[1].hash,
          "Borrowed native item layout or empty native values differ");
    check(live.array<std::uint32_t>(reinterpret_cast<std::uintptr_t>(items[0].parameters), 128) ==
                  recipe.items[0].parameters &&
              live.count(reinterpret_cast<std::uintptr_t>(borrowed.value.mask), 4, 64) == 0 &&
              !borrowed.value.word && !borrowed.value.flag,
          "Native transient state must not be copied from peers");
    Memory m;
    constexpr std::uintptr_t res = 0x100000, slots = 0x110000, slot = 0x120000, scalars = 0x130000,
                             parameters = 0x140000, manager = 0x150000, buckets = 0x160000, node = 0x170000,
                             asset = 0x180000, name = 0x190000, categories = 0x200000, category = 0x210000;
    m.put(res + 0x38, recipe.key);
    m.put(res + 0x3c, recipe.version);
    m.put(res + 0x28, slots);
    m.put(res + 0x30, scalars);
    m.put(slots - 4, std::uint32_t{1});
    m.put(scalars - 4, std::uint32_t{2});
    m.put(slots + 8, slot | 4);
    m.put(slot + 8, fixture_base + engine::cosmetic_slot_type);
    m.put(slot + 0x4c, std::uint32_t{11});
    m.put(slot + 0x18, parameters);
    m.put(parameters - 4, std::uint32_t{1});
    m.put(slot + 0x30, category | 4);
    m.put(category + 0x38, std::uint32_t{77});
    m.put(fixture_base + engine::cosmetics_manager, manager);
    m.put(manager, fixture_base + engine::cosmetics_manager_vtable);
    m.put(manager + 0xa8, std::uint8_t{1});
    m.put(manager + 0x30, buckets);
    m.put(manager + 0x38, std::uint32_t{1});
    m.put(manager + 0x3c, std::uint32_t{1});
    m.put(buckets, node);
    m.put(node, cosmetic_asset_hash("Own_Shirt"));
    m.put(node + 8, asset | 4);
    m.put(node + 0x10, std::uintptr_t{0});
    m.put(asset + 0x38, name);
    m.put(asset + 0x48, cosmetic_asset_hash("Own_Shirt"));
    m.put(asset + 0x20, categories);
    m.put(categories - 4, std::uint32_t{1});
    m.put(categories, category | 4);
    const std::string text = "Own_Shirt";
    for (std::size_t i = 0; i <= text.size(); ++i)
        m.put(name + i, text.c_str()[i]);
    auto one = recipe;
    one.items.resize(1);
    CosmeticMemory{std::cref(m), fixture_base}.validate(res, one);
    const auto reject = [&](const Memory &bad, const CosmeticRecipe &r) {
        try {
            CosmeticMemory{std::cref(bad), fixture_base}.validate(res, r);
        } catch (const std::exception &) {
            return true;
        }
        return false;
    };
    auto wrong = one;
    wrong.items[0].slot++;
    check(reject(m, wrong), "Native validation must reject wrong slot order");
    wrong = one;
    wrong.items[0].parameters.clear();
    check(reject(m, wrong), "Native validation must reject wrong parameter shape");
    wrong = one;
    wrong.scalars.clear();
    check(reject(m, wrong), "Native validation must reject wrong scalar shape");
    wrong = one;
    wrong.items[0].asset = "Unknown";
    check(reject(m, wrong), "Native validation must reject missing assets");
    // A peer's modded item becomes the first installed default for its slot, or nothing.
    const CosmeticMemory fake{std::cref(m), fixture_base};
    auto modded = wrong;
    const std::array<std::string_view, 2> fallbacks{"Own_NotInstalled", "Own_Shirt"};
    const auto swaps = fake.substitute_missing(res, modded, fallbacks);
    check(swaps.size() == 1 && swaps[0].first == "Unknown" && swaps[0].second == "Own_Shirt" &&
              modded.items[0].asset == "Own_Shirt" && modded.items[0].parameters == one.items[0].parameters &&
              !reject(m, modded),
          "A missing peer item must become the installed default for its slot");
    modded = wrong;
    const std::array<std::string_view, 1> none{"Own_NotInstalled"};
    fake.substitute_missing(res, modded, none);
    check(modded.items[0].asset.empty() && !reject(m, modded), "A missing peer item without a default must become empty");
    modded = one;
    check(fake.substitute_missing(res, modded, fallbacks).empty() && modded == one, "Installed peer items must stay");
    // A peer whose mods add slots (or who lacks this game's): items go to this game's slots by slot hash.
    const auto own = [](std::uint32_t, std::size_t size) { return std::vector<std::uint32_t>(size, 7); };
    modded = one;
    check(fake.fit_slots(res, modded, own) == std::pair<std::size_t, std::size_t>{} && modded == one,
          "A recipe with this game's slots must not be touched");
    modded.items = {{99, "Own_Sticker", {1, 2}}, one.items[0]};
    check(fake.fit_slots(res, modded, own) == std::pair<std::size_t, std::size_t>{0, 1} && modded == one && !reject(m, modded),
          "An item in a slot this game lacks must be left out, and the rest kept");
    modded.items = {{99, "Own_Sticker", {1, 2}}};
    check(fake.fit_slots(res, modded, own) == std::pair<std::size_t, std::size_t>{1, 1} && modded.items.size() == 1 &&
              modded.items[0] == CosmeticSlot{11, "", {7}} && !reject(m, modded),
          "A slot the peer lacks must stay empty with this player's parameters");
    modded = one;
    modded.items[0].parameters = {1, 2, 3};
    check(fake.fit_slots(res, modded, own) == std::pair<std::size_t, std::size_t>{} &&
              modded.items[0] == CosmeticSlot{11, "Own_Shirt", {7}} && !reject(m, modded),
          "An item whose slot takes other parameters here must keep its place");
    {
        // A plugin's stand-ins (stand_ins.h): the whole catalog walked, the items that fit the slot
        // tried in the policy's order, a blocked (paid) item never taken.
        auto cat = m;
        constexpr std::uintptr_t node2 = 0x220000, asset2 = 0x230000, name2 = 0x240000, node3 = 0x250000,
                                 asset3 = 0x260000, name3 = 0x270000, categories3 = 0x280000, category3 = 0x290000;
        const auto add = [&](std::uintptr_t n, std::uintptr_t a, std::uintptr_t t, std::uintptr_t cats, std::uintptr_t next,
                             const std::string &key) {
            cat.put(n, cosmetic_asset_hash(key));
            cat.put(n + 8, a | 4);
            cat.put(n + 0x10, next);
            cat.put(a + 0x38, t);
            cat.put(a + 0x48, cosmetic_asset_hash(key));
            cat.put(a + 0x20, cats);
            for (std::size_t i = 0; i <= key.size(); ++i) cat.put(t + i, key.c_str()[i]);
        };
        cat.put(manager + 0x3c, std::uint32_t{3});
        cat.put(node + 0x10, node2);
        add(node2, asset2, name2, categories, node3, "Own_Hoodie"); // the shirt's category (77)
        cat.put(categories3 - 4, std::uint32_t{1});
        cat.put(categories3, category3 | 4);
        cat.put(category3 + 0x38, std::uint32_t{78});
        add(node3, asset3, name3, categories3, 0, "Own_Cap"); // another category
        const CosmeticMemory memory{std::cref(cat), fixture_base};
        const auto catalog = memory.catalog();
        check(catalog.size() == 3 && catalog[1].name == "Own_Hoodie" && catalog[2].categories == std::vector<std::uint32_t>{78},
              "The catalog walk must find every installed item and its categories");
        check(memory.slot_category(res, 0) == 77, "A slot's category must be read");
        std::vector<std::string> fits;
        for (const auto &item : catalog)
            if (std::find(item.categories.begin(), item.categories.end(), 77U) != item.categories.end()) fits.push_back(item.name);
        check(fits == std::vector<std::string>{"Own_Shirt", "Own_Hoodie"}, "Only the slot's items are candidates");
        const auto dress = [&](const stand_ins::Policy &policy, std::uint64_t outfit, auto blocked) {
            auto r = wrong; // wears "Unknown", which is not installed
            memory.substitute_missing_each(
                res, r,
                [&](std::size_t, const CosmeticSlot &missing) {
                    auto c = stand_ins::order(policy, fits, outfit, missing.slot, missing.asset);
                    c.push_back("Own_Shirt"); // the game's default after them
                    return c;
                },
                blocked);
            check(!reject(cat, r), "A stand-in must pass native validation");
            return r.items[0].asset;
        };
        const auto nothing_blocked = [](const std::string &) { return false; };
        stand_ins::Policy first;
        check(dress(first, 1, nothing_blocked) == "Own_Shirt", "\"first\" takes the first that fits");
        stand_ins::Policy random;
        random.pick = stand_ins::Pick::random;
        std::set<std::string> seen;
        for (std::uint32_t seed = 0; seed < 64; ++seed) {
            random.seed = seed;
            const auto picked = dress(random, 42, nothing_blocked);
            check(picked == dress(random, 42, nothing_blocked), "One outfit must get the same stand-in every time");
            seen.insert(picked);
        }
        check(seen == std::set<std::string>{"Own_Shirt", "Own_Hoodie"}, "\"random\" must pick among every item that fits");
        const auto paid = [](const std::string &asset) { return asset == "Own_Hoodie"; };
        for (std::uint32_t seed = 0; seed < 64; ++seed) {
            random.seed = seed;
            check(dress(random, 42, paid) == "Own_Shirt", "A paid store item must never stand in");
        }
        std::vector<std::string> many;
        for (int i = 0; i < 50; ++i) many.push_back("Item" + std::to_string(i));
        auto shuffled = stand_ins::order(random, many, 7, 11, "Unknown");
        check(shuffled != many, "\"random\" must change the order");
        std::sort(shuffled.begin(), shuffled.end());
        auto sorted = many;
        std::sort(sorted.begin(), sorted.end());
        check(shuffled == sorted, "\"random\" must keep every candidate once");
        check(stand_ins::order(first, many, 7, 11, "Unknown") == many, "\"first\" must keep the order given");
        // Excluded items: names with "*" for any run of characters, any case, taken out after the shuffle.
        stand_ins::Policy blocked;
        blocked.exclude = {"own_hoodie", "item1*"}; // set() keeps them lower case
        check(stand_ins::excluded(blocked, "Own_Hoodie") && stand_ins::excluded(blocked, "ITEM12") &&
                  !stand_ins::excluded(blocked, "Own_Shirt") && !stand_ins::excluded(blocked, "Item2") && !stand_ins::excluded(blocked, ""),
              "An exclude list matches whole names and starts, in any case");
        check(stand_ins::excluded(stand_ins::Policy{}, "own_reskateshape_00000000000000a1") &&
                  !stand_ins::excluded(stand_ins::Policy{}, "Own_DeckGripCutout_Gen_Popsicle_00001"),
              "A board's shape stands in for nobody's missing grip cutout, whatever a plugin leaves out");
        const auto star = [](std::string_view n, std::string_view r) { return stand_ins::fits(n, r); };
        check(star("own_costume_gen_ghostskater_00001", "*costume_gen_ghostskater_00001") &&
                  star("costume_gen_ghostskater_00001", "*costume_gen_ghostskater_00001") &&
                  star("own_costume_gen_ghostskater_00001", "*ghostskater*") && star("abcabd", "*abd") &&
                  star("own_hat", "own*hat") && star("own_hat", "own_hat*") && star("x", "*") &&
                  !star("own_costume_gen_ghostskater_00002", "*ghostskater_00001") && !star("own_hat", "own*cap") &&
                  !star("own_hat_", "own_hat") && !star("hat", "*hat*x"),
              "A star stands for any run of characters, anywhere in a rule");
        // The matcher agrees with a plain one on every short name and rule of a small alphabet, and
        // rules made to be slow against long names still give the right answer.
        const auto plain = [](std::string_view n, std::string_view r) {
            std::vector<std::vector<bool>> can(n.size() + 1, std::vector<bool>(r.size() + 1));
            can[0][0] = true;
            for (std::size_t j = 1; j <= r.size(); ++j) can[0][j] = r[j - 1] == '*' && can[0][j - 1];
            for (std::size_t i = 1; i <= n.size(); ++i)
                for (std::size_t j = 1; j <= r.size(); ++j)
                    can[i][j] = r[j - 1] == '*' ? can[i - 1][j] || can[i][j - 1] : r[j - 1] == n[i - 1] && can[i - 1][j - 1];
            return static_cast<bool>(can[n.size()][r.size()]);
        };
        const auto words = [](std::string_view letters, std::size_t longest) {
            std::vector<std::string> out{""};
            for (std::size_t from = 0; from < out.size(); ++from)
                if (out[from].size() < longest)
                    for (const auto c : letters) out.push_back(out[from] + c);
            return out;
        };
        const auto names = words("ab", 7), rules = words("ab*", 5);
        std::size_t disagree = 0;
        for (const auto &n : names)
            for (const auto &r : rules) disagree += star(n, r) != plain(n, r);
        check(disagree == 0, "The star matcher must agree with a plain one");
        const std::string long_name(255, 'a');
        std::string many_stars;
        for (int i = 0; i < 127; ++i) many_stars += "*a";
        check(!star(long_name, "*" + std::string(253, 'a') + "b") && star(long_name, "*" + std::string(254, 'a')) &&
                  star(long_name, many_stars + "*") && !star(long_name, many_stars + "*b") &&
                  star(std::string(254, 'a'), "a*" + std::string(253, 'a')) &&
                  !star(std::string(253, 'a'), "a*" + std::string(253, 'a')),
              "Long names and rules made to be slow must still match right");
        blocked.pick = stand_ins::Pick::random;
        for (std::uint32_t seed = 0; seed < 64; ++seed) {
            blocked.seed = random.seed = seed;
            auto full = stand_ins::order(random, many, 7, 11, "Unknown");
            auto kept = stand_ins::order(blocked, many, 7, 11, "Unknown");
            std::erase_if(full, [&](const std::string &c) { return stand_ins::excluded(blocked, c); });
            std::erase_if(kept, [&](const std::string &c) { return stand_ins::excluded(blocked, c); });
            check(full == kept && full.size() == 39, "Blocking items must not move the others' order");
            // The engine thread orders positions in its lists, not the names: the same order.
            std::vector<std::uint32_t> positions;
            for (std::uint32_t i = 0; i < many.size(); ++i) positions.push_back(i);
            const auto ordered = stand_ins::order(random, positions, 7, 11, "Unknown");
            const auto shuffled_names = stand_ins::order(random, many, 7, 11, "Unknown");
            bool same = ordered.size() == many.size();
            for (std::size_t i = 0; same && i < ordered.size(); ++i) same = shuffled_names[i] == many[ordered[i]];
            check(same, "Positions and names must be ordered alike");
        }
        // The store: one owner at a time, the exclude list kept lower case, cleared only by its owner.
        stand_ins::Policy mine;
        mine.owner = "mine";
        const auto before = stand_ins::generation();
        check(stand_ins::set(mine).empty() && stand_ins::generation() > before, "A policy is set and counted");
        stand_ins::Policy theirs;
        theirs.owner = "theirs";
        check(!stand_ins::set(theirs).empty(), "Another plugin's is refused while one holds it");
        mine.exclude = {"OWN_HOODIE"};
        check(stand_ins::set(mine).empty() && stand_ins::current()->exclude_names.contains("own_hoodie") &&
                  stand_ins::current()->exclude.empty(),
              "The exclude list is kept lower case");
        mine.items = {"Own_Hoodie", "Own_Shirt", "OWN_HOODIE_2"};
        mine.exclude = {"Own_Hoodie*"};
        check(stand_ins::set(mine).empty() && stand_ins::current()->kept == std::vector<bool>{false, true, false},
              "set() works out which items the exclude list leaves");
        mine.exclude.assign(stand_ins::max_exclude + 1, "own_hat*");
        check(stand_ins::set(mine).empty() && stand_ins::current()->exclude.size() == stand_ins::max_exclude,
              "No more exclude rules with a star are kept than the limit");
        // Plain names: many more, looked up in a set, and matched in any case.
        mine.items.clear();
        mine.exclude.clear();
        for (std::size_t i = 0; i < 500; ++i) mine.exclude.push_back("Own_Item_" + std::to_string(i));
        mine.exclude.push_back("Own_Cap*");
        check(stand_ins::set(mine).empty() && stand_ins::current()->exclude_names.size() == 500 &&
                  stand_ins::current()->exclude == std::vector<std::string>{"own_cap*"},
              "Plain names go to the set, rules with a star to the list");
        const auto named = stand_ins::current();
        check(stand_ins::excluded(*named, "OWN_ITEM_499") && stand_ins::excluded(*named, "own_item_0") &&
                  stand_ins::excluded(*named, "Own_Cap_Red") && !stand_ins::excluded(*named, "Own_Item_500") &&
                  !stand_ins::excluded(*named, "Own_Item_49x"),
              "A plain name leaves out that item only, in any case, beside the star rules");
        mine.exclude.assign(stand_ins::max_exclude_names + 10, "");
        for (std::size_t i = 0; i < mine.exclude.size(); ++i) mine.exclude[i] = "n" + std::to_string(i);
        check(stand_ins::set(mine).empty() && stand_ins::current()->exclude_names.size() == stand_ins::max_exclude_names,
              "No more plain names are kept than their limit");
        stand_ins::clear("theirs");
        check(stand_ins::current() != nullptr, "Only the owner clears it");
        stand_ins::clear("mine");
        check(!stand_ins::current(), "Cleared, the defaults are back");
        stand_ins::Policy board_only;
        board_only.parts = stand_ins::Parts::board;
        check(!stand_ins::covers(board_only, false) && stand_ins::covers(board_only, true) && stand_ins::covers(first, false),
              "A policy covers the parts it names");
        // Seeded by the player, not their outfit: changing one item keeps another's stand-in.
        {
            stand_ins::Policy roulette;
            roulette.pick = stand_ins::Pick::random;
            roulette.seed = 9;
            const std::uint64_t outfit_a = 111, outfit_b = 222; // the same player before and after a change
            const auto unchanged = stand_ins::order(roulette, many, stand_ins::who(42, outfit_a), 11, "Mod_Hoodie");
            const auto changed = stand_ins::order(roulette, many, stand_ins::who(42, outfit_b), 11, "Mod_Hoodie");
            check(unchanged == changed, "A player's stand-in for one item stays while they change another");
            bool differs = false;
            for (std::uint64_t other = 43; other < 60 && !differs; ++other)
                differs = stand_ins::order(roulette, many, stand_ins::who(other, outfit_a), 11, "Mod_Hoodie") != unchanged;
            check(differs, "Other players get other stand-ins for the same item");
            check(stand_ins::who(0, outfit_a) == outfit_a && stand_ins::who(0, outfit_b) != stand_ins::who(0, outfit_a),
                  "Without a player, the outfit seeds it as before");
        }
    }
    auto bad = m;
    bad.put(categories, category + 0x100);
    bad.put(category + 0x138, std::uint32_t{88});
    check(reject(bad, one), "Native validation must reject wrong asset categories");
    bad = m;
    bad.put(node, std::uint32_t{9});
    bad.put(node + 0x10, node);
    check(reject(bad, one), "Catalog cycles must terminate");
    bad = m;
    bad.put(slots - 4, std::uint32_t{0x7fffffff});
    check(reject(bad, one), "Native cosmetic arrays must be bounded");
}
// What a skater has to draw, read from its parts, and what is said of it (skater_models.h).
void skater_models_regression() {
    namespace layout = dingosdk::addr::native_cosmetics;
    constexpr std::uintptr_t entity = 0x300000, collection = 0x310000, cosmetic = 0x320000, appearance = 0x330000,
                             list = 0x340000, items = 0x350000, names = 0x360000;
    Memory m;
    m.put(entity, fixture_base + engine::skater_entity_vtable);
    m.put(entity + 0x70, collection);
    m.put(collection, entity);
    m.put(collection + 8, std::uint8_t{2});
    m.put(collection + 0x20, cosmetic);
    m.put(collection + 0x40, appearance);
    m.put(cosmetic, fixture_base + layout::cosmetic_component_vtable);
    m.put(cosmetic + 0x18, collection);
    m.put(cosmetic + layout::outfit_changed, std::uint8_t{});
    m.put(cosmetic + layout::look_changed, std::uint8_t{});
    m.put(appearance, fixture_base + engine::skater_appearance_vtable);
    m.put(appearance + 0x18, collection);
    const auto item = [&](std::size_t i, const std::string &slot, std::uint32_t state) {
        const auto at = items + i * 0x1000, name = names + i * 0x1000;
        m.put(list + i * 8, at);
        m.put(at + layout::item_owner, appearance + layout::appearance_item_owner);
        m.put(at + layout::item_name, name);
        m.put(at + layout::item_state, state);
        for (std::size_t c = 0; c <= slot.size(); ++c) m.put(name + c, slot.c_str()[c]);
    };
    item(0, "Characters/Slots/Top_Slot", 3);
    item(1, "Characters/Slots/Hat_Slot", 1);
    item(2, "Shoes_Slot", 2);
    m.put(appearance + layout::appearance_items, list);
    m.put(appearance + layout::appearance_items + 8, list + 24);
    m.put(appearance + layout::appearance_items + 16, list + 32);
    const auto look = [&](bool named) { return read_skater_models(m, fixture_base, entity, named); };
    auto found = look(true);
    check(found.parts == 3 && found.loaded == 2 && !found.dressing && found.names == "Top_Slot, Shoes_Slot",
          "A skater's loaded parts differ");
    check(look(false).names.empty() && look(false).loaded == 2, "Names were read without being asked for");
    m.put(cosmetic + layout::look_changed, std::uint8_t{1});
    check(look(false).dressing, "An outfit not taken up yet was missed");
    m.put(items + 0x1000 + layout::item_owner, appearance); // another component's
    check(look(false).parts == 2, "Another component's part was counted");
    m.put(appearance + layout::appearance_items + 8, list + 4);
    bool rejected{};
    try {
        (void)look(false);
    } catch (const std::exception &) {
        rejected = true;
    }
    check(rejected, "A torn part array was read");
    m.put(appearance + layout::appearance_items, std::uintptr_t{});
    m.put(appearance + layout::appearance_items + 8, std::uintptr_t{});
    m.put(appearance + layout::appearance_items + 16, std::uintptr_t{});
    check(!look(true).parts, "A skater without parts yet was not read as one");

    using Says = ModelWatch::Says;
    constexpr std::uint64_t second = 1'000'000, begin = 100 * second;
    const SkaterModels none{45, 0, false, {}}, some{45, 9, false, {}}, all{45, 14, false, {}}, changing{45, 14, true, {}};
    ModelWatch watch;
    watch.start(begin);
    check(watch.due(begin) && !watch.due(begin + ModelWatch::look_every - 1) && watch.due(begin + ModelWatch::look_every),
          "The models are not looked at twice a second");
    // Steps every half second from `from` up to and including `to`: what was said, in order.
    const auto run = [&](const SkaterModels &models, std::uint64_t from, std::uint64_t to) {
        std::vector<Says> said;
        for (auto now = from; now <= to; now += ModelWatch::look_every)
            if (const auto says = watch.step(models, now); says != Says::nothing) said.push_back(says);
        return said;
    };
    // The ordinary case: a second of nothing, parts coming in, then no change for two seconds.
    check(run(none, begin, begin + second).empty() && run(some, begin + second * 3 / 2, begin + 3 * second).empty(),
          "A skater still loading was said");
    check(run(all, begin + second * 7 / 2, begin + 20 * second) == std::vector{Says::settled}, "Loaded models are not said once");
    // Gone again for five seconds, then back.
    check(run(none, begin + second * 41 / 2, begin + 25 * second).empty(), "Missing models were said before five seconds");
    check(run(none, begin + second * 51 / 2, begin + 60 * second) == std::vector{Says::waiting}, "Missing models are not said once");
    check(run(all, begin + second * 121 / 2, begin + 70 * second) == std::vector{Says::loaded, Says::settled},
          "Models that came late are not said");
    // An outfit the game never takes up counts as missing; one changed now and then does not.
    check(run(changing, begin + second * 141 / 2, begin + 80 * second) == std::vector{Says::waiting}, "An outfit never taken up was not said");
    watch.start(begin);
    for (unsigned i = 0; i < 40; ++i)
        check(watch.step(i % 4 ? all : changing, begin + i * ModelWatch::look_every) == Says::nothing, "Changing outfits were said");
    // Out of range nobody looks, and that is not waiting.
    watch.start(begin);
    check(run(none, begin, begin + 4 * second).empty() && watch.step(none, begin + 60 * second) == Says::nothing,
          "Time out of range was counted as waiting");
    // Models that cannot be read: said after five seconds too, once until they are read or the skater goes.
    const auto failed = [&](std::uint64_t from, std::uint64_t to) {
        unsigned said{};
        for (auto now = from; now <= to; now += ModelWatch::look_every)
            if (watch.unread(now)) ++said;
        return said;
    };
    watch.start(begin);
    check(!failed(begin, begin + second * 9 / 2) && failed(begin + 5 * second, begin + 20 * second) == 1,
          "Models that cannot be read were not said once after five seconds");
    check(watch.step(all, begin + second * 41 / 2) == Says::nothing && !failed(begin + 21 * second, begin + second * 51 / 2) &&
              failed(begin + 26 * second, begin + 40 * second) == 1,
          "Reading the models did not end what was said of them");
    watch.away();
    check(!failed(begin + second * 81 / 2, begin + 45 * second) && failed(begin + second * 91 / 2, begin + 50 * second) == 1,
          "Time away was counted as failing to read the models");
    watch.start(begin);
    check(watch.step(none, begin) == Says::nothing && failed(begin + second / 2, begin + 10 * second) == 1 &&
              watch.step(none, begin + second * 21 / 2) == Says::nothing,
          "Models that could not be read were counted as missing");
}
void sound_binding_regression() {
    Memory m;
    constexpr std::uintptr_t local = 0x100000, remote = 0x110000, local_collection = 0x200000,
                             remote_collection = 0x210000, source = 0x300000, peer = 0x310000,
                             manager = 0x400000, context = 0x500000, data = 0x600000;
    for (const auto actor : {local, remote}) {
        const auto collection = actor == local ? local_collection : remote_collection;
        const auto component = actor == local ? source : peer;
        m.put(actor, fixture_base + engine::skater_entity_vtable);
        m.put(actor + 0x20, context);
        m.put(actor + 0xf8, actor == local ? std::uintptr_t{0x700000} : std::uintptr_t{});
        m.put(actor + 0x70, collection);
        m.put(collection, actor);
        m.put(collection + 8, std::uint8_t{1});
        m.put(collection + 0x20, component);
        m.put(component, fixture_base + engine::skater_audio_component_vtable);
        m.put(component + 8, data);
        m.put(component + 0x18, collection);
        m.put(component + 0x74, static_cast<std::uint16_t>(actor == local ? 3 : 5));
        m.put(component + 0x76, std::uint8_t{});
    }
    m.put(fixture_base + engine::audio_manager, manager);
    m.put(manager, fixture_base + engine::audio_manager_vtable);
    m.put(fixture_base + engine::audio_manager_vtable + 0x20, fixture_base + engine::audio_manager_update);
    const auto binding = read_native_audio_binding(m, fixture_base, local, remote, context);
    check(binding.component == peer && binding.manager == manager && binding.handle == 5,
          "Already-created native remote voice must be reused, not rejected");
    for (const auto handle : {std::uint16_t{0}, std::uint16_t{7}}) {
        m.put(peer + 0x74, handle);
        check(read_native_audio_binding(m, fixture_base, local, remote, context).handle == handle,
              "Native sound handle creation/replacement must be re-read from the component");
    }
    for (unsigned failure = 0; failure < 8; ++failure) {
        auto bad = m;
        if (failure == 0)
            bad.put(peer + 0x74, std::uint16_t{3});
        if (failure == 1)
            bad.put(peer + 0x74, std::uint16_t{1});
        if (failure == 2)
            bad.put(peer + 0x76, std::uint8_t{1});
        if (failure == 3)
            bad.put(remote + 0xf8, std::uintptr_t{0x700000});
        if (failure == 4)
            bad.put(remote + 0x20, context + 8);
        if (failure == 5)
            bad.put(peer + 0x18, local_collection);
        if (failure == 6)
            bad.put(peer + 8, data + 8);
        if (failure == 7)
            bad.put(manager, fixture_base + engine::audio_manager_vtable + 8);
        bool rejected = false;
        try {
            (void)read_native_audio_binding(bad, fixture_base, local, remote, context);
        } catch (const std::exception &) {
            rejected = true;
        }
        check(rejected, "Unsafe local/foreign/stale sound binding accepted");
    }
}
void sound_layout_regression() {
    AudioState s;
    for (std::size_t i = 0; i < s.values.size(); ++i)
        s.values[i] = static_cast<float>(i) * .125f;
    // Material words whose slots the root level's grid has (base_material_slots), so they cross unchanged.
    for (std::size_t i = 0; i < s.selectors.size(); ++i)
        s.selectors[i] = 0x20U | static_cast<std::uint32_t>(i) << 6 | static_cast<std::uint32_t>(i + 1) << 19;
    for (std::size_t i = 1; i < s.flags.size(); ++i)
        s.flags[i] = i % 2;
    Pose p;
    p.root.position = {40, 50, 60};
    p.board.resize(1);
    p.board[0].position = {41, 49, 62};
    const auto f = audio_frame(s, p);
    check(audio_state(f) == s, "Native audio values do not round trip independently of padding");
    check(audio_value<std::array<float, 16>>(f, 0) == to_matrix(p.root) &&
              audio_value<std::array<float, 16>>(f, 0x40) == to_matrix(p.board[0]),
          "Native sound must follow the buffered skater and board positions");
    check(audio_value<std::uint8_t>(f, 0x1ec) == 0 && audio_value<std::uint8_t>(f, 0x217) == 0 &&
              audio_value<std::uint32_t>(f, 0xc0) == 0x07ffffff,
          "Sound local-player flag, padding or field masks differ");
    std::array<bool, 0x218> used{};
    const auto mark = [&](std::size_t offset, std::size_t count) {
        check(offset + count <= used.size(), "Native audio field out of bounds");
        for (std::size_t i = offset; i < offset + count; ++i) {
            check(!used[i], "Overlapping native sound fields");
            used[i] = true;
        }
    };
    for (const auto off : audio_float_offsets)
        mark(off, 4);
    for (const auto off : audio_selector_offsets)
        mark(off, 4);
    for (const auto off : {0xc0, 0x124, 0x130, 0x164})
        mark(off, 4);
    mark(0, 0xb0);
    mark(0x1ec, 43);
    for (const auto off : audio_material_offsets)
        check(std::find(audio_selector_offsets.begin(), audio_selector_offsets.end(), off) != audio_selector_offsets.end(),
              "A sound material word is not one of the selectors");
    // A Studio map's surface (slot 116 on) is numbered by each install's own map mods: it reaches the
    // other side as the default surface, whichever side sent or received it, and other selectors as they are.
    const auto material_at = static_cast<std::size_t>(
        std::find(audio_selector_offsets.begin(), audio_selector_offsets.end(), audio_material_offsets[0]) - audio_selector_offsets.begin());
    const auto other_at = static_cast<std::size_t>(
        std::find(audio_selector_offsets.begin(), audio_selector_offsets.end(), std::uint16_t{0xbc}) - audio_selector_offsets.begin());
    auto custom = s;
    custom.selectors[material_at] = 0x20U | 341U << 6 | 342U << 19;
    custom.selectors[other_at] = 0xf0000000U;
    const auto received = audio_frame(custom, p);
    check(audio_value<std::uint32_t>(received, audio_material_offsets[0]) == 0 &&
              audio_value<std::uint32_t>(received, 0xbc) == 0xf0000000U,
          "A map's own surface slot reached the native sound frame");
    auto sent_frame = f;
    audio_put(sent_frame, audio_material_offsets[0], 0x20U | 115U << 6 | 116U << 19);
    check(audio_state(sent_frame).selectors[material_at] == 0, "A map's own surface slot was sent to the other players");
    auto invalid = s;
    invalid.values[0] = std::numeric_limits<float>::infinity();
    bool rejected = false;
    try {
        (void)audio_frame(invalid, p);
    } catch (const std::exception &) {
        rejected = true;
    }
    check(rejected, "Nonfinite values reached the native audio frame");
}
} // namespace
int main(int argc, char **argv) {
    try {
        regression();
        component_regression();
        board_regression();
        creation_regression();
        indicator_slot_regression();
        indicator_asset_argument_regression();
        nametag_context_regression();
        cosmetic_layout_regression();
        skater_models_regression();
        sound_layout_regression();
        sound_binding_regression();
        if (argc == 4 && std::string_view(argv[1]) == "--probe")
            probe(static_cast<DWORD>(std::stoul(argv[2])), std::stoull(argv[3], nullptr, 0));
        else
            check(argc == 1, "Usage: native_tests [--probe PID entity_address]");
        std::cout << "Native animation layout regressions passed.\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
