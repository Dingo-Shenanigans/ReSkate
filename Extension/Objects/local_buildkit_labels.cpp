#include "local_buildkit_labels.h"
#include "Extension/Profile/runtime_internal.h"
#include "Extension/Progression/local_challenge_runtime.h"
#include "Extension/Splitscreen/splitscreen_service.h"

namespace dingosdk::profile_runtime {
// Missing labels in the installed Build Kit assets. Existing translations win.

BuildKitTextFunctions& buildkit_text_functions() { static BuildKitTextFunctions f; return f; }

std::string_view buildkit_fallback(const char* key) {
    if (!local_runtime().active.load(std::memory_order_acquire)) return {};
    std::array<char, 128> id{};
    for (std::size_t size = 0; size < id.size(); ++size) {
        if (!read(reinterpret_cast<std::uintptr_t>(key) + size, id[size])) return {};
        if (id[size]) continue;
        const std::string_view value(id.data(), size);
        for (const auto& entry : buildkit_labels) if (value == entry.id) return entry.text;
        return challenge_title_fallback(value);
    }
    return {};
}

std::uintptr_t buildkit_text_exists(const char* key) {
    const auto result = buildkit_text_functions().exists(key);
    PreserveError preserve;
    if (splitscreen::is_guest() && key) {
        std::string_view k(key);
        if (k == "ID_MENU_QUIT" || k == "ID_MENU_QUITGAME" || k == "ID_MENU_QUIT_GAME" ||
            k == "ID_PAUSE_QUIT" || k == "ID_PAUSE_QUIT_GAME" || k == "ID_QUIT_GAME" ||
            k == "ID_QUIT" || k.find("QUIT") != std::string_view::npos) {
            return (result & ~std::uintptr_t{0xff}) | 1;
        }
    }
    if (!(result & 0xff) && !buildkit_fallback(key).empty()) return (result & ~std::uintptr_t{0xff}) | 1;
    return result;
}

std::uintptr_t buildkit_text_translate(const char* key, char* output, std::uint32_t capacity) {
    const auto result = buildkit_text_functions().translate(key, output, capacity);
    PreserveError preserve;

    if (splitscreen::is_guest()) {
        bool is_quit = false;
        if (key) {
            std::string_view k(key);
            if (k == "ID_MENU_QUIT" || k == "ID_MENU_QUITGAME" || k == "ID_MENU_QUIT_GAME" ||
                k == "ID_PAUSE_QUIT" || k == "ID_PAUSE_QUIT_GAME" || k == "ID_QUIT_GAME" ||
                k == "ID_QUIT" || k.find("QUIT") != std::string_view::npos) {
                is_quit = true;
            }
        }
        if (!is_quit && (result & 0xff) && output) {
            if (_stricmp(output, "Quit Game") == 0 || _stricmp(output, "Quit") == 0 ||
                _stricmp(output, "Leave Game") == 0 || _stricmp(output, "QUIT GAME") == 0) {
                is_quit = true;
            }
        }
        if (is_quit && output && capacity >= 8) {
            static constexpr char dropout_str[] = "Dropout";
            SIZE_T written{};
            WriteProcessMemory(GetCurrentProcess(), output, dropout_str, sizeof(dropout_str), &written);
            std::memcpy(output, dropout_str, sizeof(dropout_str));
            return (result & ~std::uintptr_t{0xff}) | 1;
        }
    }

    if (result & 0xff) return result;
    const auto fallback = buildkit_fallback(key);
    if (fallback.empty() || capacity <= fallback.size()) return result;
    SIZE_T written{};
    if (!WriteProcessMemory(GetCurrentProcess(), output, fallback.data(), fallback.size() + 1, &written) ||
        written != fallback.size() + 1) return result;
    return (result & ~std::uintptr_t{0xff}) | 1;
}
}
