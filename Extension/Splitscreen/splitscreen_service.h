#pragma once
#include "splitscreen_model.h"
#include <cstdint>

namespace dingosdk::splitscreen {

bool init(std::uintptr_t base) noexcept;

bool is_guest() noexcept;
std::uint32_t guest_slot() noexcept;

bool is_unfocused_render_enabled() noexcept;
bool is_shared_monitor_tile() noexcept;

} // namespace dingosdk::splitscreen
