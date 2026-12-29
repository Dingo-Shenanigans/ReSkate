#include "texture_handle_limit.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Hooks/patches.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/supported_build.h"
#include "Engine/Game/Build/20260929/engine.h"
#include "Engine/Game/Build/20260929/level_loading.h"
#include "Engine/Game/Build/20260929/texture_streaming.h"
#include "Engine/Game/World/client_state.h"
#include "Extension/UI/Overlay/overlay.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <span>
#include <string>

namespace dingosdk::texture_handle_limit {
namespace {
namespace ts = addr::texture_streaming;
namespace ll = addr::level_loading;
using Constructor = void* (*)(void* manager, void* arena);
Constructor original{};
std::uintptr_t image{};
std::atomic<bool> installed{}, raised{}, soft_full{};
std::atomic<unsigned> lists_moved{};
constexpr std::size_t stub_page_bytes = 0x1000;
#if defined(DINGOSDK_DEV_TOOLS)
std::atomic<bool> high_test{};
// Where the test switch starts the slots from the bottom: past bit 15, so every streamed texture
// gets a handle the game's stock checks would have called invalid.
constexpr std::uint32_t high_test_start = 0x8000;
// The slot it starts from this run: the file may name another (high_test_slot).
std::atomic<std::uint32_t> high_start{high_test_start};
#endif

std::uint32_t stock_value(const ts::Site& site) noexcept {
    std::uint32_t value{};
    std::memcpy(&value, site.bytes + site.at, 4);
    return value;
}
// Each list's entries go behind the manager's stock end, with what the constructor put in them.
// A list that is not where the constructor leaves it is left alone.
bool move_lists(std::uintptr_t manager) noexcept {
    __try {
        unsigned moved{};
        for (const auto& list : ts::lists) {
            auto* header = reinterpret_cast<std::uintptr_t*>(manager + list.header);
            const auto stock = manager + list.stock_entries;
            if (header[0] != stock || header[1] < stock || header[2] != stock + std::uintptr_t{ts::stock_count} * list.entry_size) continue;
            const auto used = header[1] - header[0];
            const auto entries = manager + list.raised_entries;
            std::memcpy(reinterpret_cast<void*>(entries), reinterpret_cast<const void*>(stock), used);
            header[0] = entries;
            header[1] = entries + used;
            header[2] = entries + std::uintptr_t{ts::raised_count} * list.entry_size;
            ++moved;
        }
        lists_moved.store(moved);
        return moved == std::size(ts::lists);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
__declspec(noinline) void say_made(bool moved) noexcept {
    try {
        if (moved)
            logging::log(logging::Level::info, logging::Channel::runtime,
                "Texture streaming: the game can hold {} streamed textures at once (its own limit is {}).", ts::raised_count, ts::stock_count);
        else
            logging::log(logging::Level::error, logging::Channel::runtime,
                "Texture streaming: the limit was raised but {} of the manager's {} lists were not where expected; they keep {} entries.",
                std::size(ts::lists) - lists_moved.load(), std::size(ts::lists), ts::stock_count);
    } catch (...) {}
}
#if defined(DINGOSDK_DEV_TOOLS)
// texture_limit_high_test.txt (development builds): nothing has a slot yet, so the bottom's count
// and its search start can begin at 0x8000. Every streamed texture then gets a handle past bit 15 (the top's already
// do), which shows at once whether a check of the game's still reads bit 15 as "no handle": that
// texture would stay blurry. The slots below stay empty for the session.
bool start_high(std::uintptr_t manager) noexcept {
    __try {
        auto* bottom = reinterpret_cast<std::uint32_t*>(manager + ts::taken_from_bottom);
        auto* hint = reinterpret_cast<std::uint32_t*>(manager + ts::bottom_hint);
        if (*bottom != 0 || *hint != 0) return false;
        *bottom = high_start.load();
        *hint = high_start.load();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
__declspec(noinline) void say_high(bool started) noexcept {
    try {
        if (started)
            logging::log(logging::Level::warning, logging::Channel::runtime,
                "Texture streaming: texture_limit_high_test.txt is there; streamed textures take slots from {} up (a test of "
                "16-bit handles: the {} below stay empty).", high_start.load(), high_start.load());
        else
            logging::log(logging::Level::warning, logging::Channel::runtime,
                "Texture streaming: texture_limit_high_test.txt is there, but the manager had handed out slots already; no test.");
    } catch (...) {}
}
#endif
void* made(void* manager, void* arena) {
    auto* result = original(manager, arena);
    if (raised.load() && result) {
        const auto at = reinterpret_cast<std::uintptr_t>(result);
        say_made(move_lists(at));
#if defined(DINGOSDK_DEV_TOOLS)
        if (high_test.load()) say_high(start_high(at));
#endif
    }
    return result;
}

// Three of the manager's functions keep 20480 entries on their own stack, which more slots can
// outgrow (texture_streaming.h). Each is hooked and left exactly as it is up to that many.
using Filter = void (*)(void* manager, std::uintptr_t* list);
using Sort = void (*)(std::uint32_t* begin, std::uint32_t* end, std::uint32_t* scratch);
using PriorityMerge = void (*)(std::uintptr_t param_1, std::uint32_t* param_2, std::uintptr_t param_3);
Filter original_filters[2]{};
Sort original_sort{};
PriorityMerge original_priority_merge{};

void priority_merge_simd(std::uintptr_t param_1, std::uint32_t* param_2, std::uintptr_t param_3) {
    if (!param_1 || !param_2 || !param_3) return original_priority_merge(param_1, param_2, param_3);
    const std::uint32_t chunk = *reinterpret_cast<const std::uint32_t*>(param_3 + 0x40020);
    const std::uint32_t layers = *reinterpret_cast<const std::uint32_t*>(param_3 + 0x4001c);
    const std::uint32_t count = *param_2;
    const std::size_t stride = raised.load(std::memory_order_relaxed) ? ts::raised_count : ts::stock_count;
    if (!chunk || chunk > 0x10000u || layers > 4u || count > stride)
        return original_priority_merge(param_1, param_2, param_3);
    auto* const cursor = reinterpret_cast<volatile LONG*>(param_2 + 1);
    auto* const done = reinterpret_cast<volatile LONG*>(param_2 + 2);
    const float* const base_src = reinterpret_cast<const float*>(param_2 + 0x10);
    std::uint32_t start = static_cast<std::uint32_t>(InterlockedExchangeAdd(cursor, static_cast<LONG>(chunk)));
    while (start < count) {
        const std::uint32_t end = (count - start < chunk) ? count : start + chunk;
        if (layers != 0 && start < end) {
            if (float* const dst = *reinterpret_cast<float* const*>(param_1 + 0x2a8))
                priority_merge_chunk(dst, base_src, stride, layers, start, end);
        }
        InterlockedExchangeAdd(done, static_cast<LONG>(end - start));
        start = static_cast<std::uint32_t>(InterlockedExchangeAdd(cursor, static_cast<LONG>(chunk)));
    }
}

// A longer list goes through the game's function a stretch at a time, each stretch presented as
// a list of its own ({begin, end, capacity end}), and what each keeps is closed up behind the
// last. The function only reads the list, empties entries in place and writes the kept ones back
// from `begin`, so a stretch is all it needs to see.
void filter_in_stretches(Filter filter, void* manager, std::uintptr_t* list) noexcept {
    constexpr std::uintptr_t stretch = std::uintptr_t{ts::stock_count} * 8;
    const auto begin = list[0], end = list[1];
    auto kept_end = begin;
    for (auto at = begin; at < end;) {
        const auto stop = std::min(end, at + stretch);
        std::uintptr_t part[3]{at, stop, stop};
        filter(manager, part);
        const auto kept = part[1] - part[0];
        if (kept && part[0] != kept_end) std::memmove(reinterpret_cast<void*>(kept_end), reinterpret_cast<const void*>(part[0]), kept);
        kept_end += kept;
        at = stop;
    }
    list[1] = kept_end;
}
template <std::size_t Index> void filtered(void* manager, std::uintptr_t* list) {
    const auto filter = original_filters[Index];
    if (!list || list[1] < list[0] || (list[1] - list[0]) / 8 <= ts::stock_count) return filter(manager, list);
    filter_in_stretches(filter, manager, list);
}
// The sort wants scratch room for as many entries as it sorts; its one caller gives it a
// stack array of 20480. More than that get room of their own for the call.
void sorted(std::uint32_t* begin, std::uint32_t* end, std::uint32_t* scratch) {
    const auto bytes = reinterpret_cast<std::uintptr_t>(end) - reinterpret_cast<std::uintptr_t>(begin);
    if (end < begin || bytes / 8 <= ts::stock_count) return original_sort(begin, end, scratch);
    auto* room = static_cast<std::uint32_t*>(HeapAlloc(GetProcessHeap(), 0, bytes));
    if (!room) return; // (unsorted this once: the order only says which textures are dealt with first)
    original_sort(begin, end, room);
    HeapFree(GetProcessHeap(), 0, room);
}
bool hook(std::uintptr_t base, const game::build::Fingerprint& print, void* replacement, void** kept) noexcept {
    std::array<unsigned char, 32> head{};
    const auto target = reinterpret_cast<void*>(base + print.rva);
    if (!memory::peek(base + print.rva, head) || head != print.bytes || hook_prepare(target, replacement, kept) != HookOk ||
        hook_enable(target) != HookOk) {
        *kept = nullptr;
        return false;
    }
    return true;
}

// A file of this name beside the game.
std::wstring game_file(const wchar_t* name) {
    wchar_t path[MAX_PATH]{};
    const auto size = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!size || size >= MAX_PATH) return {};
    std::wstring file(path, size);
    const auto slash = file.find_last_of(L"/\\");
    if (slash == std::wstring::npos) return {};
    file.resize(slash + 1);
    return file + name;
}
bool beside_game(const wchar_t* name) noexcept {
    try {
        const auto file = game_file(name);
        return !file.empty() && GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES;
    } catch (...) { return false; }
}
#if defined(DINGOSDK_DEV_TOOLS)
// texture_limit_high_test.txt may hold the slot to start from (decimal, or hex with 0x): 49152, say,
// runs the bottom into the top's slots, to see what a full table does. Empty or not a slot: 0x8000.
std::uint32_t high_test_slot() noexcept {
    try {
        const auto file = game_file(L"texture_limit_high_test.txt");
        const auto handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return high_test_start;
        char text[32]{};
        DWORD read{};
        const bool ok = ReadFile(handle, text, sizeof(text) - 1, &read, nullptr);
        CloseHandle(handle);
        if (!ok || !read) return high_test_start;
        char* end{};
        const auto value = std::strtoul(text, &end, 0);
        return end != text && value > 0 && value < ts::raised_count - 1 ? static_cast<std::uint32_t>(value) : high_test_start;
    } catch (...) { return high_test_start; }
}
#endif
// "texture_limit_stock.txt" beside the game: the limit is left as the game has it (to compare).
bool stock_asked() noexcept { return beside_game(L"texture_limit_stock.txt"); }

// The wide handle rows (texture_streaming.h): each written over its stock bytes, all or none. They
// go in before the count is raised and change nothing below 0x8000, where bit 15 is only ever set
// in 0xffff: the masks keep the same index and the checks give the same answer.
bool wide_sites_match(std::uintptr_t base) noexcept {
    for (const auto& site : ts::wide_sites) {
        std::array<std::uint8_t, 8> now{};
        if (site.size > now.size() || !memory::peek_bytes(base + site.rva, now.data(), site.size) ||
            std::memcmp(now.data(), site.stock, site.size) != 0)
            return false;
    }
    return true;
}
bool write_wide_sites(std::uintptr_t base) noexcept {
    std::size_t written{};
    for (const auto& site : ts::wide_sites) {
        if (patch_code("texture streaming: 16-bit handle", base + site.rva, std::span(site.stock, site.size),
                std::span(site.wide, site.size)) != HookOk)
            break;
        ++written;
    }
    if (written == std::size(ts::wide_sites)) return true;
    // A refused or failed write: the ones before it go back, and the one that failed too (a failed
    // write may have written some of it).
    for (std::size_t i = 0; i <= written && i < std::size(ts::wide_sites); ++i) {
        const auto& site = ts::wide_sites[i];
        (void)patch_code_restore(base + site.rva, std::span(site.stock, site.size));
    }
    return false;
}

bool rel32(std::uintptr_t next_instruction, std::uintptr_t target, std::int32_t& displacement) noexcept {
    const auto delta = static_cast<std::int64_t>(target) - static_cast<std::int64_t>(next_instruction);
    if (delta < std::numeric_limits<std::int32_t>::min() || delta > std::numeric_limits<std::int32_t>::max()) return false;
    displacement = static_cast<std::int32_t>(delta);
    return true;
}

// The stubs share a page near the image, made executable before any jump goes in; their data is on
// the page behind it, which stays writable: the textures the batch loop left without a slot (streamed
// and on-demand ones apart), those the run-time allocator refused, the final answers given to the
// request list, the slots held back, and whether a given-up load is being left.
constexpr std::size_t runtime_stub_at = 0, full_stub_at = 0x40, request_stub_at = 0x80, status_stub_at = 0xc0;
constexpr std::size_t skipped_streamed_at = stub_page_bytes, skipped_on_demand_at = stub_page_bytes + 4,
                      refused_at = stub_page_bytes + 8, held_back_at = stub_page_bytes + 12, finished_at = stub_page_bytes + 16,
                      leaving_at = stub_page_bytes + 20;
// Slots the table counts as full without, for the one load that needs them to free the rest: the menu
// a given-up load goes back to (texture_streaming.h, full_check). Its loading screen needs a few, and
// the world that kept the given-up map only lets that map go once the screen is up.
constexpr std::uint32_t kept_back = 2048;
std::uint8_t* stubs{};
void hold_back(std::uint32_t slots) noexcept {
    if (stubs) *reinterpret_cast<volatile std::uint32_t*>(stubs + held_back_at) = slots;
}
// While a given-up load is left, the texture request list's answers about a texture with no handle
// are final ones (texture_streaming.h, request_no_handle).
bool answers_written{};
void leaving(bool on) noexcept {
    if (stubs) *reinterpret_cast<volatile std::uint8_t*>(stubs + leaving_at) = on ? 1 : 0;
}
std::uint32_t counter(std::size_t at) noexcept {
    return stubs ? *reinterpret_cast<const volatile std::uint32_t*>(stubs + at) : 0;
}
// lock inc dword ptr [rip + counter], written at `at` in the page: seven bytes.
bool count_at(std::size_t at, std::size_t counter_at) noexcept {
    const auto page = reinterpret_cast<std::uintptr_t>(stubs);
    std::int32_t displacement{};
    if (!rel32(page + at + 7, page + counter_at, displacement)) return false;
    const std::uint8_t head[3]{0xf0, 0xff, 0x05};
    std::memcpy(stubs + at, head, 3);
    std::memcpy(stubs + at + 3, &displacement, 4);
    return true;
}
// jmp rel32 at `at` in the page: five bytes.
bool jump_at(std::size_t at, std::uintptr_t target) noexcept {
    std::int32_t displacement{};
    if (!rel32(reinterpret_cast<std::uintptr_t>(stubs) + at + 5, target, displacement)) return false;
    stubs[at] = 0xe9;
    std::memcpy(stubs + at + 1, &displacement, 4);
    return true;
}

// The full check with the slots held back (texture_streaming.h, full_check); when the table counts
// as full, the batch's loop goes on to its next texture instead of taking a slot past the table, and
// the stub counts it:
//    0: mov eax, [rbx] / 2: sub eax, [rip + held_back] / 8: jb full / 10: cmp [r14], eax / 13: jb slot_taken /
//   19 full: test r8b, r8b / 22: jz on_demand / 24: lock inc [skipped_streamed] / 31: jmp next_texture /
//   36 on_demand: lock inc [skipped_on_demand] / 43: jmp next_texture
bool write_full_stub(std::uintptr_t base) noexcept {
    std::array<std::uint8_t, ts::next_texture_bytes.size()> next{};
    std::array<std::uint8_t, ts::slot_taken_bytes.size()> taken{};
    if (!memory::peek(base + ts::next_texture, next) || next != ts::next_texture_bytes || !memory::peek(base + ts::slot_taken, taken) ||
        taken != ts::slot_taken_bytes)
        return false;
    const auto page = reinterpret_cast<std::uintptr_t>(stubs);
    auto* const code = stubs + full_stub_at;
    std::int32_t to_held{}, to_taken{};
    if (!rel32(page + full_stub_at + 8, page + held_back_at, to_held) || !rel32(page + full_stub_at + 19, base + ts::slot_taken, to_taken))
        return false;
    const std::uint8_t head[19]{0x8b, 0x03, 0x2b, 0x05, 0, 0, 0, 0, 0x72, 19 - 10, 0x41, 0x39, 0x06, 0x0f, 0x82, 0, 0, 0, 0};
    std::memcpy(code, head, sizeof(head));
    std::memcpy(code + 4, &to_held, 4);
    std::memcpy(code + 15, &to_taken, 4);
    const std::uint8_t kind[5]{0x45, 0x84, 0xc0, 0x74, 36 - 24};
    std::memcpy(code + 19, kind, sizeof(kind));
    return count_at(full_stub_at + 24, skipped_streamed_at) && jump_at(full_stub_at + 31, base + ts::next_texture) &&
           count_at(full_stub_at + 36, skipped_on_demand_at) && jump_at(full_stub_at + 43, base + ts::next_texture);
}
// The run-time allocator looks at the top first (texture_streaming.h, runtime_take):
//   cmp r8d, [rsi + taken_from_top] / jae refused / lea eax, [r8 + 1] / mov edx, r8d / jmp resume /
//   refused: lock inc [refused] / jmp leave
bool write_runtime_stub(std::uintptr_t base) noexcept {
    std::array<std::uint8_t, ts::runtime_resume_bytes.size()> resume{};
    std::array<std::uint8_t, ts::runtime_leave_bytes.size()> leave{};
    if (!memory::peek(base + ts::runtime_resume, resume) || resume != ts::runtime_resume_bytes ||
        !memory::peek(base + ts::runtime_leave, leave) || leave != ts::runtime_leave_bytes)
        return false;
    const std::uint8_t check[20]{0x44, 0x3b, 0x86, 0, 0, 0, 0, 0x0f, 0x83, 12, 0, 0, 0, 0x41, 0x8d, 0x40, 0x01, 0x41, 0x8b, 0xd0};
    std::memcpy(stubs + runtime_stub_at, check, sizeof(check));
    std::memcpy(stubs + runtime_stub_at + 3, &ts::taken_from_top, 4);
    return jump_at(runtime_stub_at + 20, base + ts::runtime_resume) && count_at(runtime_stub_at + 25, refused_at) &&
           jump_at(runtime_stub_at + 32, base + ts::runtime_leave);
}
// One answer of the request list's (texture_streaming.h, request_no_handle):
//    0: cmp byte [rip + leaving], 0 / 7: je stock / 9: lock inc [finished] / 16: mov eax, answer / 21: jmp back /
//   26 stock: mov eax, stock / 31: jmp back
bool write_answer_stub(std::size_t at, std::uint8_t stock, std::uint8_t answer, std::uintptr_t back) noexcept {
    const auto page = reinterpret_cast<std::uintptr_t>(stubs);
    auto* const code = stubs + at;
    std::int32_t to_leaving{};
    if (!rel32(page + at + 7, page + leaving_at, to_leaving)) return false;
    code[0] = 0x80;
    code[1] = 0x3d;
    std::memcpy(code + 2, &to_leaving, 4);
    code[6] = 0;
    code[7] = 0x74;
    code[8] = 26 - 9;
    const std::uint8_t final_answer[5]{0xb8, answer, 0, 0, 0}, stock_answer[5]{0xb8, stock, 0, 0, 0};
    std::memcpy(code + 16, final_answer, 5);
    std::memcpy(code + 26, stock_answer, 5);
    return count_at(at + 9, finished_at) && jump_at(at + 21, back) && jump_at(at + 31, back);
}
bool answer_sites_match(std::uintptr_t base) noexcept {
    std::array<std::uint8_t, ts::request_prefix.size()> request{};
    std::array<std::uint8_t, ts::status_prefix.size()> status{};
    std::array<std::uint8_t, ts::no_handle_back_bytes.size()> request_back{}, status_back{};
    return ts::request_no_handle + 5 == ts::request_back && ts::status_no_handle + 5 == ts::status_back &&
           ts::request_no_handle - ts::request + 5 == ts::request_prefix.size() && ts::status_no_handle - ts::status + 5 == ts::status_prefix.size() &&
           memory::peek(base + ts::request, request) && request == ts::request_prefix && memory::peek(base + ts::status, status) &&
           status == ts::status_prefix && memory::peek(base + ts::request_back, request_back) && request_back == ts::no_handle_back_bytes &&
           memory::peek(base + ts::status_back, status_back) && status_back == ts::no_handle_back_bytes;
}
bool make_stubs(std::uintptr_t base) noexcept {
    stubs = static_cast<std::uint8_t*>(memory::allocate_near_image(base, supported_build::game_image_size, 2 * stub_page_bytes));
    if (!stubs) return false;
    std::memset(stubs, 0xcc, stub_page_bytes);
    DWORD previous{};
    answers_written = answer_sites_match(base) &&
                      write_answer_stub(request_stub_at, 4, ts::request_asked, base + ts::request_back) &&
                      write_answer_stub(status_stub_at, 3, ts::status_nothing_more, base + ts::status_back);
    if (write_full_stub(base) && write_runtime_stub(base) && VirtualProtect(stubs, stub_page_bytes, PAGE_EXECUTE_READ, &previous) &&
        FlushInstructionCache(GetCurrentProcess(), stubs, stub_page_bytes)) {
        hold_back(kept_back);
        return true;
    }
    VirtualFree(stubs, 0, MEM_RELEASE);
    stubs = nullptr;
    return false;
}
// One jump into a stub, its bytes checked first; a failed write is put back.
bool jump_to_stub(const char* name, std::uintptr_t at, std::span<const std::uint8_t> bytes, std::size_t stub) noexcept {
    const auto status = patch_code_jump(name, at, bytes, reinterpret_cast<std::uintptr_t>(stubs) + stub);
    if (status == HookOk) return true;
    if (status != HookBytesDiffer && status != HookOutOfReach) (void)patch_code_restore(at, bytes);
    return false;
}
// At the limit a texture goes without a slot instead of the game freezing. Both allocators or
// neither: one left as it was still freezes the game.
bool guard_full_table(std::uintptr_t base) noexcept {
    if (!make_stubs(base)) return false;
    if (!jump_to_stub("texture streaming: full table", base + ts::full_check, ts::full_check_bytes, full_stub_at)) return false;
    if (jump_to_stub("texture streaming: run-time slot", base + ts::runtime_take, ts::runtime_take_bytes, runtime_stub_at)) return true;
    (void)patch_code_restore(base + ts::full_check, ts::full_check_bytes);
    return false;
}

// The request list's two answers about a texture with no handle go through their stubs: both or
// neither.
bool answer_while_leaving(std::uintptr_t base) noexcept {
    if (!stubs || !answers_written) return false;
    const auto request_site = std::span(ts::request_prefix).last<5>(), status_site = std::span(ts::status_prefix).last<5>();
    if (!jump_to_stub("texture streaming: request without a slot", base + ts::request_no_handle, request_site, request_stub_at))
        return false;
    if (jump_to_stub("texture streaming: status without a slot", base + ts::status_no_handle, status_site, status_stub_at)) return true;
    (void)patch_code_restore(base + ts::request_no_handle, request_site);
    return false;
}

// The game's own way out of a level (level_loading.h, connection_disconnect_contract), checked here,
// before anything hooks it; null when it differs.
using Disconnect = void (*)(std::uintptr_t connection, std::uint32_t reason);
using Request = void (*)(std::uintptr_t client, std::uint32_t next);
Disconnect disconnect{};
Request request_state{};
void find_disconnect(std::uintptr_t base) noexcept {
    std::array<unsigned char, 32> head{};
    if (memory::peek(base + ll::connection_disconnect_contract.rva, head) && head == ll::connection_disconnect_contract.bytes)
        disconnect = reinterpret_cast<Disconnect>(base + ll::connection_disconnect_contract.rva);
    if (memory::peek(base + ll::level_request_contract.rva, head) && head == ll::level_request_contract.bytes)
        request_state = reinterpret_cast<Request>(base + ll::level_request_contract.rva);
    if (!disconnect || !request_state) disconnect = nullptr, request_state = nullptr; // both or neither
}
// The title screen's timer (level_loading.h, startup_timer_owner), checked here: where the pointer to
// its owner is, or 0 when the code differs.
std::uintptr_t startup_timer_owner{};
void find_startup_timer(std::uintptr_t base) noexcept {
    std::array<std::uint8_t, ll::startup_timer_owner_use_bytes.size()> owner_use{};
    std::array<std::uint8_t, ll::startup_timer_use_bytes.size()> use{};
    std::array<std::uint8_t, ll::startup_timer_update_bytes.size()> update{};
    std::array<std::uint8_t, ll::startup_timer_handler_bytes.size()> handler{};
    if (memory::peek(base + ll::startup_timer_owner_use, owner_use) && owner_use == ll::startup_timer_owner_use_bytes &&
        memory::peek(base + ll::startup_timer_use, use) && use == ll::startup_timer_use_bytes &&
        memory::peek(base + ll::startup_timer_update, update) && update == ll::startup_timer_update_bytes &&
        memory::peek(base + ll::startup_timer_handler, handler) && handler == ll::startup_timer_handler_bytes)
        startup_timer_owner = base + ll::startup_timer_owner;
}
// The client's own way on from Startup (level_loading.h, startup_reload_check), checked here.
bool reload_check_known{};
void find_startup_reload(std::uintptr_t base) noexcept {
    std::array<std::uint8_t, ll::startup_reload_check_bytes.size()> check{};
    reload_check_known = memory::peek(base + ll::startup_reload_check, check) && check == ll::startup_reload_check_bytes;
}
// Leaving a given-up load: the client does not ask for its kept level at Startup, so the menu comes
// through the title screen's timer, held until the given-up map has stopped loading.
void no_reload_on_startup(std::uintptr_t client) noexcept {
    if (!reload_check_known || !client) return;
    __try {
        *reinterpret_cast<volatile std::uint8_t*>(client + ll::client_reload_on_startup) = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// The timer and its state, or 0.
std::uintptr_t startup_timer(std::uint32_t& state) noexcept {
    std::uintptr_t owner{}, timer{};
    if (!startup_timer_owner || !memory::peek(startup_timer_owner, owner) || !owner || !memory::peek(owner + ll::startup_timer, timer) ||
        !timer || !memory::peek(timer + ll::startup_timer_state, state))
        return 0;
    return timer;
}
bool set_startup_timer(std::uintptr_t timer, std::uint32_t state, float left) noexcept {
    __try {
        *reinterpret_cast<volatile float*>(timer + ll::startup_timer_left) = left;
        *reinterpret_cast<volatile std::uint32_t*>(timer + ll::startup_timer_state) = state;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// Leaving a given-up load, and on every update until the menu is asked for (MenuWait::holding): a
// level waiting in the timer would be asked for the moment the client is in Startup, so the timer
// counts instead, and its count is put back to the game's own 30 s each time, so it never runs out by
// itself. The menu comes when end_startup_wait ends the count.
constexpr float startup_wait_s = 30.0f;
// The timer's state as it was: ~0u when it is not there.
std::uint32_t hold_startup_wait() noexcept {
    std::uint32_t state{~0u};
    if (const auto timer = startup_timer(state); timer && (state == ll::startup_timer_waiting || state == ll::startup_timer_counting))
        (void)set_startup_timer(timer, ll::startup_timer_counting, startup_wait_s);
    return state;
}
// The count ends: the game asks for the menu's level on its next update. True when it did.
bool end_startup_wait() noexcept {
    std::uint32_t state{};
    const auto timer = startup_timer(state);
    return timer && (state == ll::startup_timer_counting || state == ll::startup_timer_idle) &&
           set_startup_timer(timer, ll::startup_timer_counting, 0.0f);
}
// The client's connection to the world it plays: 0 when there is none.
std::uintptr_t client_connection(std::uintptr_t client) noexcept {
    std::uintptr_t context{}, connection{};
    std::uint32_t offset{};
    if (!client || !image || !memory::peek(client + ll::client_context, context) || !context ||
        !memory::peek(image + addr::engine::context_client_connection_offset, offset) || offset >= 0x1000000 ||
        !memory::peek(context + offset, connection))
        return 0;
    return connection;
}

void say(logging::Level level, const char* text) noexcept {
    try {
        logging::log(level, logging::Channel::runtime, "Texture streaming: {}", text);
    } catch (...) {}
}
} // namespace

bool install(std::uintptr_t base) noexcept {
    if (installed.exchange(true)) return raised.load();
    if (!base) return false;
    image = base;
    if (stock_asked()) {
        say(logging::Level::warning, "texture_limit_stock.txt is there; the game keeps its own limit of streamed textures.");
        return false;
    }
    // Everything is checked before anything is changed: the constructor, and each instruction
    // byte for byte.
    std::array<unsigned char, 32> head{};
    if (!memory::peek(base + ts::constructor.rva, head) || head != ts::constructor.bytes) {
        say(logging::Level::warning, "this build's manager differs; the game keeps its own limit of streamed textures.");
        return false;
    }
    std::uintptr_t first = ~std::uintptr_t{}, last{};
    for (const auto& site : ts::sites) {
        std::array<unsigned char, 15> now{};
        if (site.size > now.size() || site.at + 4u > site.size || !memory::peek_bytes(base + site.rva, now.data(), site.size) ||
            std::memcmp(now.data(), site.bytes, site.size) != 0) {
            say(logging::Level::warning, "this build's streaming code differs; the game keeps its own limit of streamed textures.");
            return false;
        }
        first = std::min(first, base + site.rva);
        last = std::max(last, base + site.rva + site.size);
    }
    for (const auto& rewrite : ts::renderer_rewrites) {
        std::array<unsigned char, 12> now{};
        if (!memory::peek(base + rewrite.rva, now) || std::memcmp(now.data(), rewrite.stock, now.size()) != 0) {
            say(logging::Level::warning, "this build's renderer differs; the game keeps its own limit of streamed textures.");
            return false;
        }
        first = std::min(first, base + rewrite.rva);
        last = std::max(last, base + rewrite.rva + now.size());
    }
    if (!wide_sites_match(base)) {
        say(logging::Level::warning, "this build's handle checks differ; the game keeps its own limit of streamed textures.");
        return false;
    }
    std::uintptr_t manager{};
    if (!memory::peek(base + ts::manager, manager) || manager) {
        say(logging::Level::warning, "the game had made its manager already; it keeps its own limit of streamed textures.");
        return false;
    }
    // A handle's index takes all 16 bits before there are more slots than 15 bits hold.
    if (!write_wide_sites(base)) {
        say(logging::Level::warning, "the handle checks could not be written; the game keeps its own limit of streamed textures.");
        return false;
    }
    const auto target = reinterpret_cast<void*>(base + ts::constructor.rva);
    if (hook_prepare(target, reinterpret_cast<void*>(&made), reinterpret_cast<void**>(&original)) != HookOk) {
        original = nullptr;
        say(logging::Level::warning, "the manager's constructor could not be hooked; the game keeps its own limit of streamed textures.");
        return false;
    }
    // One span of pages made writable for all of it, so no write can fail half way through.
    DWORD before{};
    const auto span = last - first;
    if (!VirtualProtect(reinterpret_cast<void*>(first), span, PAGE_EXECUTE_READWRITE, &before)) {
        say(logging::Level::warning, "the streaming code could not be made writable; the game keeps its own limit of streamed textures.");
        return false;
    }
    for (const auto& site : ts::sites) {
        const auto value = ts::raised(site.value, stock_value(site));
        std::memcpy(reinterpret_cast<void*>(base + site.rva + site.at), &value, 4);
    }
    for (const auto& rewrite : ts::renderer_rewrites)
        std::memcpy(reinterpret_cast<void*>(base + rewrite.rva), rewrite.raised, sizeof(rewrite.raised));
    DWORD ignored{};
    VirtualProtect(reinterpret_cast<void*>(first), span, before, &ignored);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(first), span);
    raised.store(true);
    const bool guarded = hook(base, ts::filter_loading, reinterpret_cast<void*>(&filtered<0>), reinterpret_cast<void**>(&original_filters[0])) &
                         hook(base, ts::filter_waiting, reinterpret_cast<void*>(&filtered<1>), reinterpret_cast<void**>(&original_filters[1])) &
                         hook(base, ts::sort_wanted, reinterpret_cast<void*>(&sorted), reinterpret_cast<void**>(&original_sort));
    if (!guarded)
        say(logging::Level::error, "the limit was raised but a function with room for 20480 on its stack could not be hooked; past 20480 the game may crash.");
    const bool simd_merge = hook(base, ts::priority_merge, reinterpret_cast<void*>(&priority_merge_simd),
        reinterpret_cast<void**>(&original_priority_merge));
    const bool fast_fill = patch_code("texture streaming: rep stosd priority fill", base + ts::priority_fill_rva,
        ts::priority_fill_stock, ts::priority_fill_fast) == HookOk;
    if (simd_merge || fast_fill)
        logging::log(logging::Level::info, logging::Channel::runtime,
            "Texture streaming: priority loops optimized (SIMD merge {}, fast fill {}).",
            simd_merge ? "on" : "skipped", fast_fill ? "on" : "skipped");
    find_disconnect(base);
    find_startup_timer(base);
    find_startup_reload(base);
    const bool guarded_full = guard_full_table(base);
    // The way back to the menu needs the game's way out of a level and the request list's answers.
    if (!guarded_full || !answer_while_leaving(base)) disconnect = nullptr, request_state = nullptr;
    soft_full.store(guarded_full);
    if (guarded_full)
        say(logging::Level::info, disconnect ? "when every slot is taken, a new texture goes without one instead of the game freezing, "
                                               "and a map load that needs one is stopped before it is drawn and the player goes back to the "
                                               "menu."
                                             : "when every slot is taken, a new texture goes without one instead of the game freezing; this "
                                               "build's way out of a level differs, so a map load that needs one is stopped where it is.");
    else
        say(logging::Level::warning, "the full-table guards could not be written; at the limit the game still freezes.");
#if defined(DINGOSDK_DEV_TOOLS)
    high_test.store(beside_game(L"texture_limit_high_test.txt"));
    if (high_test.load()) high_start.store(high_test_slot());
#endif
    if (hook_enable(target) != HookOk)
        say(logging::Level::error, "the limit was raised but the constructor's hook did not start; the manager's lists keep 20480 entries.");
    return true;
}

Use use() noexcept {
    Use result;
    result.limit = raised.load() ? ts::raised_count : ts::stock_count;
    result.soft_full = soft_full.load();
    result.skipped = std::uint64_t{counter(skipped_streamed_at)} + counter(skipped_on_demand_at);
    result.held_back = counter(held_back_at);
    std::uintptr_t manager{};
    std::uint32_t bottom{}, top{};
    if (!image || !memory::peek(image + ts::manager, manager) || !manager || !memory::peek(manager + ts::taken_from_bottom, bottom) ||
        !memory::peek(manager + ts::taken_from_top, top) || top > result.limit || bottom > result.limit)
        return result;
    result.known = true;
    result.taken = std::min(result.limit, bottom + (result.limit - top));
    return result;
}

namespace {
// Freed slots at the end of the bottom's run go back to it, under the manager's own lock
// (texture_streaming.h, slots_lock): the count of slots taken from the bottom only ever grows, so the
// slots held back above it would otherwise be used up for good by the first load that is let into them.
// A free slot has no texture, nobody holding its own lock, and is not waiting in the manager's set
// (texture_streaming.h, slot_pending): one that is stays below the count, where it is handed out again.
void return_trailing_slots() noexcept {
    std::uintptr_t manager{};
    if (!image || !memory::peek(image + ts::manager, manager) || !manager) return;
    std::uint32_t floor{};
#if defined(DINGOSDK_DEV_TOOLS)
    if (high_test.load()) floor = high_start.load(); // (the test's empty slots below stay below)
#endif
    auto* const lock = reinterpret_cast<CRITICAL_SECTION*>(manager + ts::slots_lock);
    EnterCriticalSection(lock);
    auto& bottom = *reinterpret_cast<std::uint32_t*>(manager + ts::taken_from_bottom);
    auto& hint = *reinterpret_cast<std::uint32_t*>(manager + ts::bottom_hint);
    auto count = bottom;
    if (count <= ts::raised_count) {
        while (count > floor) {
            const auto slot = manager + ts::raised_slots + std::uintptr_t{count - 1} * ts::slot_size;
            if (*reinterpret_cast<const volatile std::uint8_t*>(slot) || *reinterpret_cast<const volatile std::uintptr_t*>(slot + ts::slot_texture) ||
                (*reinterpret_cast<const volatile std::uint8_t*>(slot + ts::slot_flags) & ts::slot_pending))
                break;
            --count;
        }
        bottom = count;
        if (hint > count) hint = count;
    }
    LeaveCriticalSection(lock);
}
}

namespace {
// The load being watched, and what is said once the player is back at the menu.
LoadWatch watch;
bool returning{}, left_level{}, told_at_menu{};
// A level has been up since the game started: before that the load is the menu's own (at boot), and
// there is nothing to go back to (seen in game, 2026-12-02: leaving it, the menu's next load waited
// for good).
bool level_was_up{};
bool told_cannot_leave{}; // (said once for a load)
std::atomic<bool> giving_up{};
std::uint64_t told_lost{};
// The menu's load ends the world that holds the given-up map. Seen in game (2026-12-02): that world
// goes on loading the map for a second or two after a give-up, and its loads wait on the texture
// request list. When the menu followed within a second, the game crashed (a worker of the game's on a
// lock already freed, Skate.exe+0x417a08e; a texture's slot emptied while still in the manager's set,
// Skate.exe+0x3e677a2) or the menu's load waited for good on the world, in about one return of five.
// So the client leaves the load at once, and the title screen's timer is held (hold_startup_wait,
// no_reload_on_startup) until the map is quiet (MenuWait); the answers stay final until the menu's
// load begins. With that, 29 returns in a row came back to the menu, each about 4 s after the give-up.
// A map that never goes quiet keeps the menu from loading for good, and the player is told to close
// the game.
MenuWait menu_wait;
std::uint64_t given_up_at{};
constexpr const char* stopped_title = "This map needs too many textures";
constexpr const char* card_label = "TEXTURES";

constexpr const char* cannot_leave =
    "It needs more textures than the game can hold, so it cannot load, and the game cannot go back to the menu from here. Close "
    "the game, turn off some mods and start it again.";
constexpr const char* slow_to_leave =
    "It needs more textures than the game can hold, so it was stopped. The game is taking long to go back to the menu. If it does "
    "not get there, close the game, turn off some mods and start it again.";

// The game's own way out: the connection closes as when its world stops answering, and the client goes
// to Lost connection, which a client only reaches by itself from a level that is up: there it unloads
// the level, its textures with it, and starts again from the menu.
void leave_now(std::uintptr_t client) noexcept {
    no_reload_on_startup(client);
    [[maybe_unused]] const auto timer = hold_startup_wait();
#if defined(DINGOSDK_DEV_TOOLS)
    try {
        logging::log(logging::Level::info, logging::Channel::runtime, "Texture streaming (dev): leaving the load; the title screen's timer was {}.",
            timer == ~0u ? std::string("not found") : std::to_string(timer));
    } catch (...) {}
#endif
    if (const auto connection = client_connection(client)) disconnect(connection, ll::reason_timed_out);
    request_state(client, ll::lost_connection);
}
void give_up(std::uintptr_t client, unsigned state, std::uint64_t lost) noexcept {
    // The menu's own load, on the way back from one given up, is the way back itself, so it goes on.
    // Its textures without a slot keep the game's own answers ("not the manager's yet"), so nothing
    // draws one; seen in game, the menu comes up all the same (2026-12-02), and if it does not, the
    // player is told (say_stuck).
    if (returning) {
        try {
            logging::log(logging::Level::warning, logging::Channel::runtime,
                "Texture streaming: {} texture(s) went without a slot while the menu loaded again after a load was given up ({}); it "
                "goes on.", lost, client_state_name(state));
        } catch (...) {}
        return;
    }
    const auto connection = client_connection(client);
    const bool leave = disconnect && request_state && connection && level_was_up;
    told_cannot_leave = false;
    try {
        logging::log(logging::Level::error, logging::Channel::runtime,
            "Texture streaming: {} texture(s) went without a slot while loading ({}); such a texture has nothing to draw with, so the "
            "load is given up{}.",
            lost, client_state_name(state),
            leave           ? " and the game goes back to the menu"
            : level_was_up  ? ", but the game's way out of a level is not there"
                            : "; it is the menu's own load, so there is nothing to go back to");
        if (leave) {
            overlay::notify(overlay::NoticeLevel::warning, stopped_title,
                "It needs more textures than the game can hold, so it cannot load. Going back to the menu: turn off some mods to "
                "play it.");
            returning = true;
            left_level = told_at_menu = false;
            told_lost = lost;
        } else {
            told_cannot_leave = true;
            overlay::notify(overlay::NoticeLevel::error, stopped_title, cannot_leave);
            overlay::show_message(stopped_title, cannot_leave, card_label);
        }
    } catch (...) {}
    // While it leaves, nothing waits for good on the lost textures (texture_streaming.h, request_no_handle).
    if (leave) {
        giving_up.store(true);
        leaving(true);
        given_up_at = GetTickCount64();
        menu_wait.leave(given_up_at, std::uint64_t{counter(skipped_streamed_at)} + counter(skipped_on_demand_at), counter(finished_at));
        leave_now(client);
    }
}
// A given-up load the client has not left well after (LoadWatch::stuck_ms), or a menu not up long after it
// was asked for (MenuWait::menu_up_max_ms): the player is told, and the way back goes on. On a slow PC both
// only take longer, and given up on here the title screen's timer would have stayed held for good, the
// lost textures would have been waited for again, and the menu's load would have lost the slots kept for it.
void say_slow(unsigned state, std::uint64_t seconds) noexcept {
    try {
        logging::log(logging::Level::warning, logging::Channel::runtime,
            "Texture streaming: the client is in {} {} s after the load was given up, not back at the menu yet.", client_state_name(state), seconds);
        if (!told_cannot_leave) {
            told_cannot_leave = true;
            overlay::show_message(stopped_title, slow_to_leave, card_label);
        }
    } catch (...) {}
}
// A given-up map that never goes quiet (MenuWait::settle_max_ms): the game cannot go back, and the player is
// told to close it. The title screen's timer stays held (MenuWait::holding), so the menu never loads over the
// map.
void say_stuck(unsigned state, std::uint64_t seconds) noexcept {
    returning = false;
    giving_up.store(false);
    leaving(false);
    hold_back(kept_back);
    try {
        logging::log(logging::Level::error, logging::Channel::runtime,
            "Texture streaming: the client is in {} {} s after the load was given up, not back at the menu; it cannot go back to it.",
            client_state_name(state), seconds);
        // (Also where it was said to be slow: this is what became of it.)
        told_cannot_leave = true;
        overlay::notify(overlay::NoticeLevel::error, stopped_title, cannot_leave);
        overlay::show_message(stopped_title, cannot_leave, card_label);
    } catch (...) {}
}
#if defined(DINGOSDK_DEV_TOOLS)
// Development builds: while textures go without a slot during a load, how many, and what the load is
// still doing.
void say_waiting(unsigned state, std::uint64_t now, std::uint64_t skipped) noexcept {
    static std::uint64_t next{}, entered{};
    static unsigned last{~0u};
    if (state != last) {
        last = state;
        entered = now;
    }
    const auto lost = watch.lost(skipped);
    if (!lost || now < next) return;
    next = now + 5000;
    std::uintptr_t manager{};
    std::uint32_t batches{};
    const bool read = image && memory::peek(image + ts::manager, manager) && manager && memory::peek(manager + ts::batches_in_flight, batches);
    try {
        logging::log(logging::Level::warning, logging::Channel::runtime,
            "Texture streaming (dev): {} streamed and {} on-demand texture(s) went without a slot, {} of them during this load, {} "
            "refused at run time, {} final answer(s) given; the manager has {} batch(es) in flight; the client has been in {} for {} s.",
            counter(skipped_streamed_at), counter(skipped_on_demand_at), lost, counter(refused_at), counter(finished_at),
            read ? std::to_string(batches) : std::string("?"), client_state_name(state), (now - entered) / 1000);
    } catch (...) {}
}
#endif
}

bool giving_up_load() noexcept { return giving_up.load(); }

void tick(std::uintptr_t client) noexcept {
    std::uint32_t client_state{};
    if (client && soft_full.load() && memory::peek(client + ll::client_state, client_state)) {
        const auto now = GetTickCount64();
        const auto skipped = std::uint64_t{counter(skipped_streamed_at)} + counter(skipped_on_demand_at);
        if (client_state == LoadWatch::active) level_was_up = true;
        switch (watch.step(now, client_state, skipped)) {
        case LoadWatch::Step::give_up: give_up(client, client_state, watch.lost(skipped)); break;
        case LoadWatch::Step::stuck: say_slow(client_state, LoadWatch::stuck_ms / 1000); break;
        case LoadWatch::Step::nothing: break;
        }
        // The title screen's timer never runs out by itself while the given-up map may still be loading.
        if (menu_wait.holding()) (void)hold_startup_wait();
#if defined(DINGOSDK_DEV_TOOLS)
        say_waiting(client_state, now, skipped);
#endif
        // Going back (`returning` from the give-up until the menu's level is up). Once the level is left
        // the client is in Startup, where the title screen's timer is ended when the given-up map is
        // quiet, and the menu's level loads (level_loading.h, startup_timer_owner). When the menu's load
        // begins, the request list's answers are the game's again and the slots held back are free for
        // it: the world that kept the given-up map lets the map go only once that load's screen is up.
        // With the menu's level up the player is told, where it stays until answered, and the slots are
        // held back again.
        if (returning) {
            if (!LoadWatch::loading(client_state) && !LoadWatch::at_menu(client_state)) left_level = true;
            std::uintptr_t manager{};
            std::uint32_t batches{~0u};
            if (image && memory::peek(image + ts::manager, manager) && manager) (void)memory::peek(manager + ts::batches_in_flight, batches);
            const bool title_screen = client_state == LoadWatch::startup, menu_up = left_level && client_state == LoadWatch::active;
#if defined(DINGOSDK_DEV_TOOLS)
            if (title_screen && !menu_wait.asked) {
                static std::uint64_t seen_for{};
                std::uint32_t timer_state{~0u};
                (void)startup_timer(timer_state);
                if (seen_for != given_up_at) {
                    seen_for = given_up_at;
                    try {
                        logging::log(logging::Level::info, logging::Channel::runtime,
                            "Texture streaming (dev): at the title screen {} ms after leaving; its timer is {}; quiet {}.",
                            now - menu_wait.left_at, timer_state, menu_wait.settled(now));
                    } catch (...) {}
                }
            }
#endif
            switch (menu_wait.step(now, skipped, counter(finished_at), batches, title_screen, menu_up)) {
            case MenuWait::Step::menu:
                if (end_startup_wait()) {
                    try {
                        logging::log(logging::Level::info, logging::Channel::runtime,
                            "Texture streaming: the map stopped loading {} ms after the load was given up; the menu loads now.",
                            now - given_up_at);
                    } catch (...) {}
                }
                break;
            case MenuWait::Step::slow: say_slow(client_state, (now - given_up_at) / 1000); break;
            case MenuWait::Step::stuck:
                try {
                    logging::log(logging::Level::error, logging::Channel::runtime,
                        "Texture streaming: the given-up map was still loading {} s after the client came to the title screen ({}); the "
                        "menu is not loaded over it.",
                        MenuWait::settle_max_ms / 1000,
                        batches == ~0u ? std::string("its batches in flight could not be read") :
                                         std::to_string(batches) + " batch(es) of textures in flight");
                } catch (...) {}
                say_stuck(client_state, (now - given_up_at) / 1000);
                break;
            case MenuWait::Step::wait: break;
            }
        }
        if (returning) {
            if (left_level && !told_at_menu && client_state == LoadWatch::active) {
                told_at_menu = true;
                giving_up.store(false);
                const auto state = use();
                try {
                    logging::log(logging::Level::info, logging::Channel::runtime,
                        "Texture streaming: back at the menu after the load was given up; {} of {} streamed textures in use.", state.taken,
                        state.limit);
                    overlay::show_message(stopped_title,
                        "The map needed more textures than the game can hold (" + std::to_string(state.limit) + "), so it was stopped: " +
                            std::to_string(told_lost) + " of them had no room. Turn off some mods and try again.",
                        card_label);
                } catch (...) {}
            }
            if (left_level && LoadWatch::loading(client_state)) {
                leaving(false);
                if (counter(held_back_at)) {
                    hold_back(0);
                    try {
                        logging::log(logging::Level::info, logging::Channel::runtime,
                            "Texture streaming: the {} slots held back are free for the menu's load ({} of {} in use).", kept_back,
                            use().taken, use().limit);
                    } catch (...) {}
                }
            }
            if (left_level && client_state == LoadWatch::active) {
                returning = false;
                hold_back(kept_back);
            }
        }
    }
    static ULONGLONG next{};
    static bool warned{}, full{};
    static std::uint32_t most{};
    const auto now = GetTickCount64();
    if (now < next) return;
    next = now + 2000;
    if (soft_full.load()) return_trailing_slots();
    const auto state = use();
    if (!state.known) return;
    const auto percent = static_cast<unsigned>(std::uint64_t{state.taken} * 100 / state.limit);
    try {
        // (A new high, in steps: how close a session came is worth having in a log.)
        if (state.taken >= most + state.limit / 20) {
            most = state.taken;
            logging::log(logging::Level::info, logging::Channel::runtime, "Texture streaming: {} of {} streamed textures in use ({}%).",
                state.taken, state.limit, percent);
        }
        if (state.taken + state.held_back >= state.limit && !full) {
            full = true;
            if (state.soft_full) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "Texture streaming: {} of {} streamed textures are in use ({} held back for going back to the menu); until some are "
                    "freed a new texture goes without a slot, and a map load that loses one is stopped for the menu.", state.taken,
                    state.limit, state.held_back);
                if (!returning && !told_cannot_leave) // (a load given up says what happens itself)
                    overlay::notify(overlay::NoticeLevel::error, "Too many textures loaded",
                        "The game is out of room for textures, so new ones cannot load. A map that cannot finish loading is stopped and "
                        "you go back to the menu. Turn off some mods.");
            } else {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "Texture streaming: all {} streamed textures are in use; the game hangs when it needs one more.", state.limit);
                overlay::notify(overlay::NoticeLevel::error, "Too many textures loaded",
                    "The game is out of room for textures and may freeze. Uninstall some mods to play safely.");
            }
        } else if (percent >= 90 && !warned) {
            warned = true;
            logging::log(logging::Level::warning, logging::Channel::runtime, "Texture streaming: {} of {} streamed textures in use ({}%); {}",
                state.taken, state.limit, percent,
                state.soft_full ? "past the limit a map that needs more is stopped before it is drawn and the game goes back to the menu."
                                : "the game hangs at the limit.");
            overlay::notify(overlay::NoticeLevel::warning, "Close to the texture limit",
                std::to_string(state.taken) + " of " + std::to_string(state.limit) +
                    (state.soft_full ? " textures are loaded. Past the limit a map that needs more is stopped and you go back to the menu. "
                                       "Do not install any more mods, or turn some off."
                                     : " textures are loaded, and the game freezes at the limit. Do not install any more mods, or uninstall some."));
        } else if (percent < 80) {
            warned = full = false; // told again the next time it comes close
        }
    } catch (...) {}
}
} // namespace dingosdk::texture_handle_limit
