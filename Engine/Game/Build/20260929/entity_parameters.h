#pragma once
#include <array>
#include <cstdint>

// A world object's own shader parameters: values its mesh draws with that no other copy of the
// same blueprint shares (Extension/World/entity_parameters.h). Read from the game on 2026-12-17:
// the game's conveyor track mesh component (0x2c57f60 when it is made, 0x2c59300 each frame)
// keeps a ParamDb state of one key, attaches it to its mesh's render entity once, and writes the
// state again in place when the value changes. The same calls, for any world object's mesh.
namespace dingosdk::game::build::v20260929::entity_parameters {
// MeshComponent: an entity's mesh, a component kept inside the entity (constructed at
// 0x2f30780). +0x40 its render entity's handle (a 32-bit id, a byte at +0x44), set when its render
// entity is made (0x2f31c40); +0x50 a byte set once it is constructed.
inline constexpr std::uintptr_t mesh_component_vtable = 0x63efd38;
// Where the game's vtables lie in its image (read only: what an object found holds, for the log).
inline constexpr std::uintptr_t vtables_from = 0x6000000, vtables_to = 0x7000000;
inline constexpr std::size_t mesh_component_render_entity = 0x40;
inline constexpr std::size_t mesh_component_constructed = 0x50;
// +0x08 its data, whose +0x70 (bit 2 a flag) is the mesh its render entity is made from (read where
// the render entity is made): the blueprint's mesh (skater_entities.h object_data_mesh_offset) for an
// object's own mesh, which tells it from another's.
inline constexpr std::size_t mesh_component_data = 0x08;
inline constexpr std::size_t mesh_data_mesh = 0x70;
inline constexpr std::uintptr_t mesh_data_mesh_flag = 4;
// +0x18 its owner's: the pointer its render entity's place is read through (made at 0x2f31c40).
inline constexpr std::size_t mesh_component_owner = 0x18;
// A StaticModelEntity (what a world object made from a blueprint is, its vtable first; constructed at 0x2fcdee0) has
// no mesh component: it makes its render entity itself, from the blueprint's mesh, and keeps the handle in itself, the
// same handle as a mesh component's (+0x164, set by the same call as a mesh component's +0x40). Read from the game on
// 2026-12-17: the vtable a world object's entity begins with, the one the mesh component search found none in.
inline constexpr std::uintptr_t static_model_vtable = 0x6403720;
inline constexpr std::size_t static_model_render_entity = 0x164;

// A parameter block is built in a bump arena: the arena is {take, context, next, end, grow}
// (the game's own take, below, gives nothing: a block must fit in the space it is given).
// begin(builder out, arena, slots): the builder (32 bytes: the arena, its key table, the keys' sum,
// how many and room for how many) with a table of that many slots, at least 8, a power of two (the
// table is hashed by a mask of it); it doubles when full.
inline constexpr std::uintptr_t block_begin = 0x3cb3010;
inline constexpr std::array<unsigned char, 16> block_begin_prefix{
    0x40,0x53,0x48,0x83,0xec,0x20,0x48,0x8b,0xd9,0x48,0x89,0x11,0x33,0xc9,0xba,0x08};
// insert(builder, key hash, value): the value is 16 bytes, 16-aligned, taken from the arena
// first (a number in all four lanes, a colour in the first three).
inline constexpr std::uintptr_t block_insert = 0x408c60;
inline constexpr std::array<unsigned char, 16> block_insert_prefix{
    0x40,0x53,0x55,0x56,0x57,0x48,0x83,0xec,0x28,0x0f,0xb7,0x71,0x1a,0x49,0x8b,0xe8};
// finish(builder, block out, arena): the block, made in the arena, for the calls below to copy.
inline constexpr std::uintptr_t block_finish = 0x3cbf7e0;
inline constexpr std::array<unsigned char, 16> block_finish_prefix{
    0x40,0x53,0x57,0x41,0x56,0x48,0x83,0xec,0x20,0x48,0x8b,0xd9,0x4d,0x8b,0xf0,0x48};
// The arena's take, as the game passes it: always nothing.
inline constexpr std::uintptr_t arena_take = 0x1fe380;
inline constexpr std::array<unsigned char, 3> arena_take_prefix{0x33,0xc0,0xc3};
// The arena context's flags word, and the arena's grow, as the game gives them.
inline constexpr std::uint32_t arena_flags = 0x100080;
inline constexpr std::uintptr_t arena_grow = 0x80;

// The ParamDb service (a pointer in the image).
inline constexpr std::uintptr_t param_service = 0x76e0060;
// create(service, handle out, block, 0, 0, false, false) -> the handle out: a new state.
inline constexpr std::uintptr_t state_create = 0x3df6530;
inline constexpr std::array<unsigned char, 16> state_create_prefix{
    0x40,0x53,0x48,0x83,0xec,0x50,0x0f,0xb6,0x84,0x24,0x90,0x00,0x00,0x00,0x48,0x8b};
// assign(handle, from): the handle takes a reference to from's state.
inline constexpr std::uintptr_t handle_assign = 0x3df3eb0;
inline constexpr std::array<unsigned char, 16> handle_assign_prefix{
    0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83,0xec,0x20,0x48,0x8b,0xfa,0x48,0x8b,0xd9};
// release(handle): lets its reference go.
inline constexpr std::uintptr_t handle_release = 0x3df3c60;
inline constexpr std::array<unsigned char, 16> handle_release_prefix{
    0x8b,0x11,0x45,0x33,0xc0,0x44,0x38,0x41,0x04,0x41,0x0f,0x94,0xc0,0x33,0xc0,0x85};
// The service's lookup, vtable slot 0x60: (service, handle id) -> the state, which
// write(state, block) gives the block's values (the same keys as it was made with).
inline constexpr std::size_t service_state_slot = 0x60;
inline constexpr std::uintptr_t state_write = 0x3dfb090;
inline constexpr std::array<unsigned char, 16> state_write_prefix{
    0x48,0x89,0x54,0x24,0x10,0x53,0x57,0x48,0x83,0xec,0x28,0x48,0x8b,0x01,0x48,0x8b};
// attach(render entity handle, state handle, priority, layer, 0, 0): the state's values over the
// render entity's materials, until the render entity goes or it is removed. Each call adds another: once a state.
// The game gives priority 0 and layer 3. A static model's render entity reads its states only when
// they change (one attached, or removed, below): a value written later is not drawn.
inline constexpr std::uintptr_t render_entity_attach = 0x4c764e0;
inline constexpr std::uint32_t attach_priority = 0;
inline constexpr std::uint8_t attach_layer = 3;
inline constexpr std::array<unsigned char, 16> render_entity_attach_prefix{
    0x48,0x83,0xec,0x48,0x8b,0x44,0x24,0x78,0x4c,0x8b,0xd9,0x48,0x8b,0x0d,0x06,0x14};

// remove(render service, render entity's id, state handle, only if held): takes a state off a render entity (slot 0x98
// of the render service's vtable, beside the add attach calls at 0x90). Read from the game on 2026-12-18: an add or a
// remove marks the render entity's states changed, and it builds its draw data again from the states it then holds. The
// id is an index, not checked: only that of a render entity that is there now.
inline constexpr std::uintptr_t render_service = 0x71b78f8;
inline constexpr std::uintptr_t render_entity_remove = 0x4eee9d0;
inline constexpr std::array<unsigned char, 16> render_entity_remove_prefix{
    0x40,0x53,0x55,0x56,0x57,0x48,0x83,0xec,0x58,0x48,0x8d,0x79,0x10,0x41,0x0f,0xb6};
} // namespace dingosdk::game::build::v20260929::entity_parameters
