#include "native_debug_output.h"

#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"

#include <Windows.h>
#include <intrin.h>

#include <atomic>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>

#pragma intrinsic(_ReturnAddress)

namespace dingosdk {
namespace {

using OutputDebugStringA_Fn = void (WINAPI*)(LPCSTR);
using OutputDebugStringW_Fn = void (WINAPI*)(LPCWSTR);

std::atomic<OutputDebugStringA_Fn> original_output_debug_string_a{};
std::atomic<OutputDebugStringW_Fn> original_output_debug_string_w{};

std::uintptr_t game_begin{};
std::uintptr_t game_end{};
std::mutex install_mutex;
bool installed{};

thread_local bool s_in_hook{false};

struct HookRecursionGuard {
    bool& active;
    explicit HookRecursionGuard(bool& a) noexcept : active(a) { active = true; }
    ~HookRecursionGuard() noexcept { active = false; }
};

bool is_caller_within_game(const void* return_address) noexcept {
    const auto address = reinterpret_cast<std::uintptr_t>(return_address);
    return address >= game_begin && address < game_end;
}

void WINAPI hooked_output_debug_string_a(LPCSTR output_string) {
    const auto original = original_output_debug_string_a.load(std::memory_order_relaxed);
    if (s_in_hook) {
        if (original) original(output_string);
        return;
    }

    const auto caller = _ReturnAddress();
    if (is_caller_within_game(caller) && output_string && *output_string) {
        HookRecursionGuard guard(s_in_hook);
        const auto saved_error = GetLastError();
        std::string_view sv(output_string);
        while (!sv.empty() && (sv.back() == '\r' || sv.back() == '\n')) {
            sv.remove_suffix(1);
        }
        if (!sv.empty()) {
            logging::write(logging::Level::debug, logging::Channel::engine, sv);
        }
        SetLastError(saved_error);
    }

    if (original) original(output_string);
}

void WINAPI hooked_output_debug_string_w(LPCWSTR output_string) {
    const auto original = original_output_debug_string_w.load(std::memory_order_relaxed);
    if (s_in_hook) {
        if (original) original(output_string);
        return;
    }

    const auto caller = _ReturnAddress();
    if (is_caller_within_game(caller) && output_string && *output_string) {
        HookRecursionGuard guard(s_in_hook);
        const auto saved_error = GetLastError();
        std::wstring_view sv(output_string);
        while (!sv.empty() && (sv.back() == L'\r' || sv.back() == L'\n')) {
            sv.remove_suffix(1);
        }
        if (!sv.empty()) {
            logging::write(logging::Level::debug, logging::Channel::engine, sv);
        }
        SetLastError(saved_error);
    }

    if (original) original(output_string);
}

template<class Fn>
void install_hook(const wchar_t* module_name, const char* name, void* replacement, std::atomic<Fn>& original) {
    auto module = LoadLibraryExW(module_name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) module = LoadLibraryExW(L"kernel32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto target = module ? reinterpret_cast<void*>(GetProcAddress(module, name)) : nullptr;
    if (!target) throw std::runtime_error(std::string("Missing ") + name);
    void* relay{};
    const auto create = hook_prepare(target, replacement, &relay);
    if (create != HookOk && create != HookAlreadyPrepared)
        throw std::runtime_error(std::string("Cannot hook ") + name + ": " + hook_status_string(create));
    original.store(reinterpret_cast<Fn>(relay));
    const auto enable = hook_enable(target);
    if (enable != HookOk)
        throw std::runtime_error(std::string("Cannot enable ") + name + ": " + hook_status_string(enable));
}

} // namespace

bool start_native_debug_output(std::uintptr_t base, std::string& error) noexcept {
    std::lock_guard lock(install_mutex);
    if (installed) {
        error.clear();
        return true;
    }
    if (!base) {
        error = "No game image base provided.";
        return false;
    }

    try {
        const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
            error = "Invalid DOS header on game image.";
            return false;
        }
        const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) {
            error = "Invalid NT signature on game image.";
            return false;
        }

        game_begin = base;
        game_end = base + nt->OptionalHeader.SizeOfImage;

#pragma warning(push)
#pragma warning(disable: 4191)
        install_hook(L"kernelbase.dll", "OutputDebugStringA", reinterpret_cast<void*>(&hooked_output_debug_string_a), original_output_debug_string_a);
        install_hook(L"kernelbase.dll", "OutputDebugStringW", reinterpret_cast<void*>(&hooked_output_debug_string_w), original_output_debug_string_w);
#pragma warning(pop)

        installed = true;
        error.clear();
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

void stop_native_debug_output() noexcept {
    // Hooks remain active until process exit to prevent detouring races during shutdown.
}

} // namespace dingosdk
