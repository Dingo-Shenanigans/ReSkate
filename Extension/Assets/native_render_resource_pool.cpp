#include "native_render_resource_pool.h"

#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Hooks/patches.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/supported_build.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/render_resource_pool.h"

#include <Windows.h>
#include <intrin.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <limits>
#include <mutex>
#include <span>
#include <utility>

namespace dingosdk {
namespace {
namespace contract = addr::render_resource_pool;

constexpr std::size_t record_bytes =
    native_render_resource_capacity * native_render_resource_record_size;
constexpr std::size_t metadata_bytes = native_render_resource_capacity * sizeof(std::uint32_t);
constexpr std::size_t resource_flag_bytes = native_render_resource_capacity;
constexpr std::size_t needed_bitset_bytes = native_render_resource_capacity / 8;
constexpr std::size_t lod_entry_bytes = native_render_resource_capacity * 6 * 16;
constexpr std::size_t metadata_storage_bytes =
    metadata_bytes + resource_flag_bytes + needed_bitset_bytes + lod_entry_bytes;
constexpr std::size_t index_table_capacity = native_render_resource_capacity + 1;
constexpr std::size_t index_bucket_count = native_render_resource_capacity + 1;
constexpr std::size_t index_bucket_slots = index_bucket_count + 1;
constexpr std::size_t index_node_size = 0x10;
constexpr std::size_t index_bucket_bytes = index_bucket_slots * sizeof(std::uintptr_t);
constexpr std::size_t index_node_bytes = index_table_capacity * index_node_size;
constexpr std::size_t resource_state_stride = 0x738;
constexpr std::size_t resource_state_bytes =
    native_render_resource_capacity * resource_state_stride;
constexpr std::size_t relation_masks_per_resource = 6;
constexpr std::size_t relation_mask_bytes = native_render_resource_capacity *
    relation_masks_per_resource * sizeof(std::uint64_t);
constexpr std::ptrdiff_t vector_begin_offset = contract::vector_begin_offset;
constexpr std::ptrdiff_t vector_end_offset = contract::vector_end_offset;
constexpr std::ptrdiff_t vector_capacity_offset = contract::vector_capacity_offset;
constexpr std::ptrdiff_t metadata_begin_offset = contract::metadata_begin_offset;
constexpr std::ptrdiff_t metadata_end_offset = contract::metadata_end_offset;
constexpr std::ptrdiff_t resource_state_vector_offset = contract::resource_state_vector_offset;
constexpr std::ptrdiff_t relation_mask_vector_offset = contract::relation_mask_vector_offset;
constexpr std::ptrdiff_t index_buckets_offset = 0x00;
constexpr std::ptrdiff_t index_bucket_count_offset = 0x08;
constexpr std::ptrdiff_t index_free_list_offset = 0x20;
constexpr std::ptrdiff_t index_node_cursor_offset = 0x28;
constexpr std::ptrdiff_t index_node_end_offset = 0x30;
constexpr std::ptrdiff_t index_node_stride_offset = 0x38;
static_assert(record_bytes == 0x00f00000);
static_assert(metadata_bytes == 0x00040000);
static_assert(resource_flag_bytes == 0x00010000);
static_assert(needed_bitset_bytes == 0x00002000);
static_assert(lod_entry_bytes == 0x00600000);
static_assert(metadata_storage_bytes == 0x00652000);
static_assert(index_table_capacity == 0x10001);
static_assert(index_bucket_slots == 0x10002);
static_assert(index_node_bytes == 0x100010);
static_assert(resource_state_bytes == 0x07380000);
static_assert(relation_mask_bytes == 0x00300000);

using NativeConstructor = void* (__fastcall *)(void*, void*);
using IndexTableConstructor = void* (__fastcall *)(void*, void*, void*);
using PrioScratchAlloc = void* (__fastcall *)(void*);
using PrioSchedule = void (__fastcall *)(std::byte*, void*, std::byte*);
using PrioWorker = void (__fastcall *)(std::byte*, std::byte*, int);
using PrioWorkerBody = void (__fastcall *)(std::byte*, std::uint32_t, std::uint32_t, void*, void*);
using PrioReduce = void (__fastcall *)(std::byte*, std::byte*);

constexpr std::size_t prio_worker_count = 4;
constexpr std::size_t prio_worker_floats = native_render_resource_capacity;
constexpr std::size_t prio_worker_bytes = prio_worker_floats * sizeof(float);
constexpr std::size_t prio_control_offset = 0x40000;
constexpr std::size_t prio_control_bytes = 0x80;
constexpr std::size_t prio_mesh_arrays_offset = prio_control_offset + prio_control_bytes;
constexpr std::size_t prio_group_arrays_offset =
    prio_mesh_arrays_offset + prio_worker_count * prio_worker_bytes;
constexpr std::size_t enlarged_prio_scratch_bytes =
    prio_group_arrays_offset + prio_worker_count * prio_worker_bytes;
static_assert(prio_worker_bytes == 0x00040000);
static_assert(enlarged_prio_scratch_bytes == 0x00240080);

// Records and metadata every renderer built on the constructor uses; the
// resource states and relation masks only the state owner has
// (contract::state_owner_call_rva). 115.5 MB of states went to the other
// renderer as well, which never touches them.
struct Buffers {
    std::byte* records{};
    std::uint32_t* metadata{};
    std::uint8_t* resource_flags{};
    std::byte* resource_states{};
    std::uint64_t* relation_masks{};

    explicit operator bool() const noexcept { return records && metadata && resource_flags; }
    bool has_states() const noexcept { return resource_states && relation_masks; }
};

struct IndexTableBuffers {
    std::uintptr_t* buckets{};
    std::byte* nodes{};

    explicit operator bool() const noexcept { return buckets && nodes; }
};

std::atomic<NativeConstructor> original_constructor{};
std::atomic<IndexTableConstructor> original_index_table_constructor{};
std::atomic<PrioScratchAlloc> original_prio_scratch_alloc{};
std::atomic<PrioSchedule> original_prio_schedule{};
std::atomic<PrioWorker> original_prio_worker_a{};
std::atomic<PrioWorker> original_prio_worker_b{};
std::atomic<PrioReduce> original_prio_reduce{};
constexpr std::size_t max_enlarged_prio_scratches = 64;
std::array<std::atomic<std::byte*>, max_enlarged_prio_scratches> enlarged_prio_scratches{};
std::atomic<std::size_t> enlarged_prio_scratch_count{};

bool is_enlarged_prio_scratch(const std::byte* p) noexcept {
    if (!p) return false;
    const auto count = (std::min)(
        enlarged_prio_scratch_count.load(std::memory_order_acquire),
        max_enlarged_prio_scratches);
    for (std::size_t i = 0; i < count; ++i)
        if (enlarged_prio_scratches[i].load(std::memory_order_relaxed) == p) return true;
    return false;
}
std::mutex install_mutex;
std::mutex allocation_mutex;
Buffers reserved_buffers{};
std::array<IndexTableBuffers, 2> reserved_index_tables{};
std::size_t next_reserved_index_table{};
std::byte* resource_flag_stubs{};
std::uintptr_t installed_base{};
// Where the state owner's constructor call returns to in the game.
std::atomic<std::uintptr_t> state_owner_return{};
// The renderer that has resource states, once constructed.
std::atomic<std::uintptr_t> state_owner{};

bool read_memory(const void* source, void* destination, std::size_t size) noexcept {
    SIZE_T count{};
    return ReadProcessMemory(GetCurrentProcess(), source, destination, size, &count) && count == size;
}

bool matches(std::uintptr_t address, std::span<const std::uint8_t> expected) noexcept {
    if (expected.empty()) return true;
    std::array<std::uint8_t, 32> actual{};
    if (expected.size() > actual.size()) return false;
    return read_memory(reinterpret_cast<const void*>(address), actual.data(), expected.size()) &&
        std::memcmp(actual.data(), expected.data(), expected.size()) == 0;
}

bool validate_contract(std::uintptr_t base) noexcept {
    if (!base || base > std::numeric_limits<std::uintptr_t>::max() - supported_build::game_image_size)
        return false;
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!read_memory(reinterpret_cast<const void*>(base), &dos, sizeof(dos)) ||
        dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(dos)) ||
        dos.e_lfanew > 0x1000 ||
        !read_memory(reinterpret_cast<const void*>(base + dos.e_lfanew), &nt, sizeof(nt)) ||
        nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.OptionalHeader.SizeOfImage != supported_build::game_image_size ||
        !matches(base + contract::constructor_rva, contract::constructor_entry) ||
        !matches(base + contract::index_table_constructor_rva,
            contract::index_table_constructor_entry) ||
        !matches(base + contract::resource_flags_priority_rva,
            contract::resource_flags_read_priority) ||
        !matches(base + contract::resource_flags_visibility_rva,
            contract::resource_flags_read_visibility) ||
        !matches(base + contract::lod_entries_mesh_rva, contract::lod_entries_mesh_expected) ||
        !matches(base + contract::lod_entries_other_rva, contract::lod_entries_other_expected) ||
        !matches(base + contract::needed_bitset_init_rva, contract::needed_bitset_init_expected) ||
        !matches(base + contract::needed_bitset_reload_rva, contract::needed_bitset_reload_expected) ||
        !matches(base + contract::lod_entries_phase1_rva, contract::lod_entries_phase1_expected) ||
        !matches(base + contract::lod_entries_phase2_rva, contract::lod_entries_phase2_expected) ||
        !matches(base + contract::needed_bitset_test_rva, contract::needed_bitset_test_expected) ||
        !matches(base + contract::needed_bitset_set2_rva, contract::needed_bitset_set2_expected) ||
        !matches(base + contract::prio_scratch_alloc_rva, contract::prio_scratch_alloc_entry) ||
        !matches(base + contract::prio_scratch_store_rva, contract::prio_scratch_store_opcode) ||
        !matches(base + contract::prio_schedule_rva, contract::prio_schedule_entry) ||
        !matches(base + contract::prio_worker_a_rva, contract::prio_worker_a_entry) ||
        !matches(base + contract::prio_worker_b_rva, contract::prio_worker_b_entry) ||
        !matches(base + contract::prio_reduce_rva, contract::prio_reduce_entry) ||
        !matches(base + contract::prio_worker_a_body_rva, contract::prio_worker_a_body_entry) ||
        !matches(base + contract::prio_worker_b_body_rva, contract::prio_worker_b_body_entry)) return false;
    // The state owner's call to the constructor: an E8 call whose target is it.
    std::array<std::uint8_t, 5> call{};
    std::int32_t displacement{};
    if (!read_memory(reinterpret_cast<const void*>(base + contract::state_owner_call_rva), call.data(), call.size()) ||
        call[0] != 0xe8) return false;
    std::memcpy(&displacement, call.data() + 1, sizeof(displacement));
    if (contract::state_owner_call_rva + call.size() + displacement != contract::constructor_rva) return false;
    for (const auto& patch : contract::patches)
        if (patch.expected.size() != patch.replacement.size() ||
            !matches(base + patch.rva, patch.expected)) return false;
    return true;
}

void free_buffers(Buffers& buffers) noexcept;

Buffers allocate_buffers(bool states) noexcept {
    Buffers result{};
    result.records = static_cast<std::byte*>(VirtualAlloc(
        nullptr, record_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!result.records) return {};
    result.metadata = static_cast<std::uint32_t*>(VirtualAlloc(
        nullptr, metadata_storage_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!result.metadata) {
        VirtualFree(result.records, 0, MEM_RELEASE);
        return {};
    }
    result.resource_flags = reinterpret_cast<std::uint8_t*>(result.metadata) + metadata_bytes;
    if (!states) return result;
    result.resource_states = static_cast<std::byte*>(VirtualAlloc(
        nullptr, resource_state_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    result.relation_masks = !result.resource_states ? nullptr : static_cast<std::uint64_t*>(VirtualAlloc(
        nullptr, relation_mask_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!result.has_states()) {
        free_buffers(result);
        return {};
    }
    return result;
}

IndexTableBuffers allocate_index_table_buffers() noexcept {
    IndexTableBuffers result{};
    result.buckets = static_cast<std::uintptr_t*>(VirtualAlloc(
        nullptr, index_bucket_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!result.buckets) return {};
    result.nodes = static_cast<std::byte*>(VirtualAlloc(
        nullptr, index_node_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!result.nodes) {
        VirtualFree(result.buckets, 0, MEM_RELEASE);
        return {};
    }
    // Native lookup tables keep an all-ones marker immediately after the
    // addressable bucket range.
    result.buckets[index_bucket_count] = std::numeric_limits<std::uintptr_t>::max();
    return result;
}

void free_buffers(Buffers& buffers) noexcept {
    if (buffers.relation_masks) VirtualFree(buffers.relation_masks, 0, MEM_RELEASE);
    if (buffers.resource_states) VirtualFree(buffers.resource_states, 0, MEM_RELEASE);
    if (buffers.metadata) VirtualFree(buffers.metadata, 0, MEM_RELEASE);
    if (buffers.records) VirtualFree(buffers.records, 0, MEM_RELEASE);
    buffers = {};
}

void free_index_table_buffers(IndexTableBuffers& buffers) noexcept {
    if (buffers.nodes) VirtualFree(buffers.nodes, 0, MEM_RELEASE);
    if (buffers.buckets) VirtualFree(buffers.buckets, 0, MEM_RELEASE);
    buffers = {};
}

void free_reserved_allocations() noexcept {
    free_buffers(reserved_buffers);
    for (auto& table : reserved_index_tables) free_index_table_buffers(table);
    next_reserved_index_table = 0;
}

Buffers take_buffers(bool states) noexcept {
    std::lock_guard lock(allocation_mutex);
    // Two renderers are built on the constructor: the first takes the reserved
    // records and metadata, the state owner the reserved states, whichever
    // comes first. Another instance costs an isolated allocation of its own
    // and avoids aliasing records.
    Buffers result{};
    if (reserved_buffers) {
        result.records = std::exchange(reserved_buffers.records, nullptr);
        result.metadata = std::exchange(reserved_buffers.metadata, nullptr);
        result.resource_flags = std::exchange(reserved_buffers.resource_flags, nullptr);
    } else {
        result = allocate_buffers(false);
        if (!result) return {};
    }
    if (!states) return result;
    if (reserved_buffers.has_states()) {
        result.resource_states = std::exchange(reserved_buffers.resource_states, nullptr);
        result.relation_masks = std::exchange(reserved_buffers.relation_masks, nullptr);
        return result;
    }
    const auto fresh = allocate_buffers(true);
    if (!fresh) { free_buffers(result); return {}; }
    result.resource_states = fresh.resource_states;
    result.relation_masks = fresh.relation_masks;
    VirtualFree(fresh.metadata, 0, MEM_RELEASE);
    VirtualFree(fresh.records, 0, MEM_RELEASE);
    return result;
}

IndexTableBuffers take_index_table_buffers() noexcept {
    std::lock_guard lock(allocation_mutex);
    if (next_reserved_index_table < reserved_index_tables.size()) {
        auto& reserved = reserved_index_tables[next_reserved_index_table++];
        const auto result = reserved;
        reserved = {};
        return result;
    }
    return allocate_index_table_buffers();
}

template<class T>
void store_field(void* owner, std::ptrdiff_t offset, T value) noexcept {
    std::memcpy(static_cast<std::byte*>(owner) + offset, &value, sizeof(value));
}

template<class T>
T load_field(void* owner, std::ptrdiff_t offset) noexcept {
    T result{};
    std::memcpy(&result, static_cast<std::byte*>(owner) + offset, sizeof(result));
    return result;
}

[[noreturn]] void allocation_failure() noexcept {
    RaiseFailFastException(nullptr, nullptr, 0);
    std::terminate();
}

void* __fastcall construct_index_table(void* self, void* first, void* second) {
    const auto incoming_error = GetLastError();
    const auto original = original_index_table_constructor.load(std::memory_order_acquire);
    if (!self || !original) allocation_failure();
    SetLastError(incoming_error);
    auto* const result = original(self, first, second);

    // The native constructor leaves an empty 8,193-node table in inline
    // storage. Redirect that empty table before any resource can insert.
    const auto buffers = take_index_table_buffers();
    if (!buffers) allocation_failure();
    auto* const node_end = buffers.nodes + index_node_bytes;
    store_field(self, index_buckets_offset, buffers.buckets);
    store_field(self, index_bucket_count_offset,
        static_cast<std::uint32_t>(index_bucket_count));
    store_field(self, index_free_list_offset, static_cast<std::byte*>(nullptr));
    store_field(self, index_node_cursor_offset, buffers.nodes);
    store_field(self, index_node_end_offset, node_end);
    store_field(self, index_node_stride_offset, static_cast<std::size_t>(index_node_size));
    return result;
}

void* __fastcall construct_native_renderer(void* self, void* configuration) {
    const auto incoming_error = GetLastError();
    // (The hook is jumped to, so this returns where the game's call does.)
    const auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    const bool states = caller == state_owner_return.load(std::memory_order_acquire);
    const auto buffers = take_buffers(states);
    const auto original = original_constructor.load(std::memory_order_acquire);
    if (!self || !buffers || (states && !buffers.has_states()) || !original) allocation_failure();
    logging::log(logging::Level::info, logging::Channel::graphics,
        "Render-resource pool: renderer built from Skate.exe+{:#x}, {}.", caller - installed_base,
        states ? "with the enlarged resource states" : "without resource states (it has none)");

    auto* const record_end = buffers.records + record_bytes;
    auto* const metadata_end = buffers.metadata + native_render_resource_capacity;
    auto* const relation_mask_begin = reinterpret_cast<std::byte*>(buffers.relation_masks);

    // The patched constructor loads its initial vector pointer from +0x90,
    // constructs the native default record there, and advances +0x98 itself.
    store_field(self, vector_begin_offset, buffers.records);
    // Both renderers read the metadata through these pointers (render_resource_pool.h). The other
    // renderer was allocated 0x2daa00 bytes, and they were written 18 MB past its end, into
    // whatever lay there (a crash in store_field when nothing did): it is allocated the state
    // owner's size now (the patch at 0x030c64cc), so they are its own.
    store_field(self, metadata_begin_offset, buffers.metadata);
    store_field(self, metadata_end_offset, metadata_end);
    if (states) {
        store_field(self, resource_state_vector_offset, buffers.resource_states);
        store_field(self, relation_mask_vector_offset, relation_mask_begin);
    }
    SetLastError(incoming_error);
    auto* const result = original(self, configuration);

    // The side-array fields are initialized by later renderer setup on the
    // stock build. Keep the external values authoritative across construction.
    store_field(self, metadata_begin_offset, buffers.metadata);
    store_field(self, metadata_end_offset, metadata_end);
    if (states) state_owner.store(reinterpret_cast<std::uintptr_t>(self), std::memory_order_release);
    if (load_field<std::byte*>(self, vector_begin_offset) != buffers.records ||
        load_field<std::byte*>(self, vector_capacity_offset) != record_end ||
        load_field<std::byte*>(self, vector_end_offset) < buffers.records ||
        load_field<std::byte*>(self, vector_end_offset) > record_end)
        allocation_failure();
    return result;
}

void fill_prio_max(std::byte* base, std::size_t count) noexcept {
    auto* dst = reinterpret_cast<std::uint32_t*>(base);
    std::fill(dst, dst + count, 0x7f7fffffu);
}

void* __fastcall prio_scratch_alloc_hook(void* alloc) {
    const auto incoming_error = GetLastError();
    const auto original = original_prio_scratch_alloc.load(std::memory_order_acquire);
    if (!original) allocation_failure();
    SetLastError(incoming_error);
    auto* const result = original(alloc);
    if (!result) return nullptr;
    std::uint32_t scratch_ptr_offset = 0x50080;
    std::uint32_t patched_offset{};
    if (matches(installed_base + contract::prio_scratch_store_rva, contract::prio_scratch_store_opcode) &&
        read_memory(reinterpret_cast<const void*>(
                installed_base + contract::prio_scratch_store_rva + 3),
            &patched_offset, sizeof(patched_offset)) &&
        patched_offset >= 0x50080 && patched_offset <= 0x200000) {
        scratch_ptr_offset = patched_offset;
    }
    auto* const old_scratch = load_field<std::byte*>(result, scratch_ptr_offset);
    if (!old_scratch) return result;
    std::byte* enlarged{};
    std::size_t slot_index{};
    {
        std::lock_guard lock(allocation_mutex);
        const auto count = enlarged_prio_scratch_count.load(std::memory_order_relaxed);
        if (count >= max_enlarged_prio_scratches) {
            logging::log(logging::Level::warning, logging::Channel::graphics,
                "Render-resource pool: enlarged meshStreamPrio scratch table full ({}); keeping stock scratch.",
                max_enlarged_prio_scratches);
            return result;
        }
        enlarged = static_cast<std::byte*>(VirtualAlloc(
            nullptr, enlarged_prio_scratch_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        if (!enlarged) allocation_failure();
        std::memcpy(enlarged + prio_control_offset, old_scratch + prio_control_offset, prio_control_bytes);
        fill_prio_max(enlarged + prio_mesh_arrays_offset, 2 * prio_worker_count * prio_worker_floats);
        slot_index = count;
        enlarged_prio_scratches[count].store(enlarged, std::memory_order_relaxed);
        enlarged_prio_scratch_count.store(count + 1, std::memory_order_release);
    }
    store_field(result, scratch_ptr_offset, enlarged);
    logging::log(logging::Level::info, logging::Channel::graphics,
        "Render-resource pool: enlarged meshStreamPrio scratch #{} (field +{:#x}).",
        slot_index + 1, scratch_ptr_offset);
    return result;
}

void __fastcall prio_schedule_hook(std::byte* p1, void* p2, std::byte* p3) {
    const auto incoming_error = GetLastError();
    const auto original = original_prio_schedule.load(std::memory_order_acquire);
    if (!original) allocation_failure();
    if (p1 && is_enlarged_prio_scratch(p3)) {
        const auto cur = load_field<std::uint32_t>(p1, 0x224);
        const auto total = load_field<std::uint32_t>(p1, 0x228);
        if (cur == 0 || total <= cur) {
            const auto old_mesh = load_field<std::uint32_t>(p3, 0x40050);
            const auto new_mesh = load_field<std::uint32_t>(p1, 0x21c);
            const auto old_grp = load_field<std::uint32_t>(p3, 0x4005c);
            const auto new_grp = load_field<std::uint32_t>(p1, 0x220);
            const auto n_mesh = (std::min)(
                (std::max)(old_mesh, new_mesh),
                static_cast<std::uint32_t>(prio_worker_floats));
            const auto n_grp = (std::min)(
                (std::max)(old_grp, new_grp),
                static_cast<std::uint32_t>(prio_worker_floats));
            for (std::size_t w = 0; w < prio_worker_count; ++w) {
                if (n_mesh) fill_prio_max(p3 + prio_mesh_arrays_offset + w * prio_worker_bytes, n_mesh);
                if (n_grp) fill_prio_max(p3 + prio_group_arrays_offset + w * prio_worker_bytes, n_grp);
            }
            // Zero the old counts so the stock routine skips its 0x8000-stride fill loop.
            store_field(p3, 0x40050, std::uint32_t{0});
            store_field(p3, 0x4005c, std::uint32_t{0});
        }
    }
    SetLastError(incoming_error);
    original(p1, p2, p3);
}

void run_prio_worker(std::byte* p1, std::byte* p2, int worker_idx,
    std::ptrdiff_t limit_off, std::ptrdiff_t cursor_off, std::ptrdiff_t done_off,
    std::uintptr_t body_rva, PrioWorker fallback) {
    if (!is_enlarged_prio_scratch(p2)) {
        fallback(p1, p2, worker_idx);
        return;
    }
    const auto step = load_field<std::int32_t>(p2, 0x40020);
    if (step <= 0) return;
    const auto limit = load_field<std::uint32_t>(p2, limit_off);
    void* dst_mesh{};
    void* dst_grp{};
    if (worker_idx < 0) {
        dst_mesh = load_field<void*>(p1, 0x258);
        dst_grp = load_field<void*>(p1, 0x250);
    } else if (worker_idx >= static_cast<int>(prio_worker_count)) {
        return;
    } else {
        const auto w = static_cast<std::size_t>(worker_idx);
        dst_mesh = p2 + prio_mesh_arrays_offset + w * prio_worker_bytes;
        dst_grp = p2 + prio_group_arrays_offset + w * prio_worker_bytes;
    }
    const auto body = reinterpret_cast<PrioWorkerBody>(installed_base + body_rva);
    auto* const cursor = reinterpret_cast<volatile LONG*>(p2 + cursor_off);
    auto* const done = reinterpret_cast<volatile LONG*>(p2 + done_off);
    for (;;) {
        const auto begin = static_cast<std::uint32_t>(InterlockedExchangeAdd(cursor, step));
        if (begin >= limit) break;
        const auto end64 = static_cast<std::uint64_t>(begin) +
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(step));
        const auto end = end64 > limit ? limit : static_cast<std::uint32_t>(end64);
        body(p1, begin, end, dst_mesh, dst_grp);
        InterlockedExchangeAdd(done, static_cast<LONG>(end - begin));
    }
}

void __fastcall prio_worker_a_hook(std::byte* p1, std::byte* p2, int worker_idx) {
    const auto original = original_prio_worker_a.load(std::memory_order_acquire);
    if (!original) allocation_failure();
    run_prio_worker(p1, p2, worker_idx, 0x40024, 0x40028, 0x4002c,
        contract::prio_worker_a_body_rva, original);
}

void __fastcall prio_worker_b_hook(std::byte* p1, std::byte* p2, int worker_idx) {
    const auto original = original_prio_worker_b.load(std::memory_order_acquire);
    if (!original) allocation_failure();
    run_prio_worker(p1, p2, worker_idx, 0x40030, 0x40034, 0x40038,
        contract::prio_worker_b_body_rva, original);
}

void __fastcall prio_reduce_hook(std::byte* p1, std::byte* p2) {
    const auto original = original_prio_reduce.load(std::memory_order_acquire);
    if (!original) allocation_failure();
    if (!is_enlarged_prio_scratch(p2)) {
        original(p1, p2);
        return;
    }
    const auto step = load_field<std::int32_t>(p2, 0x40020);
    if (step <= 0) return;
    const auto workers = std::clamp(load_field<std::int32_t>(p2, 0x4001c),
        0, static_cast<std::int32_t>(prio_worker_count));
    const auto reduce_array = [&](std::ptrdiff_t dst_ptr_off, std::size_t src_base_off,
        std::ptrdiff_t limit_off, std::ptrdiff_t cursor_off, std::ptrdiff_t done_off) {
        const auto limit = (std::min)(
            load_field<std::uint32_t>(p2, limit_off),
            static_cast<std::uint32_t>(prio_worker_floats));
        auto* const dst = load_field<float*>(p1, dst_ptr_off);
        if (!dst || !limit) return;
        auto* const cursor = reinterpret_cast<volatile LONG*>(p2 + cursor_off);
        for (;;) {
            const auto begin = static_cast<std::uint32_t>(InterlockedExchangeAdd(cursor, step));
            if (begin >= limit) break;
            const auto end64 = static_cast<std::uint64_t>(begin) +
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(step));
            const auto end = end64 > limit ? limit : static_cast<std::uint32_t>(end64);
            for (std::int32_t w = 0; w < workers; ++w) {
                const auto* const src = reinterpret_cast<const float*>(
                    p2 + src_base_off + static_cast<std::size_t>(w) * prio_worker_bytes);
                for (std::uint32_t i = begin; i < end; ++i)
                    dst[i] = _mm_cvtss_f32(_mm_min_ss(_mm_set_ss(src[i]), _mm_set_ss(dst[i])));
            }
            if (done_off) {
                InterlockedExchangeAdd(
                    reinterpret_cast<volatile LONG*>(p2 + done_off),
                    static_cast<LONG>(end - begin));
            }
        }
    };
    reduce_array(0x258, prio_mesh_arrays_offset, 0x40050, 0x40054, 0x40058);
    reduce_array(0x250, prio_group_arrays_offset, 0x4005c, 0x40060, 0);
}

constexpr std::size_t resource_flag_stub_page_bytes = 0x1000;
constexpr std::size_t priority_stub_offset = 0x00;
constexpr std::size_t visibility_stub_offset = 0x40;
constexpr std::size_t lod_entries_mesh_stub_offset = 0x80;
constexpr std::size_t lod_entries_other_stub_offset = 0xc0;
constexpr std::size_t needed_bitset_init_stub_offset = 0x100;
constexpr std::size_t needed_bitset_reload_stub_offset = 0x140;
constexpr std::size_t lod_entries_phase1_stub_offset = 0x180;
constexpr std::size_t lod_entries_phase2_stub_offset = 0x1c0;
constexpr std::size_t needed_bitset_test_stub_offset = 0x200;
constexpr std::size_t needed_bitset_set2_stub_offset = 0x240;

struct RedirectSite {
    const char* name;
    std::uintptr_t rva;
    std::size_t stub_offset;
    std::span<const std::uint8_t> expected;
    std::span<const std::uint8_t> prefix;
};

constexpr std::array<RedirectSite, 10> redirect_sites{{
    {"render-resource priority flag read", contract::resource_flags_priority_rva,
        priority_stub_offset, contract::resource_flags_read_priority, contract::priority_stub_prefix},
    {"render-resource visibility flag read", contract::resource_flags_visibility_rva,
        visibility_stub_offset, contract::resource_flags_read_visibility, contract::visibility_stub_prefix},
    {"mesh-streaming lod entries (mesh)", contract::lod_entries_mesh_rva,
        lod_entries_mesh_stub_offset, contract::lod_entries_mesh_expected, contract::lod_entries_mesh_stub_prefix},
    {"mesh-streaming lod entries (other)", contract::lod_entries_other_rva,
        lod_entries_other_stub_offset, contract::lod_entries_other_expected, contract::lod_entries_other_stub_prefix},
    {"mesh-streaming needed bitset init", contract::needed_bitset_init_rva,
        needed_bitset_init_stub_offset, contract::needed_bitset_init_expected, contract::needed_bitset_init_stub_prefix},
    {"mesh-streaming needed bitset reload", contract::needed_bitset_reload_rva,
        needed_bitset_reload_stub_offset, contract::needed_bitset_reload_expected, contract::needed_bitset_init_stub_prefix},
    {"mesh-streaming lod entries phase 1", contract::lod_entries_phase1_rva,
        lod_entries_phase1_stub_offset, contract::lod_entries_phase1_expected, contract::lod_entries_phase1_stub_prefix},
    {"mesh-streaming lod entries phase 2", contract::lod_entries_phase2_rva,
        lod_entries_phase2_stub_offset, contract::lod_entries_phase2_expected, contract::lod_entries_phase2_stub_prefix},
    {"mesh-streaming needed bitset test", contract::needed_bitset_test_rva,
        needed_bitset_test_stub_offset, contract::needed_bitset_test_expected, contract::needed_bitset_test_stub_prefix},
    {"mesh-streaming needed bitset set2", contract::needed_bitset_set2_rva,
        needed_bitset_set2_stub_offset, contract::needed_bitset_set2_expected, contract::needed_bitset_set2_stub_prefix},
}};

bool write_stub(std::byte* destination, std::span<const std::uint8_t> prefix,
    std::uintptr_t return_address) noexcept {
    if (prefix.size() + 5 > 0x40) return false;
    std::array<std::uint8_t, 0x40> bytes{};
    std::memcpy(bytes.data(), prefix.data(), prefix.size());
    // The moved instructions, then jmp back to the game after them.
    const auto jump = reinterpret_cast<std::uintptr_t>(destination) + prefix.size();
    if (!code_jump_bytes(jump, return_address, std::span{bytes}.subspan(prefix.size(), 5))) return false;
    std::memcpy(destination, bytes.data(), prefix.size() + 5);
    return true;
}

bool prepare_resource_flag_stubs(std::uintptr_t base) noexcept {
    resource_flag_stubs = static_cast<std::byte*>(
        memory::allocate_near_image(base, supported_build::game_image_size, resource_flag_stub_page_bytes));
    if (!resource_flag_stubs) return false;
    std::memset(resource_flag_stubs, 0xcc, resource_flag_stub_page_bytes);
    for (const auto& site : redirect_sites) {
        if (!write_stub(resource_flag_stubs + site.stub_offset, site.prefix,
                base + site.rva + site.expected.size())) {
            VirtualFree(resource_flag_stubs, 0, MEM_RELEASE);
            resource_flag_stubs = nullptr;
            return false;
        }
    }
    DWORD previous{};
    if (!VirtualProtect(resource_flag_stubs, resource_flag_stub_page_bytes,
            PAGE_EXECUTE_READ, &previous) ||
        !FlushInstructionCache(GetCurrentProcess(), resource_flag_stubs,
            resource_flag_stub_page_bytes)) {
        VirtualFree(resource_flag_stubs, 0, MEM_RELEASE);
        resource_flag_stubs = nullptr;
        return false;
    }
    return true;
}

// jmp stub, then NOPs over the rest of the replaced read; read back once written.
bool install_generated_jump(const char* name, std::uintptr_t address, std::byte* stub,
    std::span<const std::uint8_t> expected) noexcept {
    if (expected.size() > 32) return false;
    std::array<std::uint8_t, 32> replacement{};
    const auto slice = std::span{replacement}.first(expected.size());
    const auto destination = reinterpret_cast<std::uintptr_t>(stub);
    return code_jump_bytes(address, destination, slice) &&
        patch_code_jump(name, address, expected, destination) == HookOk && matches(address, slice);
}

bool install_resource_flag_access_redirects(std::uintptr_t base, std::size_t& applied) noexcept {
    applied = 0;
    for (const auto& site : redirect_sites) {
        if (!install_generated_jump(site.name, base + site.rva,
                resource_flag_stubs + site.stub_offset, site.expected)) return false;
        ++applied;
    }
    return true;
}

void restore_resource_flag_access_redirects(std::uintptr_t base, std::size_t count) noexcept {
    while (count) {
        --count;
        const auto& site = redirect_sites[count];
        (void)patch_code_restore(base + site.rva, site.expected);
    }
}

void free_resource_flag_stubs() noexcept {
    if (resource_flag_stubs) VirtualFree(resource_flag_stubs, 0, MEM_RELEASE);
    resource_flag_stubs = nullptr;
}

void restore_patches(std::uintptr_t base, std::size_t count) noexcept {
    while (count) {
        --count;
        const auto& patch = contract::patches[count];
        (void)patch_code_restore(base + patch.rva, patch.expected);
    }
}
} // namespace

void report_native_render_resources() noexcept {
    const auto owner = state_owner.load(std::memory_order_acquire);
    std::uintptr_t begin{}, end{};
    if (!owner || !memory::peek(owner + vector_begin_offset, begin) || !memory::peek(owner + vector_end_offset, end) ||
        end < begin || end > begin + record_bytes)
        return;
    const auto used = (end - begin) / native_render_resource_record_size;
    static std::size_t said{};
    static bool warned{}, full{};
    // (A new high, in steps of 1/32: how close a level came is worth having in a log.)
    if (used < said + native_render_resource_capacity / 32 && !(used >= native_render_resource_capacity && !full)) return;
    said = used;
    const auto percent = used * 100 / native_render_resource_capacity;
    if (used >= native_render_resource_capacity) {
        full = true;
        logging::log(logging::Level::error, logging::Channel::graphics,
            "Render-resource pool: all {} records are taken; the level needs more than the game can address.", used);
    } else if (percent >= 90 && !warned) {
        warned = true;
        logging::log(logging::Level::warning, logging::Channel::graphics, "Render-resource pool: {} of {} records taken ({}%).", used,
            native_render_resource_capacity, percent);
    } else {
        logging::log(logging::Level::info, logging::Channel::graphics, "Render-resource pool: {} of {} records taken ({}%).", used,
            native_render_resource_capacity, percent);
    }
}

bool start_native_render_resource_pool(std::uintptr_t base, std::string& error) {
    std::lock_guard lock(install_mutex);
    error.clear();
    if (installed_base) {
        if (installed_base == base) return true;
        error = "Native render-resource pool support is already installed on another image";
        return false;
    }
    if (!validate_contract(base)) {
        error = "Native render-resource pool contract does not match the supported game";
        return false;
    }

    {
        std::lock_guard allocation_lock(allocation_mutex);
        reserved_buffers = allocate_buffers(true);
        for (auto& table : reserved_index_tables) table = allocate_index_table_buffers();
        next_reserved_index_table = 0;
        if (!reserved_buffers || !reserved_index_tables[0] || !reserved_index_tables[1]) {
            free_reserved_allocations();
            error = "Cannot reserve the enlarged native render-resource pools (Windows error " +
                std::to_string(GetLastError()) + ")";
            return false;
        }
    }
    if (!prepare_resource_flag_stubs(base)) {
        std::lock_guard allocation_lock(allocation_mutex);
        free_reserved_allocations();
        error = "Cannot reserve nearby executable redirects for native resource flags";
        return false;
    }

    auto* const target = reinterpret_cast<void*>(base + contract::constructor_rva);
    auto* const index_target = reinterpret_cast<void*>(base + contract::index_table_constructor_rva);
    auto* const prio_alloc_target = reinterpret_cast<void*>(base + contract::prio_scratch_alloc_rva);
    auto* const prio_sched_target = reinterpret_cast<void*>(base + contract::prio_schedule_rva);
    auto* const prio_wa_target = reinterpret_cast<void*>(base + contract::prio_worker_a_rva);
    auto* const prio_wb_target = reinterpret_cast<void*>(base + contract::prio_worker_b_rva);
    auto* const prio_reduce_target = reinterpret_cast<void*>(base + contract::prio_reduce_rva);

    NativeConstructor original{};
    IndexTableConstructor original_index{};
    PrioScratchAlloc orig_prio_alloc{};
    PrioSchedule orig_prio_sched{};
    PrioWorker orig_prio_wa{};
    PrioWorker orig_prio_wb{};
    PrioReduce orig_prio_reduce{};

    struct HookDesc {
        const char* label;
        void* target;
        void* detour;
        void** original_out;
    };
    const std::array<HookDesc, 7> hook_descs{{
        {"native render-resource constructor", target, reinterpret_cast<void*>(&construct_native_renderer), reinterpret_cast<void**>(&original)},
        {"native resource-index table", index_target, reinterpret_cast<void*>(&construct_index_table), reinterpret_cast<void**>(&original_index)},
        {"meshStreamPrio scratch allocator", prio_alloc_target, reinterpret_cast<void*>(&prio_scratch_alloc_hook), reinterpret_cast<void**>(&orig_prio_alloc)},
        {"meshStreamPrio scheduler", prio_sched_target, reinterpret_cast<void*>(&prio_schedule_hook), reinterpret_cast<void**>(&orig_prio_sched)},
        {"meshStreamPrio worker A", prio_wa_target, reinterpret_cast<void*>(&prio_worker_a_hook), reinterpret_cast<void**>(&orig_prio_wa)},
        {"meshStreamPrio worker B", prio_wb_target, reinterpret_cast<void*>(&prio_worker_b_hook), reinterpret_cast<void**>(&orig_prio_wb)},
        {"meshStreamPrio reducer", prio_reduce_target, reinterpret_cast<void*>(&prio_reduce_hook), reinterpret_cast<void**>(&orig_prio_reduce)},
    }};

    std::size_t hooks_prepared{};
    auto remove_prepared_hooks = [&]() noexcept {
        while (hooks_prepared) {
            --hooks_prepared;
            (void)hook_remove(hook_descs[hooks_prepared].target);
        }
    };
    for (const auto& h : hook_descs) {
        const auto status = hook_prepare(h.target, h.detour, h.original_out);
        if (status != HookOk || !*h.original_out) {
            if (status == HookOk) (void)hook_remove(h.target);
            remove_prepared_hooks();
            std::lock_guard allocation_lock(allocation_mutex);
            free_reserved_allocations();
            free_resource_flag_stubs();
            error = std::string("Cannot create ") + h.label +
                " hook (Detours hook service status " + std::to_string(status) + ")";
            return false;
        }
        ++hooks_prepared;
    }

    std::size_t applied{};
    for (const auto& patch : contract::patches) {
        const auto written = patch_code("render-resource pool instruction", base + patch.rva, patch.expected,
            patch.replacement);
        if (written != HookOk || !matches(base + patch.rva, patch.replacement)) {
            // A refused patch wrote nothing, so only the ones before it are put back.
            restore_patches(base, applied + (written == HookBytesDiffer ? 0 : 1));
            remove_prepared_hooks();
            std::lock_guard allocation_lock(allocation_mutex);
            free_reserved_allocations();
            free_resource_flag_stubs();
            error = "Cannot install native render-resource pool instruction redirects";
            return false;
        }
        ++applied;
    }

    std::size_t generated_applied{};
    if (!install_resource_flag_access_redirects(base, generated_applied)) {
        restore_resource_flag_access_redirects(base, generated_applied);
        restore_patches(base, applied);
        remove_prepared_hooks();
        std::lock_guard allocation_lock(allocation_mutex);
        free_reserved_allocations();
        free_resource_flag_stubs();
        error = "Cannot install native per-resource flag access redirects";
        return false;
    }

    installed_base = base;
    state_owner_return.store(base + contract::state_owner_call_rva + 5, std::memory_order_release);
    original_constructor.store(original, std::memory_order_release);
    original_index_table_constructor.store(original_index, std::memory_order_release);
    original_prio_scratch_alloc.store(orig_prio_alloc, std::memory_order_release);
    original_prio_schedule.store(orig_prio_sched, std::memory_order_release);
    original_prio_worker_a.store(orig_prio_wa, std::memory_order_release);
    original_prio_worker_b.store(orig_prio_wb, std::memory_order_release);
    original_prio_reduce.store(orig_prio_reduce, std::memory_order_release);

    HookStatus queue_status = HookOk;
    for (const auto& h : hook_descs) {
        queue_status = hook_queue_enable(h.target);
        if (queue_status != HookOk) break;
    }
    const auto enabled = queue_status == HookOk ? hook_apply_queued() : queue_status;
    if (enabled != HookOk) {
        installed_base = 0;
        original_constructor.store(nullptr, std::memory_order_release);
        original_index_table_constructor.store(nullptr, std::memory_order_release);
        original_prio_scratch_alloc.store(nullptr, std::memory_order_release);
        original_prio_schedule.store(nullptr, std::memory_order_release);
        original_prio_worker_a.store(nullptr, std::memory_order_release);
        original_prio_worker_b.store(nullptr, std::memory_order_release);
        original_prio_reduce.store(nullptr, std::memory_order_release);
        restore_resource_flag_access_redirects(base, generated_applied);
        restore_patches(base, applied);
        remove_prepared_hooks();
        std::lock_guard allocation_lock(allocation_mutex);
        free_reserved_allocations();
        free_resource_flag_stubs();
        error = "Cannot enable native render-resource constructor hooks (Detours hook service status " +
            std::to_string(enabled) + ")";
        return false;
    }

    return true;
}
} // namespace dingosdk
