#include "splitscreen_service.h"
#include "Engine/Core/Platform/splitscreen_paths.h"
#include <atomic>
#include <cstdint>

namespace dingosdk::splitscreen {
namespace {

std::atomic<bool> g_is_guest{false};
std::atomic<std::uint32_t> g_guest_slot{0};

} // namespace

bool init(std::uintptr_t) noexcept {
    if (const auto slot = splitscreen_paths::current_guest_slot()) {
        g_is_guest.store(true, std::memory_order_relaxed);
        g_guest_slot.store(static_cast<std::uint32_t>(*slot), std::memory_order_relaxed);
    } else {
        g_is_guest.store(false, std::memory_order_relaxed);
        g_guest_slot.store(0u, std::memory_order_relaxed);
    }
    return true;
}

bool is_guest() noexcept { return g_is_guest.load(std::memory_order_relaxed); }
std::uint32_t guest_slot() noexcept { return g_guest_slot.load(std::memory_order_relaxed); }
bool is_unfocused_render_enabled() noexcept { return g_is_guest.load(std::memory_order_relaxed); }
bool is_shared_monitor_tile() noexcept { return false; }

} // namespace dingosdk::splitscreen
