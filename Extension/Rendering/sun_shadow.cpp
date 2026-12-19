#include "sun_shadow.h"
#include "picture_copy.h"
#include "world_views.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/sun_shadow.h"
#include <Windows.h>
#include <array>
#include <atomic>
#include <bit>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace dingosdk::sun_shadow {
namespace {
namespace build = addr::sun_shadow;
using Microsoft::WRL::ComPtr;
using Run = void (*)(std::uintptr_t pass, std::uintptr_t context, void* list);

constexpr std::uint64_t known_ms = 1000;    // a texture is the passes' for this long after one last wrote it
constexpr std::uint64_t fresh_ms = 500;     // a copy older than this is no picture
constexpr std::uint64_t retry_ms = 5000;    // a copy that could not be made is tried again after this
constexpr std::uint64_t kept_presents = 8;  // (as world_views.cpp's)
constexpr std::uint64_t asked_ms = 1000;    // nothing is copied once no shader has asked for the picture for this long
constexpr std::uint64_t no_present = ~std::uint64_t{0};
constexpr unsigned most_said = 12;

// A texture one of the passes writes: told by its address alone, which is only ever compared.
struct Known {
    std::atomic<std::uintptr_t> resource{};
    std::atomic<std::uint64_t> at{};
};
struct Old {
    ComPtr<ID3D12Resource> resource;
    std::uint64_t after{};
};
struct State {
    std::atomic<bool> wanted{}, hooked{};
    std::uintptr_t base{};
    std::array<std::atomic<Run>, build::passes.size()> originals{};
    std::array<Known, 8> known; // (two or three of each view's in a frame)
    std::atomic<unsigned> said{};
    std::array<std::atomic<bool>, build::passes.size()> unknown_said{}; // (once for each pass)
    std::atomic<std::uint64_t> presents{};
    std::atomic<bool> keeping{};
    std::atomic<std::uint64_t> size{}; // the scene's, as last asked for (size_of), 0 before that
    std::atomic<std::uint64_t> asked{}; // when that was
    std::mutex mutex; // over the rest
    std::set<std::string, std::less<>> owners;
    bool started{};
    ComPtr<ID3D12Resource> copy;
    std::uint64_t generation{}, copied{}, retry_at{};
    std::uint64_t first_present{no_present}; // how many presents there had been when the copy was first recorded
    std::vector<Old> old;
};
State& state() {
    static auto* s = new State; // (the game's threads call in until the end)
    return *s;
}

constexpr std::uint64_t size_of(std::uint64_t width, std::uint32_t height) noexcept { return width << 32 | height; }

void keep_a_while(State& s, ComPtr<ID3D12Resource>& resource) {
    if (resource) {
        s.old.push_back({std::move(resource), s.presents.load(std::memory_order_relaxed) + kept_presents});
        s.keeping.store(true, std::memory_order_relaxed);
    }
    resource.Reset();
}

// The texture a handle of a pass's stands for in this frame, as the game's own look-up finds it, or 0.
std::uintptr_t texture_of(std::uintptr_t context, std::uint16_t place) noexcept {
    std::uintptr_t table{}, records{}, texture{}, second{}, block{};
    if (!memory::peek(context + build::context_table, table) || !table || !memory::peek(table + build::table_records, records) || !records) return 0;
    const auto record = records + std::size_t{place} * build::record_size;
    if (!memory::peek(record + build::record_given, texture)) return 0;
    if (texture) return texture;
    std::int32_t kind{}, number{};
    if (!memory::peek(record + build::record_kind, kind) || kind != build::kind_texture || !memory::peek(record + build::record_texture, texture)) return 0;
    if (texture) return texture;
    if (!memory::peek(table + build::table_second, second) || !second || !memory::peek(record + build::record_number, number) || number < 0) return 0;
    const auto at = static_cast<std::uint64_t>(number) + build::second_first;
    const auto top = static_cast<unsigned>(std::bit_width(at)) - 1;
    const auto which = top - static_cast<unsigned>(std::bit_width(build::second_first) - 1);
    if (!memory::peek(second + build::second_blocks + which * sizeof(block), block) || !block) return 0;
    return memory::peek(block + (at - (std::uint64_t{1} << top)) * build::second_entry, texture) ? texture : 0;
}
// The Direct3D resource of a texture of the renderer's, or 0.
std::uintptr_t native_of(State& s, std::uintptr_t texture) noexcept {
    std::uintptr_t vtable{}, resource{}, native{};
    if (!memory::peek(texture, vtable)) return 0;
    for (const auto& kind : build::textures) {
        if (vtable != s.base + kind.vtable) continue;
        std::uintptr_t resource_vtable{};
        if (!memory::peek(texture + kind.resource, resource) || !resource || !memory::peek(resource, resource_vtable) ||
            resource_vtable != s.base + build::resource_vtable || !memory::peek(resource + build::resource_native, native))
            return 0;
        return native;
    }
    return 0;
}
void know(State& s, std::uintptr_t resource, std::uint64_t now) noexcept {
    Known* oldest = &s.known[0];
    for (auto& one : s.known) {
        if (one.resource.load(std::memory_order_relaxed) == resource) return one.at.store(now, std::memory_order_release);
        if (one.at.load(std::memory_order_relaxed) < oldest->at.load(std::memory_order_relaxed)) oldest = &one;
    }
    oldest->resource.store(resource, std::memory_order_relaxed);
    oldest->at.store(now, std::memory_order_release);
}
bool knows(const State& s, const void* resource, std::uint64_t now) noexcept {
    for (const auto& one : s.known)
        if (const auto at = one.at.load(std::memory_order_acquire); at && now < at + known_ms && one.resource.load(std::memory_order_relaxed) == reinterpret_cast<std::uintptr_t>(resource))
            return true;
    return false;
}

// A pass about to run: the texture it writes is learnt. (Its drawing goes into a list of the game's own first, and from
// there into Direct3D's after this: so the texture is known when its barriers come.)
void about_to_run(State& s, std::size_t which, std::uintptr_t pass, std::uintptr_t context) noexcept {
    if (!s.wanted.load(std::memory_order_relaxed)) return;
    std::array<std::uint16_t, 3> handle{};
    if (!memory::peek(pass + build::passes[which].output, handle) || handle[0] == build::no_handle) return;
    const auto texture = texture_of(context, handle[2]);
    const auto native = texture ? native_of(s, texture) : 0;
    if (native) return know(s, native, GetTickCount64());
    if (!s.unknown_said[which].exchange(true, std::memory_order_relaxed)) {
        std::uintptr_t vtable{};
        if (texture) (void)memory::peek(texture, vtable);
        logging::printf(logging::Level::warning, logging::Channel::graphics, "Sun shadows: the picture of the pass \"%s\" was not found (%s, table 0x%llx).",
                        build::passes[which].name, texture ? "a texture not known" : "no texture", static_cast<unsigned long long>(vtable ? vtable - s.base : 0));
    }
}
template <std::size_t Which>
void run_hook(std::uintptr_t pass, std::uintptr_t context, void* list) {
    auto& s = state();
    about_to_run(s, Which, pass, context);
    s.originals[Which].load(std::memory_order_acquire)(pass, context, list);
}
template <std::size_t... Which>
constexpr std::array<Run, sizeof...(Which)> hooks_of(std::index_sequence<Which...>) { return {&run_hook<Which>...}; }
constexpr auto run_hooks = hooks_of(std::make_index_sequence<build::passes.size()>{});

// The passes hooked, all or none: the game is running, so in a batch.
bool start(State& s, std::uintptr_t base) {
    for (const auto& pass : build::passes) {
        std::array<unsigned char, 32> actual{};
        if (memory::peek(base + pass.run.rva, actual) && actual == pass.run.bytes) continue;
        logging::log(logging::Level::warning, logging::Channel::graphics, "Sun shadows: this game's pass \"{}\" is not the one this was made for.", pass.name);
        return false;
    }
    s.base = base;
    const auto target_of = [base](std::size_t which) { return reinterpret_cast<void*>(base + build::passes[which].run.rva); };
    HookStatus status = HookOk;
    std::size_t done = 0;
    {
        HookBatch batch;
        for (; done < build::passes.size(); ++done) {
            void* const target = target_of(done);
            void* original{};
            status = hook_prepare(target, reinterpret_cast<void*>(run_hooks[done]), &original);
            if (status == HookOk && !original) status = HookUnsupportedFunction;
            if (status != HookOk) break;
            s.originals[done].store(reinterpret_cast<Run>(original), std::memory_order_release); // published before the hook is on
            if ((status = hook_enable(target)) == HookOk) continue;
            (void)hook_remove(target);
            break;
        }
        if (status != HookOk)
            for (std::size_t i = 0; i < done; ++i) (void)hook_remove(target_of(i));
    }
    // (In a batch they are only put down to be attached: whether they were is told by asking again.)
    for (std::size_t i = 0; i < done && status == HookOk; ++i) status = hook_enable(target_of(i));
    if (status == HookOk) return true;
    for (std::size_t i = 0; i < done; ++i) (void)hook_remove(target_of(i)); // (one taken off already is not found)
    logging::log(logging::Level::warning, logging::Channel::graphics, "Sun shadows: hooking the game's passes failed ({}).", hook_status_string(status));
    return false;
}

// The format a copy of the picture is read as: none for what is no such picture.
DXGI_FORMAT read_format(DXGI_FORMAT format) noexcept {
    switch (format) {
    case DXGI_FORMAT_R8_TYPELESS:
    case DXGI_FORMAT_R8_UNORM: return DXGI_FORMAT_R8_UNORM;
    case DXGI_FORMAT_R8G8_TYPELESS:
    case DXGI_FORMAT_R8G8_UNORM: return DXGI_FORMAT_R8G8_UNORM;
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R16_UNORM: return DXGI_FORMAT_R16_UNORM;
    case DXGI_FORMAT_R16_FLOAT: return DXGI_FORMAT_R16_FLOAT;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

void on_written(State& s, ID3D12GraphicsCommandList* list, const D3D12_RESOURCE_TRANSITION_BARRIER& b, BarrierFn original, std::uint64_t now) {
    auto* const resource = b.pResource;
    const auto desc = resource->GetDesc();
    if (size_of(desc.Width, desc.Height) != s.size.load(std::memory_order_relaxed)) return; // (another view's)
    if (now >= s.asked.load(std::memory_order_relaxed) + asked_ms) return;                  // (the shaders rest)
    if (world_views::sized(desc.Width, desc.Height)) return; // (a world view's own)
    const bool ours_to_copy = list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT && desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                              desc.DepthOrArraySize == 1 && desc.MipLevels == 1 && desc.SampleDesc.Count == 1 && read_format(desc.Format) != DXGI_FORMAT_UNKNOWN;
    if (s.said.load(std::memory_order_relaxed) < most_said && s.said.fetch_add(1, std::memory_order_relaxed) < most_said)
        logging::printf(logging::Level::info, logging::Channel::graphics,
                        "Sun shadows: %s from %p (%llux%u, format %d, flags 0x%x, state 0x%x to 0x%x, list type %d), present %llu, on thread %lu.",
                        ours_to_copy ? "copied" : "not copied", static_cast<void*>(resource), static_cast<unsigned long long>(desc.Width), desc.Height,
                        static_cast<int>(desc.Format), static_cast<unsigned>(desc.Flags), static_cast<unsigned>(b.StateBefore),
                        static_cast<unsigned>(b.StateAfter), static_cast<int>(list->GetType()),
                        static_cast<unsigned long long>(s.presents.load(std::memory_order_relaxed)), GetCurrentThreadId());
    if (!ours_to_copy) return;
    std::unique_lock lock(s.mutex);
    if (s.copy) {
        const auto ours = s.copy->GetDesc();
        if (ours.Width != desc.Width || ours.Height != desc.Height || ours.Format != desc.Format || !picture_copy::same_device(s.copy.Get(), resource)) {
            keep_a_while(s, s.copy);
            s.first_present = no_present;
        }
    }
    if (!s.copy) {
        if (now < s.retry_at) return;
        // (Made with the lock let go: the driver takes its time.)
        lock.unlock();
        ComPtr<ID3D12Device> device;
        if (FAILED(resource->GetDevice(IID_PPV_ARGS(&device))) || !device) return;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC copy{};
        copy.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        copy.Width = desc.Width;
        copy.Height = desc.Height;
        copy.DepthOrArraySize = 1;
        copy.MipLevels = 1;
        copy.Format = desc.Format;
        copy.SampleDesc.Count = 1;
        ComPtr<ID3D12Resource> made;
        const bool failed = FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &copy, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                                   nullptr, IID_PPV_ARGS(&made)));
        lock.lock();
        if (s.copy || !s.wanted.load(std::memory_order_relaxed)) return keep_a_while(s, made);
        if (failed) {
            s.retry_at = now + retry_ms;
            return;
        }
        s.copy = std::move(made);
        ++s.generation;
        s.first_present = no_present;
    }
    picture_copy::record(list, original, resource, b.Subresource, b.StateBefore, s.copy.Get());
    if (s.first_present == no_present) s.first_present = s.presents.load(std::memory_order_relaxed);
    s.copied = now;
}
}

void want(std::string_view owner, bool on) noexcept {
    try {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        if (on) {
            if (!s.owners.contains(owner)) s.owners.emplace(owner);
        } else if (const auto found = s.owners.find(owner); found != s.owners.end()) {
            s.owners.erase(found);
        }
        s.wanted.store(!s.owners.empty(), std::memory_order_relaxed);
        if (s.owners.empty()) {
            keep_a_while(s, s.copy);
            s.first_present = no_present;
        }
    } catch (...) { /* (the shader is drawn without it) */ }
}

void tick(std::uintptr_t base) noexcept {
    try {
        auto& s = state();
        if (!base || !s.wanted.load(std::memory_order_relaxed) || s.hooked.load(std::memory_order_relaxed)) return;
        {
            std::lock_guard lock(s.mutex);
            if (s.started) return;
            s.started = true;
        }
        if (start(s, base)) s.hooked.store(true, std::memory_order_release);
    } catch (...) { /* (as above) */ }
}

bool picture(Picture& out, std::uint32_t width, std::uint32_t height) noexcept {
    try {
        auto& s = state();
        s.size.store(size_of(width, height), std::memory_order_relaxed);
        if (!on()) return false;
        s.asked.store(GetTickCount64(), std::memory_order_relaxed);
        std::lock_guard lock(s.mutex);
        const auto now = GetTickCount64(); // (under the lock: not before the tick of a copy made meanwhile)
        // (Recorded in a frame before this one: until it has run on the GPU the copy is all in shadow.)
        if (!s.copy || s.first_present == no_present || s.presents.load(std::memory_order_relaxed) <= s.first_present || now - s.copied >= fresh_ms) return false;
        const auto desc = s.copy->GetDesc();
        if (desc.Width != width || desc.Height != height) return false;
        out.texture = s.copy;
        out.format = read_format(desc.Format);
        out.generation = s.generation;
        return true;
    } catch (...) {
        return false;
    }
}

bool made(std::uint32_t width, std::uint32_t height) noexcept {
    try {
        if (!on()) return false;
        auto& s = state();
        std::lock_guard lock(s.mutex);
        if (!s.copy || GetTickCount64() - s.copied >= fresh_ms) return false;
        const auto desc = s.copy->GetDesc();
        return desc.Width == width && desc.Height == height;
    } catch (...) {
        return false;
    }
}

bool on() noexcept {
    const auto& s = state();
    return s.wanted.load(std::memory_order_relaxed) && s.hooked.load(std::memory_order_acquire);
}

void presented() noexcept {
    try {
        auto& s = state();
        const auto presents = s.presents.fetch_add(1, std::memory_order_relaxed) + 1;
        if (!s.keeping.load(std::memory_order_relaxed)) return;
        std::vector<Old> done; // (released after the lock is let go)
        std::lock_guard lock(s.mutex);
        for (auto& one : s.old)
            if (one.after <= presents) done.push_back(std::move(one));
        std::erase_if(s.old, [](const Old& one) { return !one.resource; });
        s.keeping.store(!s.old.empty(), std::memory_order_relaxed);
    } catch (...) {}
}

void release() noexcept {
    try {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        keep_a_while(s, s.copy);
        s.first_present = no_present;
        s.retry_at = 0;
    } catch (...) {}
}

void on_barrier(ID3D12GraphicsCommandList* list, const D3D12_RESOURCE_BARRIER& b, BarrierFn original) noexcept {
    if (b.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION || !b.Transition.pResource || !original) return;
    if (b.Flags != D3D12_RESOURCE_BARRIER_FLAG_NONE) return; // (half of a split one leaves it in no state at all)
    const auto before = b.Transition.StateBefore, after = b.Transition.StateAfter;
    if (!(before & picture_copy::writes) || !(after & picture_copy::reads) || (after & picture_copy::writes)) return;
    if (b.Transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES && b.Transition.Subresource != 0) return;
    try {
        auto& s = state();
        const auto now = GetTickCount64();
        if (knows(s, b.Transition.pResource, now)) on_written(s, list, b.Transition, original, now);
    } catch (...) { /* A picture not copied is never worth the game's frame. */ }
}
}
