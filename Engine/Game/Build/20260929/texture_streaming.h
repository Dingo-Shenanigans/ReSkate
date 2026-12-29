#pragma once
#include "Engine/Game/Build/fingerprint.h"
#include <array>
#include <cstdint>

// The game's TextureStreamingManager and its limit of streamed textures
// (Extension/World/texture_handle_limit.cpp).
//
// Every streamed texture holds a 16-bit handle: an index into the manager's table of slots
// (0x58 bytes each), 0xffff for none, and the code masks the index with 0x7fff. The table and
// what goes with it are sized for fb::MaxStreamingTextureCount, 0x5000 (20480), all inside the
// manager itself (one object of 0x24e780 bytes, FUN_143efd770 allocates it and keeps it at
// `manager`):
//   +0x480      a list of pointers, its 0x5000 entries at +0x498
//   +0x28498    the slots
//   +0x1e0498   how many slots are taken from the bottom (one kind of texture), +0x1e049c where
//               those taken from the top begin (the other kind; 0x5000 when none), and a hint
//               for each at +0x1e04a0 and +0x1e04a4
//   +0x1e0500   a float for each slot
//   +0x1f4500   two lists of pointers, 0x5000 entries each: headers at +0x1f4500 and +0x21c518,
//               entries behind each header
//   +0x244530   a sorted list of handles, its 0x5000 entries at +0x244548
// The lists are {begin, end, capacity end}; only the constructor names where their entries
// are. When the slots from the bottom and from the top meet, FUN_143e72660 writes a message
// ("Exceeded max streaming texture handle count") nobody reads and takes the next slot all the
// same: one past the table, which is the counter at +0x1e0498, whose low byte it then waits on
// as a lock for ever (a stall and then a crash in the stall's own report, 2026-10-11).
//
// The limit is raised by giving the manager a longer allocation and moving the slots, the
// floats and the lists' entries behind its end: every instruction that holds one of those
// offsets or sizes is in texture_streaming_sites.inc (a sweep of the build's code, checked two
// ways; nothing outside 0x3e5b350..0x3e77518 and the allocation holds one), and each is the
// same instruction with another number. The lists are pointed at their new entries once the
// constructor has run. The counters, the hints and everything else stay where they are.
//
// The renderer keeps floats of its own for every slot: an object for each view (0x500c0 bytes,
// made at 0x3f3d83a) with a block of 0x5000 floats for each of four layers from +0x40, a
// {pointer, count} for each block from +0x50040, and a pointer at +0x50080. It fills each
// block for the manager's count of slots (FUN_143e6c8e0 hands the view the manager's floats and
// that count), so the blocks have to grow with it: raising the manager alone ran the fill over
// the pointer behind the blocks (a crash at 0x3f31d2c on the first frame, 2026-10-11). Three
// functions go into the blocks: FUN_143f31aa0 (the fill) and FUN_143f319c0 (the merge into the
// manager's floats), both by layer * 0x5000 + 0x10 floats, written as lea [r + r*4], shl 12,
// add 0x10; and FUN_143f56560 (the jobs that write them), by the {pointer, count} of its
// layer, found as (layer + 0x5004) * 16. Nothing else in the code has that arithmetic. The
// blocks become raised_count floats each, the fields behind them move up, and the two
// lea/shl/add become an imul and the same add (renderer_rewrites).
namespace dingosdk::game::build::v20260929::texture_streaming {
inline constexpr std::uintptr_t manager = 0x76e92e0; // TextureStreamingManager*, null until made
inline constexpr Fingerprint constructor{0x3e5b350, {
    0x48,0x89,0x5c,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,
    0x48,0x8d,0xac,0x24,0x20,0xff,0xff,0xff,0x48,0x81,0xec,0xe0,0x01,0x00,0x00,0x48}};
// __report_gsfailure: mov ecx, 2; int 0x29; ret. Every function's stack check jumps to it
// (FUN_14546ba30) when its cookie is not what it left (Extension/World/stack_check_report.cpp).
inline constexpr std::uintptr_t stack_check_failed = 0x546be9c;
inline constexpr std::array<unsigned char, 8> stack_check_failed_bytes{0xb9, 0x02, 0x00, 0x00, 0x00, 0xcd, 0x29, 0xc3};
inline constexpr std::uint32_t stock_count = 0x5000;
// Bit 15 of a handle is only ever the game's "no handle": 0xffff is the one handle with it set
// (the setters store a slot index or 0xffff, and nothing tests the bit on its own; a sweep of the
// whole build, 2026-11-19). The game masks the index with 0x7fff and calls a handle valid when
// (h & 0x7fff) == h; with those instructions rewritten (wide_sites below) the index is the whole
// u16 and 0xffff stays the one invalid handle. So the most is short of 0xffff and a multiple of
// four (the floats are reset sixteen bytes at a time). It is the end of the road: the renderer's
// own texture ids are 16-bit too (texture_handles.h) and run out a little past it.
inline constexpr std::uint32_t raised_count = 0xfffc;
inline constexpr std::uint32_t slot_size = 0x58;
inline constexpr std::uint32_t taken_from_bottom = 0x1e0498, taken_from_top = 0x1e049c;
// How many batches of textures the manager has taken and not finished: FUN_143e72660 counts one in
// (lock inc at 0x3e72a9a) as it registers it; the lock dec at 0x3e6ec63 and the four after it count
// it out.
inline constexpr std::uint32_t batches_in_flight = 0x220;
// Where the next search for a free slot from the bottom starts (the allocators below).
inline constexpr std::uint32_t bottom_hint = 0x1e04a0;
// The lock (a CRITICAL_SECTION) the manager holds while it hands out slots (FUN_143e72660) and takes
// them back (FUN_143e76f40, which clears a slot's texture at +0x10 and lowers the hint). A slot taken
// back below the bottom's count stays a gap the search reuses; the count itself never comes down.
inline constexpr std::uint32_t slots_lock = 0x380;
// A slot: its own spin lock in its first byte, its texture at +0x10, and in its flags at +0xf
// `slot_pending` while its handle is in the manager's set of handles to look at (+0x244530, a sorted
// u16 list: FUN_143e72660 adds a slot it hands out, 0x3e73383; FUN_143e6d890 goes through the set
// under the lock, reading each slot's texture with no check, then empties it, 0x3e6db2d). Taking a slot
// back (FUN_143e76f40) leaves the flag and the set as they are: a slot emptied while still in the set
// crashes that pass unless the slot is handed out again first (Skate.exe+0x3e677a2, 2026-12-02).
inline constexpr std::uint32_t slot_texture = 0x10, slot_flags = 0xf;
inline constexpr std::uint8_t slot_pending = 0x2;

inline constexpr std::uint32_t stock_size = 0x24e780;
inline constexpr std::uint32_t stock_slots = 0x28498, stock_floats = 0x1e0500;
// Behind the stock object, in this order.
inline constexpr std::uint32_t raised_slots = stock_size;
inline constexpr std::uint32_t raised_slot_bytes = raised_count * slot_size;
inline constexpr std::uint32_t raised_slots_end = raised_slots + raised_slot_bytes;
inline constexpr std::uint32_t raised_floats = raised_slots_end;
inline constexpr std::uint32_t raised_float_bytes = raised_count * 4;
struct List {
    std::uint32_t header, stock_entries, raised_entries, entry_size;
};
inline constexpr std::uint32_t lists_begin = raised_floats + raised_float_bytes;
inline constexpr List lists[]{
    {0x480, 0x498, lists_begin, 8},
    {0x1f4500, 0x1f4518, lists_begin + raised_count * 8, 8},
    {0x21c518, 0x21c530, lists_begin + raised_count * 16, 8},
    {0x244530, 0x244548, lists_begin + raised_count * 24, 2},
};
inline constexpr std::uint32_t raised_size = (lists_begin + raised_count * 26 + 0x7f) & ~0x7fu;
static_assert(raised_slots % 8 == 0 && raised_floats % 4 == 0 && lists_begin % 8 == 0 && raised_float_bytes % 16 == 0);

// The renderer's object: four blocks of floats from +0x40, then its fields.
inline constexpr std::uint32_t renderer_blocks = 0x40;
inline constexpr std::uint32_t renderer_stock_fields = renderer_blocks + 4 * stock_count * 4;   // 0x50040
inline constexpr std::uint32_t renderer_raised_fields = renderer_blocks + 4 * raised_count * 4; // 0x100000
static_assert(renderer_stock_fields == 0x50040 && renderer_raised_fields % 16 == 0);
// layer * count + 0x10, in floats: twelve bytes either way.
struct Rewrite {
    std::uint32_t rva;
    std::uint8_t stock[12], raised[12];
};
inline constexpr Rewrite renderer_rewrites[]{
    // lea r8, [r10 + r10*4]; shl r8, 12; add r8, 0x10  ->  imul r8, r10, raised_count; add r8, 0x10; nop
    {0x3f31a21, {0x4f, 0x8d, 0x04, 0x92, 0x49, 0xc1, 0xe0, 0x0c, 0x49, 0x83, 0xc0, 0x10},
     {0x4d, 0x69, 0xc2, raised_count & 0xff, raised_count >> 8, 0, 0, 0x49, 0x83, 0xc0, 0x10, 0x90}},
    // lea rdx, [rax + rax*4]; shl rdx, 12; add rdx, 0x10  ->  imul rdx, rax, raised_count; add rdx, 0x10; nop
    {0x3f31cfa, {0x48, 0x8d, 0x14, 0x80, 0x48, 0xc1, 0xe2, 0x0c, 0x48, 0x83, 0xc2, 0x10},
     {0x48, 0x69, 0xd0, raised_count & 0xff, raised_count >> 8, 0, 0, 0x48, 0x83, 0xc2, 0x10, 0x90}},
};

// Three functions of the manager keep stock_count entries on their own stack, checked or not:
// - FUN_143e585a0 and FUN_143e58770 (manager, list*): each goes through one of the two lists of
//   pointers, keeps the entries still to be done in a stack array and writes them back. Past
//   the array they write to null (0xdeadc0de).
// - FUN_143e58950 (begin, end, scratch): a radix sort of the entries of the list at +0x480
//   (eight bytes each, a float and a handle), called only by FUN_143e753c0 with a stack array as
//   its scratch room, unchecked.
inline constexpr Fingerprint filter_loading{0x3e585a0, {
    0x48,0x89,0x5c,0x24,0x18,0x48,0x89,0x6c,0x24,0x20,0x56,0x57,0x41,0x56,0xb8,0x40,
    0x80,0x02,0x00,0xe8,0xa8,0x34,0x61,0x01,0x48,0x2b,0xe0,0x48,0x8b,0x05,0xfe,0xbd}};
inline constexpr Fingerprint filter_waiting{0x3e58770, {
    0x40,0x57,0xb8,0x50,0x80,0x02,0x00,0xe8,0xe4,0x32,0x61,0x01,0x48,0x2b,0xe0,0x48,
    0x8b,0x05,0x3a,0xbc,0x36,0x03,0x48,0x33,0xc4,0x48,0x89,0x84,0x24,0x38,0x80,0x02}};
inline constexpr Fingerprint sort_wanted{0x3e58950, {
    0x4c,0x8b,0xdc,0x53,0x56,0x41,0x54,0x48,0x81,0xec,0x40,0x08,0x00,0x00,0x48,0x8b,
    0xc2,0x49,0x8b,0xf0,0x48,0x2b,0xc1,0x48,0x8b,0xda,0x48,0x83,0xe0,0xf8,0x4c,0x8b}};
// FUN_143f319c0 (param_1, param_2, param_3): per-frame min-reduction of the four per-worker
// priority blocks into the manager's priority floats. Stock emits a scalar loop with a stack spill
// per float across 4 * raised_count floats; hooked with an SSE2 single-pass min-reduction.
inline constexpr Fingerprint priority_merge{0x3f319c0, {
    0x48,0x89,0x6c,0x24,0x18,0x48,0x89,0x74,0x24,0x20,0x57,0x41,0x56,0x41,0x57,0x45,
    0x8b,0xb8,0x20,0x00,0x04,0x00,0x48,0x8b,0xfa,0x41,0x8b,0xb0,0x1c,0x00,0x04,0x00}};
// FUN_143f31aa0 inner fill loop (0x3f31d06..0x3f31d1f, 26 bytes including its 10-byte alignment NOP):
// fills `edi` (>0) floats at `[rsi + rdx*4]` with `xmm1` (1e10f), one scalar vmovss at a time.
// Replaced in place with: cld; mov ecx, edi; lea rdi, [rsi + rdx*4]; vmovd eax, xmm1; rep stosd; nop*13.
// Immediately after (0x3f31d20), `mov edi, [rsi]` reloads rdi/edi and `mov rax, [rsi + ...]` reloads rax;
// ecx is dead after the loop. Only 0x3f31d1e jumps into this span.
inline constexpr std::uint32_t priority_fill_rva = 0x3f31d06;
inline constexpr std::array<std::uint8_t, 26> priority_fill_stock{
    0x66,0x66,0x0f,0x1f,0x84,0x00,0x00,0x00,0x00,0x00,
    0x8b,0xc1,0xff,0xc1,0x48,0x03,0xc2,0xc5,0xfa,0x11,0x0c,0x86,0x3b,0xcf,0x72,0xf0};
inline constexpr std::array<std::uint8_t, 26> priority_fill_fast{
    0xfc,                         // cld
    0x89,0xf9,                    // mov ecx, edi
    0x48,0x8d,0x3c,0x96,          // lea rdi, [rsi + rdx*4]
    0xc5,0xf9,0x7e,0xc8,          // vmovd eax, xmm1
    0xf3,0xab,                    // rep stosd
    0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90};

// What the 32-bit value of a site is, and so what it becomes.
enum class Value : std::uint8_t {
    slot,        // an offset into the first slot: moved with the slots
    slot_bytes,  // the size of all the slots
    slot_end,    // the end of the slots (the destructor walks them backwards from it)
    count,       // the count of slots
    floats,      // the floats' offset
    float_bytes, // the size of all the floats
    alloc,       // the manager's size, where it is allocated and where it is freed
    r_alloc,     // the renderer's object: its size
    r_fill,      // the floats of its four blocks together
    r_block,     // where its second, third and fourth block begin
    r_field,     // a field behind its blocks
    r_spans,     // those fields' offset in sixteens (the {pointer, count} of a layer)
};
struct Site {
    std::uint32_t rva;
    std::uint8_t size, at;
    Value value;
    std::uint8_t bytes[15];
};
inline constexpr Site sites[]{
#include "texture_streaming_sites.inc"
};
// 16-bit slot indices (wide handles). Every instruction that treats bit 15 of a handle as part of
// "no handle" changes in place, same length:
// - the index masks in the manager, and 0x7fff -> and 0xffff;
// - the validity checks, (h & 0x7fff) == h -> h != 0xffff: the mask constant becomes 0xffff, the
//   compare is made against the mask (or the and becomes that compare), and jne becomes je. The
//   compiler keeps the mask in a register through a loop and loads it again after calls; each of
//   those loads is a row too.
// The checks are in the passes that work out which mip each texture of a mesh wants and in the
// renderer's fill: with one missed, a texture with a handle past 0x7fff is skipped there and never
// streams in sharp. Found by a sweep of the whole build for 0x7fff (the masks, the checks with the
// mask in the instruction or in a register loaded above it) and for any test of bit 15 after a
// handle is read (none); 2026-11-19.
struct Wide {
    std::uint32_t rva;
    std::uint8_t size;
    std::uint8_t stock[8], wide[8];
};
inline constexpr Wide wide_sites[]{
#include "texture_streaming_wide.inc"
};

// When the slots from the bottom and the top meet, FUN_143e72660 writes its message and takes a
// slot past the table (above). Instead its per-texture loop goes on to the next texture
// (`next_texture`, where the game itself goes for a texture it is done with, from 0x3e72f64): the
// texture keeps "no handle", as every texture has before it is given one. The check is the one at
// `full_check`, for both ends (r14 = &taken_from_bottom, rbx = &taken_from_top, r8b = which end the
// texture wants: 1 the bottom, streamed; 0 the top, on demand), and a stub makes it with a number of
// slots held back: the table counts as full that many slots early. A slot freed below the count is
// looked for first (from `bottom_hint` up to the count, 0x3e72bf0), so the check is only reached when
// none is free and the count would grow.
//   mov eax, [rbx] / cmp [r14], eax / jb slot_taken  ->  jmp stub
// Only the jae at 0x3e72be9 jumps to these bytes, and to their start.
//
// What a texture left without a slot does, seen in game (2026-12-02): it never gets a GPU texture (the
// slot is what holds one), so it can neither load nor be drawn.
// - The table full during the first map load (the splash screen's level at boot): the load never
//   finishes. Not because of the texture batches: a skipped texture is never counted into its batch
//   (the counts at +0x20/+0x24 of the batch are only made for textures given a slot), every batch
//   completes and `batches_in_flight` is 0. What waits is a texture request list beside the manager
//   (FUN_1443101a0, from 0x4310000): it asks the manager for each texture's mips (FUN_143e6e810) and
//   how they are coming (FUN_143e6c630), and a texture with no handle answers "not the manager's
//   yet" (4, 3) for good, so the UI's bundle load never ends and the loading screen never lets the
//   client past Starting level load. Answering those as finished lets the load end, and the game
//   then crashes on the first such texture it draws (Skate.exe+0x3f09966, reading +0x29 of a null).
// - The table full during a later map load: the load finishes and the game crashes in the graphics
//   driver (a null read) as the level is first drawn, 0.4 s after it went active.
// So a load that loses a texture is given up before its level is drawn, and the client goes back to
// the menu (Extension/World/texture_handle_limit.cpp). The world the client leaves keeps that map,
// and with it its slots, until a new world starts; Starting server starts it only once the loading
// screen it chose has loaded, which needs slots too. The slots held back are what it gets.
inline constexpr std::uint32_t full_check = 0x3e72c31;
inline constexpr std::array<std::uint8_t, 11> full_check_bytes{0x8b, 0x03, 0x41, 0x39, 0x06, 0x0f, 0x82, 0xc3, 0x00, 0x00, 0x00};
inline constexpr std::uint32_t slot_taken = 0x3e72cff; // test r8b, r8b / je (which end)
inline constexpr std::array<std::uint8_t, 5> slot_taken_bytes{0x45, 0x84, 0xc0, 0x74, 0x0c};
inline constexpr std::uint32_t next_texture = 0x3e73507; // mov esi, [rsp + 0x48] (the loop's index)
inline constexpr std::array<std::uint8_t, 4> next_texture_bytes{0x8b, 0x74, 0x24, 0x48};

// The texture request list that waits for good on a texture with no handle (above): it asks the
// manager for a texture's mips (`request`, FUN_143e6e810) and how they are coming (`status`,
// FUN_143e6c630), keeping the texture until the answer is final. A texture with no handle answers
// `request` 4 and `status` 3, "not the manager's yet", which one still on its way to a slot gives too,
// so the list keeps it and asks again. While a given-up load is left, a stub at each answer gives the
// one the game gives for a texture with nothing more to stream instead: `request` 0 (asked), then
// `status` 2 (nothing more will come), so the list lets the texture go and what waited on the list can
// end; the client is leaving, so nothing draws those textures. At any other time the answers are the
// game's own.
//   request_no_handle: mov eax, 4  ->  jmp stub   (FUN_143e6e810)
//   status_no_handle:  mov eax, 3  ->  jmp stub   (FUN_143e6c630)
// Each function up to and including that instruction, and the instruction after it, which the stub
// goes back to. Nothing else jumps into either, and nothing else calls them but the list
// (0x4310288, 0x431f288; 0x4310458).
inline constexpr std::uint32_t request = 0x3e6e810, request_no_handle = 0x3e6e83f, request_back = 0x3e6e844;
inline constexpr std::array<std::uint8_t, 0x34> request_prefix{
    0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xec,0x20,0x48,
    0x8b,0x02,0x48,0x8b,0xd9,0x48,0x8b,0xca,0x41,0x0f,0xb6,0xf0,0x48,0x8b,0xfa,0xff,
    0x90,0xd0,0x00,0x00,0x00,0xb9,0xff,0xff,0x00,0x00,0x66,0x3b,0xc1,0x75,0x15,0xb8,
    0x04,0x00,0x00,0x00};
inline constexpr std::uint32_t status = 0x3e6c630, status_no_handle = 0x3e6c65f, status_back = 0x3e6c664;
inline constexpr std::array<std::uint8_t, 0x34> status_prefix{
    0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xec,0x20,0x48,
    0x8b,0x02,0x48,0x8b,0xf1,0x48,0x8b,0xca,0x41,0x0f,0xb6,0xd8,0x48,0x8b,0xfa,0xff,
    0x90,0xd0,0x00,0x00,0x00,0xb9,0xff,0xff,0x00,0x00,0x66,0x3b,0xc1,0x75,0x15,0xb8,
    0x03,0x00,0x00,0x00};
inline constexpr std::array<std::uint8_t, 5> no_handle_back_bytes{0x48, 0x8b, 0x5c, 0x24, 0x30}; // mov rbx, [rsp + 0x30]
inline constexpr std::uint8_t request_asked = 0, status_nothing_more = 2;

// FUN_143e68ca0 makes a texture at run time (through the renderer's slot 0xe0) and gives it a slot
// from the bottom without looking at the top at all: when the two meet it hands out a slot an
// on-demand texture holds. A stub checks first; when there is no room it goes to the function's
// end (unlock, return the texture), and the texture keeps "no handle".
//   lea eax, [r8 + 1] / mov edx, r8d   ->  jmp stub, nop, nop
//   stub: cmp r8d, [rsi + taken_from_top] / jae runtime_leave / lea eax, [r8 + 1] / mov edx, r8d /
//         jmp runtime_resume
// r8d is the count taken from the bottom and rsi the manager there. Only the je at 0x3e68f33 jumps
// to the covered bytes, and to their start.
inline constexpr std::uint32_t runtime_take = 0x3e68f57;
inline constexpr std::array<std::uint8_t, 7> runtime_take_bytes{0x41, 0x8d, 0x40, 0x01, 0x41, 0x8b, 0xd0};
inline constexpr std::uint32_t runtime_resume = 0x3e68f5e; // mov [rsi + taken_from_bottom], eax
inline constexpr std::array<std::uint8_t, 6> runtime_resume_bytes{0x89, 0x86, 0x98, 0x04, 0x1e, 0x00};
inline constexpr std::uint32_t runtime_leave = 0x3e6907f;  // test rbx, rbx (the unlock), then return r14
inline constexpr std::array<std::uint8_t, 3> runtime_leave_bytes{0x48, 0x85, 0xdb};

constexpr std::uint32_t raised(Value value, std::uint32_t stock) {
    switch (value) {
    case Value::slot: return stock - stock_slots + raised_slots;
    case Value::slot_bytes: return raised_slot_bytes;
    case Value::slot_end: return raised_slots_end;
    case Value::count: return raised_count;
    case Value::floats: return stock - stock_floats + raised_floats;
    case Value::float_bytes: return raised_float_bytes;
    case Value::alloc: return raised_size;
    case Value::r_alloc: return stock - renderer_stock_fields + renderer_raised_fields;
    case Value::r_fill: return raised_count * 4;
    case Value::r_block: return renderer_blocks + (stock - renderer_blocks) / (stock_count * 4) * (raised_count * 4);
    case Value::r_field: return stock - renderer_stock_fields + renderer_raised_fields;
    case Value::r_spans: return renderer_raised_fields / 16;
    }
    return stock;
}
}
