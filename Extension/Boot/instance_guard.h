#pragma once
#include <string>

namespace dingosdk {

// Intercepts single-instance mutex and window checks to allow multiple Skate.exe instances
// for couch co-op splitscreen without modifying game binaries.
bool start_instance_guard(std::string& error) noexcept;

} // namespace dingosdk
