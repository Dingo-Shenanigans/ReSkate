#include "instance_guard.h"

#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/splitscreen_paths.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

namespace dingosdk {
namespace {

using CreateMutexAFn = HANDLE (WINAPI*)(LPSECURITY_ATTRIBUTES, BOOL, LPCSTR);
using CreateMutexWFn = HANDLE (WINAPI*)(LPSECURITY_ATTRIBUTES, BOOL, LPCWSTR);
using OpenMutexAFn = HANDLE (WINAPI*)(DWORD, BOOL, LPCSTR);
using OpenMutexWFn = HANDLE (WINAPI*)(DWORD, BOOL, LPCWSTR);
using FindWindowAFn = HWND (WINAPI*)(LPCSTR, LPCSTR);
using FindWindowWFn = HWND (WINAPI*)(LPCWSTR, LPCWSTR);

std::atomic<CreateMutexAFn> original_create_mutex_a{};
std::atomic<CreateMutexWFn> original_create_mutex_w{};
std::atomic<OpenMutexAFn> original_open_mutex_a{};
std::atomic<OpenMutexWFn> original_open_mutex_w{};
std::atomic<FindWindowAFn> original_find_window_a{};
std::atomic<FindWindowWFn> original_find_window_w{};

int guest_slot() noexcept {
    return splitscreen_paths::current_guest_slot().value_or(splitscreen_paths::min_guest_slot);
}

bool is_instance_mutex(std::string_view sv) noexcept {
    return sv.find("{5C009BF0-B353-4fc3-A37D-CC14511238AC}") != std::string_view::npos ||
           sv.find("Instance_Mutex") != std::string_view::npos;
}

bool is_instance_mutex(std::wstring_view sv) noexcept {
    return sv.find(L"{5C009BF0-B353-4fc3-A37D-CC14511238AC}") != std::wstring_view::npos ||
           sv.find(L"Instance_Mutex") != std::wstring_view::npos;
}

HANDLE WINAPI hook_create_mutex_a(LPSECURITY_ATTRIBUTES attr, BOOL initial_owner, LPCSTR name) {
    if (name && is_instance_mutex(name)) {
        const std::string redirected = std::string(name) + "_Guest_" + std::to_string(guest_slot());
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Redirected instance mutex (A): {} -> {}", name, redirected);
        return original_create_mutex_a.load(std::memory_order_acquire)(attr, initial_owner, redirected.c_str());
    }
    return original_create_mutex_a.load(std::memory_order_acquire)(attr, initial_owner, name);
}

HANDLE WINAPI hook_create_mutex_w(LPSECURITY_ATTRIBUTES attr, BOOL initial_owner, LPCWSTR name) {
    if (name && is_instance_mutex(name)) {
        const std::wstring redirected = std::wstring(name) + L"_Guest_" + std::to_wstring(guest_slot());
        logging::write(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Redirected instance mutex (W)");
        return original_create_mutex_w.load(std::memory_order_acquire)(attr, initial_owner, redirected.c_str());
    }
    return original_create_mutex_w.load(std::memory_order_acquire)(attr, initial_owner, name);
}

HANDLE WINAPI hook_open_mutex_a(DWORD access, BOOL inherit, LPCSTR name) {
    if (name && is_instance_mutex(name)) {
        const std::string redirected = std::string(name) + "_Guest_" + std::to_string(guest_slot());
        return original_open_mutex_a.load(std::memory_order_acquire)(access, inherit, redirected.c_str());
    }
    return original_open_mutex_a.load(std::memory_order_acquire)(access, inherit, name);
}

HANDLE WINAPI hook_open_mutex_w(DWORD access, BOOL inherit, LPCWSTR name) {
    if (name && is_instance_mutex(name)) {
        const std::wstring redirected = std::wstring(name) + L"_Guest_" + std::to_wstring(guest_slot());
        return original_open_mutex_w.load(std::memory_order_acquire)(access, inherit, redirected.c_str());
    }
    return original_open_mutex_w.load(std::memory_order_acquire)(access, inherit, name);
}

HWND WINAPI hook_find_window_a(LPCSTR class_name, LPCSTR window_name) {
    // class_name can carry an integer atom via MAKEINTATOM; guard before dereferencing as a string.
    const bool has_class_str = class_name && !IS_INTRESOURCE(class_name);
    const bool match_class = has_class_str &&
        (strstr(class_name, "Skate") != nullptr || strstr(class_name, "Frostbite") != nullptr);
    const bool match_title = window_name &&
        (strstr(window_name, "Skate") != nullptr || strstr(window_name, "Frostbite") != nullptr);
    if (match_class || match_title) {
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Masked FindWindowA search: class='{}', title='{}'",
            has_class_str ? class_name : "<atom-or-null>", window_name ? window_name : "");
        SetLastError(ERROR_FILE_NOT_FOUND);
        return nullptr;
    }
    return original_find_window_a.load(std::memory_order_acquire)(class_name, window_name);
}

HWND WINAPI hook_find_window_w(LPCWSTR class_name, LPCWSTR window_name) {
    // class_name can carry an integer atom via MAKEINTATOM; guard before dereferencing as a string.
    const bool has_class_str = class_name && !IS_INTRESOURCE(class_name);
    const bool match_class = has_class_str &&
        (wcsstr(class_name, L"Skate") != nullptr || wcsstr(class_name, L"Frostbite") != nullptr);
    const bool match_title = window_name &&
        (wcsstr(window_name, L"Skate") != nullptr || wcsstr(window_name, L"Frostbite") != nullptr);
    if (match_class || match_title) {
        logging::write(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Masked FindWindowW search");
        SetLastError(ERROR_FILE_NOT_FOUND);
        return nullptr;
    }
    return original_find_window_w.load(std::memory_order_acquire)(class_name, window_name);
}

template<class Fn>
void try_hook(const wchar_t* module_name, const char* name, void* replacement, std::atomic<Fn>& original) {
    const auto module = LoadLibraryExW(module_name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) return;
    const auto target = reinterpret_cast<void*>(GetProcAddress(module, name));
    if (!target) return;
    void* relay{};
    const auto create = hook_prepare(target, replacement, &relay);
    if (create != HookOk) return;
    original.store(reinterpret_cast<Fn>(relay), std::memory_order_release);
    if (hook_enable(target) != HookOk) {
        hook_remove(target);
        original.store(nullptr, std::memory_order_release);
    }
}

} // namespace

bool start_instance_guard(std::string& error) noexcept {
    error.clear();
    // Host instance must not hook instance mutexes or FindWindow; only splitscreen guests need them.
    if (!splitscreen_paths::is_guest_process()) {
        return true;
    }

    try {
        HookBatch batch;
#pragma warning(push)
#pragma warning(disable: 4191)
        // Modern Windows forwards kernel32 CreateMutex/OpenMutex to kernelbase.
        try_hook(L"kernelbase.dll", "CreateMutexA", reinterpret_cast<void*>(&hook_create_mutex_a), original_create_mutex_a);
        try_hook(L"kernelbase.dll", "CreateMutexW", reinterpret_cast<void*>(&hook_create_mutex_w), original_create_mutex_w);
        try_hook(L"kernelbase.dll", "OpenMutexA", reinterpret_cast<void*>(&hook_open_mutex_a), original_open_mutex_a);
        try_hook(L"kernelbase.dll", "OpenMutexW", reinterpret_cast<void*>(&hook_open_mutex_w), original_open_mutex_w);

        try_hook(L"user32.dll", "FindWindowA", reinterpret_cast<void*>(&hook_find_window_a), original_find_window_a);
        try_hook(L"user32.dll", "FindWindowW", reinterpret_cast<void*>(&hook_find_window_w), original_find_window_w);
#pragma warning(pop)

        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

} // namespace dingosdk
