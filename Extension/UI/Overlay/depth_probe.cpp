#include "overlay_internal.h"
#include "Engine/Core/Log/logging.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

// Research aid for screen captures (`capture depth`), in development
// builds only (DINGOSDK_DEV_TOOLS): where the game keeps its depth while it draws a
// frame, for cutting the board or skater out exactly. Each time a depth buffer the size of the
// screen (or near it) stops being written to over the next two frames (a transition barrier out of
// DEPTH_WRITE), a copy of it is put on that same command list, just before the barrier; a few frames
// later the copies are read back and written to Captures\depth as 16-bit PGM pictures (near
// and far stretched to black and white), with a log of what each was.
//
// Where the depth buffer has a stencil plane, it is copied too and written as stencil-*.pgm pictures, with how many
// pixels hold each value: whether the game marks the skater and the board in it, so that a world shader could
// leave them out exactly (2026-11-30). Only from a barrier of the whole resource: one of the depth plane alone
// leaves the stencil plane in a state the probe does not know.
//
// It sees the barriers through the depth tap's ResourceBarrier hook (depth_tap.cpp).
namespace dingosdk::overlay {
namespace {
using detail::depth_capable;

struct Snapshot {
    Microsoft::WRL::ComPtr<ID3D12Resource> readback;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    Microsoft::WRL::ComPtr<ID3D12Resource> stencil; // the stencil plane's copy, where there is one
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT stencil_layout{};
    D3D12_RESOURCE_DESC desc{};
    D3D12_RESOURCE_STATES after{};
    std::uintptr_t resource{};
    unsigned frame{}, order{};
};
struct Probe {
    std::mutex mutex;
    std::atomic<int> armed{};     // presents left in the window (frames recorded then are probed)
    std::atomic<int> settle{};    // presents to wait after the window before reading back
    std::atomic<bool> requested{};
    std::filesystem::path folder;
    std::uint32_t screen_width{}, screen_height{};
    unsigned frame{}, order{};
    std::vector<Snapshot> snapshots;
    // Readback buffers made when the probe starts, on the overlay's device, each big enough for a
    // screen-sized depth plane: making them in the hook, on the game's list's device, failed.
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> spare;
    UINT64 spare_size{};
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> stencil_spare; // one byte a pixel
    UINT64 stencil_spare_size{};
    unsigned barriers{}, depth_barriers{}, skipped_small{}, skipped_type{};
    std::vector<std::string> notes; // each depth barrier, and why one was not copied (the first few)
    std::vector<std::string> seen; // each depth resource's description, once
};
Probe& probe() { static auto* value = new Probe; return *value; }

// A depth value as 0..1 from a copied row: floats as they are, 24-bit and 16-bit as fractions.
double depth_at(const std::uint8_t* row, std::uint32_t x, DXGI_FORMAT format, std::uint32_t bytes) {
    switch (format) {
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_FLOAT: {
        float v;
        std::memcpy(&v, row + std::size_t{x} * 4, 4);
        return v;
    }
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: {
        std::uint32_t v;
        std::memcpy(&v, row + std::size_t{x} * 4, 4);
        return (v & 0xffffff) / 16777215.0;
    }
    default:
        if (bytes == 2) {
            std::uint16_t v;
            std::memcpy(&v, row + std::size_t{x} * 2, 2);
            return v / 65535.0;
        }
        float v;
        std::memcpy(&v, row + std::size_t{x} * 4, 4);
        return v;
    }
}

// Depth formats with a stencil plane (plane 1, one byte a pixel).
bool has_stencil(DXGI_FORMAT format) {
    return format == DXGI_FORMAT_R32G8X24_TYPELESS || format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT || format == DXGI_FORMAT_R24G8_TYPELESS ||
           format == DXGI_FORMAT_D24_UNORM_S8_UINT;
}

// A stencil copy: how many pixels hold each value, and pictures of it: each value its own grey (in order of value), and
// each bit that is set somewhere but not everywhere white where set; said in the log under the depth's own line.
void write_stencil(std::ofstream& log, const std::filesystem::path& folder, std::size_t i, const Snapshot& snap) {
    const auto w = static_cast<std::uint32_t>(snap.desc.Width), h = snap.desc.Height;
    void* mapped{};
    const D3D12_RANGE range{0, static_cast<SIZE_T>(snap.stencil_layout.Offset + std::uint64_t{snap.stencil_layout.Footprint.RowPitch} * h)};
    if (FAILED(snap.stencil->Map(0, &range, &mapped)) || !mapped) {
        log << std::format("   stencil: could not be read back.\n");
        return;
    }
    const auto* base = static_cast<const std::uint8_t*>(mapped) + snap.stencil_layout.Offset;
    std::vector<std::uint8_t> values(std::size_t{w} * h);
    std::array<std::uint64_t, 256> counts{};
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            const auto v = base[std::size_t{y} * snap.stencil_layout.Footprint.RowPitch + x];
            values[std::size_t{y} * w + x] = v;
            ++counts[v];
        }
    const D3D12_RANGE nothing{};
    snap.stencil->Unmap(0, &nothing);
    // Each value's grey, spread over the values present.
    std::array<std::uint8_t, 256> grey{};
    unsigned present = 0;
    for (const auto c : counts) present += c ? 1 : 0;
    unsigned k = 0;
    std::string listed;
    for (unsigned v = 0; v < 256; ++v) {
        if (!counts[v]) continue;
        grey[v] = static_cast<std::uint8_t>(present > 1 ? k * 255 / (present - 1) : 255);
        listed += std::format(" {:#04x}={} (grey {})", v, counts[v], grey[v]);
        ++k;
    }
    const auto write_picture = [&](const std::string& name, auto shade) {
        std::ofstream picture(folder / name, std::ios::binary | std::ios::trunc);
        picture << "P5\n" << w << " " << h << "\n255\n";
        std::vector<std::uint8_t> row(w);
        for (std::uint32_t y = 0; y < h; ++y) {
            for (std::uint32_t x = 0; x < w; ++x) row[x] = shade(values[std::size_t{y} * w + x]);
            picture.write(reinterpret_cast<const char*>(row.data()), static_cast<std::streamsize>(row.size()));
        }
    };
    const auto name = std::format("stencil-{:02}-frame{}-{}x{}.pgm", i, snap.frame, w, h);
    write_picture(name, [&](std::uint8_t v) { return grey[v]; });
    log << std::format("   stencil {}: {} value(s):{}\n", name, present, listed);
    for (unsigned bit = 0; bit < 8; ++bit) {
        std::uint64_t set = 0;
        for (unsigned v = 0; v < 256; ++v)
            if (v & (1u << bit)) set += counts[v];
        if (set == 0 || set == std::uint64_t{w} * h) continue;
        const auto bit_name = std::format("stencil-{:02}-bit{}.pgm", i, bit);
        write_picture(bit_name, [&](std::uint8_t v) { return static_cast<std::uint8_t>((v & (1u << bit)) ? 255 : 0); });
        log << std::format("   bit {} ({:#04x}) set on {} pixel(s): {}\n", bit, 1u << bit, set, bit_name);
    }
}

void write_snapshots(detail::State& s) {
    auto& p = probe();
    std::vector<Snapshot> snapshots;
    std::vector<std::string> seen, notes;
    unsigned barriers, depth_barriers, too_small, other_list;
    {
        std::lock_guard lock(p.mutex);
        snapshots.swap(p.snapshots);
        seen.swap(p.seen);
        notes.swap(p.notes);
        barriers = p.barriers, depth_barriers = p.depth_barriers, too_small = p.skipped_small, other_list = p.skipped_type;
    }
    std::error_code error;
    std::filesystem::create_directories(p.folder, error);
    std::ofstream log(p.folder / L"depth-probe.txt", std::ios::trunc);
    log << std::format("Screen {}x{}. Barriers seen: {}; out of DEPTH_WRITE on a depth texture: {} ({} too small, {} not on a direct list).\n",
                       p.screen_width, p.screen_height, barriers, depth_barriers, too_small, other_list);
    log << "Depth textures seen:\n";
    for (const auto& line : seen) log << "  " << line << "\n";
    log << "Depth barriers:\n";
    for (const auto& line : notes) log << "  " << line << "\n";
    // The copies are on the game's lists, submitted by now; this makes sure they are done.
    const UINT64 signal = ++s.next_fence;
    const bool done = SUCCEEDED(s.queue->Signal(s.fence.Get(), signal)) && detail::completed(signal, 5000);
    if (!done) log << "The GPU did not finish in time; the pictures may be empty.\n";
    for (std::size_t i = 0; i < snapshots.size(); ++i) {
        const auto& snap = snapshots[i];
        const auto w = static_cast<std::uint32_t>(snap.desc.Width), h = snap.desc.Height;
        const auto format = snap.layout.Footprint.Format;
        const auto bytes = w ? static_cast<std::uint32_t>(snap.layout.Footprint.RowPitch / std::max<std::uint32_t>(w, 1)) : 4;
        void* mapped{};
        const D3D12_RANGE range{0, static_cast<SIZE_T>(snap.layout.Footprint.RowPitch) * h};
        if (FAILED(snap.readback->Map(0, &range, &mapped)) || !mapped) {
            log << std::format("#{}: could not be read back.\n", i);
            continue;
        }
        const auto* base = static_cast<const std::uint8_t*>(mapped) + snap.layout.Offset;
        std::vector<double> values(std::size_t{w} * h);
        double low = 1e30, high = -1e30;
        std::size_t zeros = 0, ones = 0;
        for (std::uint32_t y = 0; y < h; ++y)
            for (std::uint32_t x = 0; x < w; ++x) {
                const auto v = depth_at(base + std::size_t{y} * snap.layout.Footprint.RowPitch, x, format, bytes);
                values[std::size_t{y} * w + x] = v;
                if (v <= 0.0) ++zeros;
                else if (v >= 1.0) ++ones;
                else low = std::min(low, v), high = std::max(high, v);
            }
        const D3D12_RANGE nothing{};
        snap.readback->Unmap(0, &nothing);
        if (high < low) low = 0, high = 1;
        const auto name = std::format("depth-{:02}-frame{}-{}x{}.pgm", i, snap.frame, w, h);
        log << std::format("#{} {}: resource {:#x}, footprint format {}, then state {:#x}, order {}; values {:.6f}..{:.6f}, {} at 0, {} at 1.\n",
                           i, name, snap.resource, static_cast<unsigned>(format), static_cast<unsigned>(snap.after), snap.order, low, high, zeros,
                           ones);
        std::ofstream picture(p.folder / name, std::ios::binary | std::ios::trunc);
        picture << "P5\n" << w << " " << h << "\n65535\n";
        std::vector<std::uint8_t> row(std::size_t{w} * 2);
        for (std::uint32_t y = 0; y < h; ++y) {
            for (std::uint32_t x = 0; x < w; ++x) {
                const auto v = std::clamp((values[std::size_t{y} * w + x] - low) / std::max(high - low, 1e-12), 0.0, 1.0);
                const auto q = static_cast<std::uint16_t>(std::lround(v * 65535));
                row[std::size_t{x} * 2] = static_cast<std::uint8_t>(q >> 8), row[std::size_t{x} * 2 + 1] = static_cast<std::uint8_t>(q);
            }
            picture.write(reinterpret_cast<const char*>(row.data()), static_cast<std::streamsize>(row.size()));
        }
        if (snap.stencil) write_stencil(log, p.folder, i, snap);
    }
    log << std::format("{} picture(s).\n", snapshots.size());
    {
        std::lock_guard lock(p.mutex);
        p.spare.clear();
        p.stencil_spare.clear();
    }
    logging::printf(logging::Level::info, logging::Channel::graphics, "Depth probe: %zu depth picture(s) and depth-probe.txt written.",
                    snapshots.size());
}
} // namespace

void request_depth_probe(const wchar_t* folder) noexcept {
    try {
        auto& p = probe();
        std::lock_guard lock(p.mutex);
        p.folder = folder;
        p.requested.store(true);
    } catch (...) {}
}

namespace detail {
void depth_probe_barrier(ID3D12GraphicsCommandList* list, UINT count, const D3D12_RESOURCE_BARRIER* barriers, ResourceBarrierFn original) {
    auto& p = probe();
    if (p.armed.load(std::memory_order_relaxed) > 0 && list && barriers) {
        try {
            std::lock_guard lock(p.mutex);
            p.barriers += count;
            for (UINT i = 0; i < count; ++i) {
                const auto& b = barriers[i];
                if (b.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION || !b.Transition.pResource) continue;
                if (!(b.Transition.StateBefore & D3D12_RESOURCE_STATE_DEPTH_WRITE)) continue;
                const auto desc = b.Transition.pResource->GetDesc();
                if (!depth_capable(desc)) continue;
                ++p.depth_barriers;
                const auto key = reinterpret_cast<std::uintptr_t>(b.Transition.pResource);
                const auto line = std::format("{:#x} {}x{} format {} mips {} array {} flags {:#x}", key, desc.Width, desc.Height,
                                              static_cast<unsigned>(desc.Format), desc.MipLevels, desc.DepthOrArraySize,
                                              static_cast<unsigned>(desc.Flags));
                if (std::find(p.seen.begin(), p.seen.end(), line) == p.seen.end() && p.seen.size() < 64) p.seen.push_back(line);
                // Only near the screen's size, on a direct list, whole or its first subresource.
                const auto note = [&](const char* what) {
                    if (p.notes.size() < 80)
                        p.notes.push_back(std::format("frame {} {:#x} sub {:#x} {:#x}->{:#x} flags {:#x}: {}", p.frame, key, b.Transition.Subresource,
                                                      static_cast<unsigned>(b.Transition.StateBefore), static_cast<unsigned>(b.Transition.StateAfter),
                                                      static_cast<unsigned>(b.Flags), what));
                };
                if (desc.Width * 3 < std::uint64_t{p.screen_width} || desc.Height * 3 < p.screen_height) { ++p.skipped_small; continue; }
                if (list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) { ++p.skipped_type; continue; }
                // A split barrier's start leaves the buffer as it is until then (copied before it); its
                // end finds it already on its way.
                if (b.Flags & D3D12_RESOURCE_BARRIER_FLAG_END_ONLY) { note("end of a split barrier, not copied"); continue; }
                if (b.Transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES && b.Transition.Subresource != 0) { note("another plane, not copied"); continue; }
                if (desc.DepthOrArraySize > 1) { note("an array (shadow cascades), not copied"); continue; }
                if (std::any_of(p.snapshots.begin(), p.snapshots.end(), [&](const Snapshot& taken) { return taken.resource == key; })) {
                    note("copied already");
                    continue;
                }
                if (p.spare.empty()) { note("no readback buffer left"); continue; }
                Microsoft::WRL::ComPtr<ID3D12Device> device;
                if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) { note("no device"); continue; }
                Snapshot snap;
                UINT rows{};
                UINT64 row_bytes{}, total{};
                device->GetCopyableFootprints(&desc, 0, 1, 0, &snap.layout, &rows, &row_bytes, &total);
                // The runtime turns down the game's depth buffers (flag 0x400, newer than it knows) and
                // says so with a total of all ones: the depth plane is laid out by hand then, four bytes
                // a pixel, rows 256-byte aligned.
                const bool four_byte_depth = desc.Format == DXGI_FORMAT_R32G8X24_TYPELESS || desc.Format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT ||
                                             desc.Format == DXGI_FORMAT_R32_TYPELESS || desc.Format == DXGI_FORMAT_D32_FLOAT ||
                                             desc.Format == DXGI_FORMAT_R24G8_TYPELESS || desc.Format == DXGI_FORMAT_D24_UNORM_S8_UINT;
                if ((total == 0 || total == ~UINT64{0}) && four_byte_depth) {
                    snap.layout = {};
                    snap.layout.Footprint.Format = desc.Format == DXGI_FORMAT_R24G8_TYPELESS || desc.Format == DXGI_FORMAT_D24_UNORM_S8_UINT
                                                       ? DXGI_FORMAT_R24G8_TYPELESS
                                                       : DXGI_FORMAT_R32_TYPELESS;
                    snap.layout.Footprint.Width = static_cast<UINT>(desc.Width);
                    snap.layout.Footprint.Height = desc.Height;
                    snap.layout.Footprint.Depth = 1;
                    snap.layout.Footprint.RowPitch = (static_cast<UINT>(desc.Width) * 4 + 255) / 256 * 256;
                    total = std::uint64_t{snap.layout.Footprint.RowPitch} * desc.Height;
                }
                if (!total || total == ~UINT64{0}) { note("no copyable footprint"); continue; }
                if (total > p.spare_size) {
                    note(std::format("bigger than the readback buffers ({} bytes)", total).c_str());
                    continue;
                }
                snap.readback = std::move(p.spare.back());
                p.spare.pop_back();
                // DEPTH_WRITE -> COPY_SOURCE, the copy, and back, before the game's own barrier.
                D3D12_RESOURCE_BARRIER ours[2]{};
                ours[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                ours[0].Transition.pResource = b.Transition.pResource;
                ours[0].Transition.Subresource = b.Transition.Subresource;
                ours[0].Transition.StateBefore = b.Transition.StateBefore;
                ours[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                ours[1] = ours[0];
                std::swap(ours[1].Transition.StateBefore, ours[1].Transition.StateAfter);
                original(list, 1, &ours[0]);
                D3D12_TEXTURE_COPY_LOCATION to{}, from{};
                to.pResource = snap.readback.Get();
                to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                to.PlacedFootprint = snap.layout;
                from.pResource = b.Transition.pResource;
                from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                from.SubresourceIndex = 0;
                list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
                // The stencil plane (plane 1) as well, while the whole resource is a copy source.
                if (has_stencil(desc.Format)) {
                    if (b.Transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
                        note("stencil not copied: the barrier is the depth plane's alone");
                    } else if (p.stencil_spare.empty()) {
                        note("stencil not copied: no readback buffer left");
                    } else {
                        const UINT plane = std::max<UINT>(desc.MipLevels, 1) * std::max<UINT>(desc.DepthOrArraySize, 1);
                        UINT stencil_rows{};
                        UINT64 stencil_row_bytes{}, stencil_total{};
                        device->GetCopyableFootprints(&desc, plane, 1, 0, &snap.stencil_layout, &stencil_rows, &stencil_row_bytes, &stencil_total);
                        // Turned down as the depth plane is (above): one byte a pixel, rows 256-byte aligned.
                        if (stencil_total == 0 || stencil_total == ~UINT64{0}) {
                            snap.stencil_layout = {};
                            snap.stencil_layout.Footprint.Format = DXGI_FORMAT_R8_TYPELESS;
                            snap.stencil_layout.Footprint.Width = static_cast<UINT>(desc.Width);
                            snap.stencil_layout.Footprint.Height = desc.Height;
                            snap.stencil_layout.Footprint.Depth = 1;
                            snap.stencil_layout.Footprint.RowPitch = (static_cast<UINT>(desc.Width) + 255) / 256 * 256;
                            stencil_total = std::uint64_t{snap.stencil_layout.Footprint.RowPitch} * desc.Height;
                        }
                        snap.stencil_layout.Offset = 0;
                        if (stencil_total > p.stencil_spare_size) {
                            note(std::format("stencil not copied: bigger than its readback buffers ({} bytes)", stencil_total).c_str());
                        } else {
                            snap.stencil = std::move(p.stencil_spare.back());
                            p.stencil_spare.pop_back();
                            D3D12_TEXTURE_COPY_LOCATION stencil_to{}, stencil_from{};
                            stencil_to.pResource = snap.stencil.Get();
                            stencil_to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                            stencil_to.PlacedFootprint = snap.stencil_layout;
                            stencil_from.pResource = b.Transition.pResource;
                            stencil_from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                            stencil_from.SubresourceIndex = plane;
                            list->CopyTextureRegion(&stencil_to, 0, 0, 0, &stencil_from, nullptr);
                            note(std::format("stencil copied (plane subresource {}, footprint format {})", plane,
                                             static_cast<unsigned>(snap.stencil_layout.Footprint.Format))
                                     .c_str());
                        }
                    }
                }
                original(list, 1, &ours[1]);
                snap.desc = desc;
                snap.after = b.Transition.StateAfter;
                snap.resource = key;
                snap.frame = p.frame;
                snap.order = p.order++;
                p.snapshots.push_back(std::move(snap));
                note("copied");
            }
        } catch (...) {}
    }
}

bool depth_probe_pending() {
    auto& p = probe();
    return p.requested.load() || p.armed.load() > 0 || p.settle.load() > 0;
}

void depth_probe_present(State& s, std::uint32_t width, std::uint32_t height) {
    auto& p = probe();
    if (!depth_barrier_hooked()) {
        if (p.requested.exchange(false))
            logging::printf(logging::Level::warning, logging::Channel::graphics, "Depth probe: no barrier hook, nothing to probe.");
        return;
    }
    if (p.requested.exchange(false)) {
        std::lock_guard lock(p.mutex);
        p.screen_width = width, p.screen_height = height;
        p.snapshots.clear(), p.seen.clear(), p.notes.clear();
        p.barriers = p.depth_barriers = p.skipped_small = p.skipped_type = 0;
        p.frame = 0, p.order = 0;
        // Readback buffers: up to eight, each for a full-screen plane of four bytes a pixel.
        p.spare.clear();
        p.spare_size = ((std::uint64_t{width} * 4 + 255) / 256 * 256) * height + 65536;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bytes{};
        bytes.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bytes.Width = p.spare_size;
        bytes.Height = 1;
        bytes.DepthOrArraySize = 1;
        bytes.MipLevels = 1;
        bytes.SampleDesc.Count = 1;
        bytes.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        HRESULT made = S_OK;
        for (int i = 0; i < 8; ++i) {
            Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
            made = s.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bytes, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buffer));
            if (FAILED(made)) break;
            p.spare.push_back(std::move(buffer));
        }
        if (p.spare.empty()) {
            logging::printf(logging::Level::warning, logging::Channel::graphics, "Depth probe: no readback buffer could be made (0x%08lx).",
                            static_cast<unsigned long>(made));
            return;
        }
        // And as many for the stencil planes, a byte a pixel (none: the depth is still probed).
        p.stencil_spare.clear();
        p.stencil_spare_size = ((std::uint64_t{width} + 255) / 256 * 256) * height + 65536;
        bytes.Width = p.stencil_spare_size;
        for (int i = 0; i < 8; ++i) {
            Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
            if (FAILED(s.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bytes, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                         IID_PPV_ARGS(&buffer))))
                break;
            p.stencil_spare.push_back(std::move(buffer));
        }
        p.armed.store(3); // this frame's recording onwards, two whole frames
        return;
    }
    if (p.armed.load() > 0) {
        std::lock_guard lock(p.mutex);
        ++p.frame;
        if (p.armed.fetch_sub(1) == 1) p.settle.store(4);
        return;
    }
    if (p.settle.load() > 0 && p.settle.fetch_sub(1) == 1) {
        try { write_snapshots(s); } catch (...) {}
    }
}
} // namespace detail
} // namespace dingosdk::overlay
