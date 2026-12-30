#pragma once
#include <string>

namespace dingosdk {

// Intercepts single-instance mutex and window checks on splitscreen guest processes
// so multiple Skate.exe instances can run concurrently without modifying game binaries.
bool start_instance_guard(std::string& error) noexcept;

} // namespace dingosdk
