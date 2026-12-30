#pragma once
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/lua_natives.h"
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

// The text of a script, read ahead of the game's compiler and, where wanted, given to it changed.
//
// Lua compiles from a buffered input (ZIO in lzio.h): what is left of the piece at hand, and a reader that gives the
// next one. Before the first piece there is nothing left, and the first thing the parser does is to call the reader.
// Here that first call is made for it, and the parser finds the piece at hand as if it had made the call itself.
namespace dingosdk::lua_script_input {
using Reader = const char *(*)(void *state, void *data, std::uint64_t *size);
struct Input {
    std::uint32_t left{}, unused{}; // the game's Lua counts in 32 bits
    const char *text{};
    Reader reader{};
    void *data{};
    void *state{};
};
static_assert(sizeof(Input) == 0x28);

inline constexpr std::uint64_t longest_text = 0xffffffffULL;

// The reader of a script that was read to its end: there is no more of it. The game's own is not asked again after its
// end, as one that is a Lua function would run again. (32 bits of the size are written, as the game's readers do: the
// parser may have room for no more.)
inline const char *nothing_more(void *, void *, std::uint64_t *size) noexcept {
    constexpr std::uint32_t none{};
    if (size) std::memcpy(size, &none, sizeof(none));
    return nullptr;
}

// One per call of f_parser. It must outlive the call to the original parser, even if a reader
// starts a nested compilation on this thread.
struct Buffer {
    std::string original;
    Input *input{};
    Reader reader{};
    void *data{};
    std::string_view pending;

    // The reader owns the last piece until its next call. Replay that piece once, without
    // allocating or asking the reader for anything, then let Lua read the rest normally.
    static const char *replay(void *, void *context, std::uint64_t *size) noexcept {
        const auto &saved = *static_cast<const Buffer *>(context);
        saved.input->reader = saved.reader;
        saved.input->data = saved.data;
        const auto count = static_cast<std::uint32_t>(saved.pending.size());
        if (size) std::memcpy(size, &count, sizeof(count));
        return saved.pending.data();
    }
};

inline void append_text(std::string &text, std::string_view piece) { text.append(piece); }

// A probe can reject the first piece, ask for the whole script or defer the decision
// until 4 KiB are available. Only a complete script can be rewritten. The game's reader
// runs outside our exception handlers so its own Lua errors still reach Lua.
template <class Trusted, class Candidate, class Rewrite, class Append = decltype(&append_text)>
bool read_ahead(void *state, void *parser, Buffer &saved, const Trusted &trusted, const Candidate &candidate,
                const Rewrite &rewrite, const Append &append = &append_text) {
    Input *input{};
    Input now{};
    if (!memory::peek(reinterpret_cast<std::uintptr_t>(parser) + addr::lua_natives::parser_input_offset, input) || !input ||
        !memory::peek(reinterpret_cast<std::uintptr_t>(input), now))
        return false;
    if (now.left || !state || now.state != state || !now.reader || !trusted(now.reader)) return false;
    std::uint64_t size{};
    const char *piece = now.reader(state, now.data, &size);
    if (!piece || !size || size > longest_text) {
        input->reader = &nothing_more;
        return false;
    }
    input->text = piece;
    input->left = static_cast<std::uint32_t>(size);
    auto &whole = saved.original;
    constexpr std::size_t probe_bytes = 4096;
    bool probing{};
    try {
        const std::string_view first(piece, input->left);
        const std::optional<bool> decision = candidate(first);
        probing = !decision.has_value();
        if (decision == false || (probing && first.size() >= probe_bytes)) return false;
        append(whole, first);
    } catch (...) {
        return false; // The first piece is still valid and the original reader is in place.
    }
    const auto keep = [&](std::string_view next) {
        if (probing && whole.size() + next.size() >= probe_bytes) {
            // This piece could be much larger than the prefix. Keep it intact for replay
            // until we know whether the rest of the script is wanted.
            auto prefix = whole;
            prefix.append(next.substr(0, probe_bytes - whole.size()));
            if (candidate(prefix) != true) return false;
            probing = false;
        }
        append(whole, next);
        return true;
    };
    for (;;) {
        size = 0;
        piece = now.reader(state, now.data, &size);
        if (!piece || !size) break;
        const std::string_view next(piece, static_cast<std::size_t>(size));
        if (size <= longest_text - whole.size()) {
            try {
                if (keep(next)) continue;
            } catch (...) {}
        }
        // The probe stopped or the append failed. Give Lua the prefix followed by this
        // piece and the rest, even when the whole script will not fit in one 32-bit count.
        saved.input = input;
        saved.reader = now.reader;
        saved.data = now.data;
        saved.pending = next;
        input->text = whole.data();
        input->left = static_cast<std::uint32_t>(whole.size());
        input->data = &saved;
        input->reader = &Buffer::replay;
        return false;
    }
    input->reader = &nothing_more;
    input->text = whole.data();
    input->left = static_cast<std::uint32_t>(whole.size());
    try {
        const std::string_view text = rewrite(std::as_const(whole));
        if (text.empty() || text.size() > longest_text) return false;
        input->text = text.data();
        input->left = static_cast<std::uint32_t>(text.size());
        return true;
    } catch (...) {
        return false;
    }
}
} // namespace dingosdk::lua_script_input
