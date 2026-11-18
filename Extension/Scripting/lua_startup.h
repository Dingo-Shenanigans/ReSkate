#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace dingosdk::lua_startup {
struct Context {
    void* native{};
    bool execute(std::string_view source) const;
};
// Callbacks run after stock startup, in registration order, on the same thread.
// Return true if settings should be reapplied. Register during gated bootstrap.
using Callback = bool (*)(const Context&);
bool initialize_lua_startup(std::uintptr_t base, std::string& error);
bool add_callback(std::uintptr_t base, Callback callback, std::string& error);
bool apply_runtime_display_resolution(unsigned width, unsigned height);
}
