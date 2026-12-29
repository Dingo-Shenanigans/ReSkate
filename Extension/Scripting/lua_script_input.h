#pragma once
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/lua_natives.h"
#include <cstdint>
#include <cstring>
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

// Reads the rest of a script whose first piece is `first`, and gives the parser what `rewrite` makes of it. `rewrite`
// keeps what it returns for as long as the game runs. Where it cannot (it throws, or returns nothing) the parser gets the
// script as it was, and this returns false.
//
// The game's own code called this, and an exception of ours that reached it would end the game: what is ours is caught
// here. Its reader is called outside of that, because a Lua error it raises has to reach Lua. (Thrown or jumped, x64
// Windows unwinds what is here on the way.)
template <class Rewrite> bool replace(void *state, Input &input, std::string_view first, const Rewrite &rewrite) {
    std::string whole;
    const auto keep = [&whole](const char *piece, std::uint64_t size) noexcept {
        if (size > longest_text - whole.size()) return false;
        try {
            whole.append(piece, static_cast<std::size_t>(size));
            return true;
        } catch (...) {
            return false;
        }
    };
    if (!keep(first.data(), first.size())) return false; // (nothing else was read: the parser reads on by itself)
    bool read{};
    for (;;) {
        std::uint64_t size{};
        const char *piece = input.reader(state, input.data, &size);
        read = !piece || !size;
        if (read || !keep(piece, size)) break;
    }
    input.reader = &nothing_more;
    std::string_view text;
    if (read) { // (else there is no memory for the rest: Lua gets what there is, and says that it breaks off)
        try {
            text = rewrite(std::as_const(whole));
        } catch (...) {}
    }
    const bool rewritten = !text.empty() && text.size() <= longest_text;
    if (!rewritten) {
        thread_local std::string unchanged; // the parser reads it right after this
        unchanged = std::move(whole);
        text = unchanged;
    }
    input.text = text.data();
    input.left = static_cast<std::uint32_t>(text.size());
    return rewritten;
}

// `parser` is what the game's f_parser is given. `trusted(reader)` says whether that is a function of the game's, and
// `wanted(text)` whether `rewrite` is to have the script, by its first piece. Anything that is not laid out as above is
// left alone. True when the parser was given what `rewrite` made. Only what the game's reader raises comes out of this.
template <class Trusted, class Wanted, class Rewrite>
bool read_ahead(void *state, void *parser, const Trusted &trusted, const Wanted &wanted, const Rewrite &rewrite) {
    Input *input{};
    Input now{};
    if (!memory::peek(reinterpret_cast<std::uintptr_t>(parser) + addr::lua_natives::parser_input_offset, input) || !input ||
        !memory::peek(reinterpret_cast<std::uintptr_t>(input), now))
        return false;
    if (now.left || !state || now.state != state || !now.reader || !trusted(now.reader)) return false;
    std::uint64_t size{};
    const char *piece = now.reader(state, now.data, &size);
    if (!piece || !size || size > longest_text) {
        input->reader = &nothing_more; // an empty script, as its reader has just said
        return false;
    }
    input->text = piece;
    input->left = static_cast<std::uint32_t>(size);
    const std::string_view first(piece, static_cast<std::size_t>(size));
    return wanted(first) && replace(state, *input, first, rewrite);
}
} // namespace dingosdk::lua_script_input
