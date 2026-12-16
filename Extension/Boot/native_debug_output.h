#pragma once
#include <cstdint>
#include <string>

namespace dingosdk {

// Hooks OutputDebugStringA and OutputDebugStringW to tap internal Frostbite engine logging
// originating from Skate.exe and route it to ReSkate's logger on Channel::engine.
bool start_native_debug_output(std::uintptr_t base, std::string& error) noexcept;
void stop_native_debug_output() noexcept;

} // namespace dingosdk
