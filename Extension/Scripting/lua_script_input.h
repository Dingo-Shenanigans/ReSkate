#pragma once
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/lua_natives.h"
#include <cstdint>
#include <string>
#include <string_view>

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

// The rest of a script whose first piece is `first`, and the text to compile in its place. `rewrite` keeps what it
// returns for as long as the game runs.
template <class Rewrite> void replace(void *state, Input &input, std::string_view first, const Rewrite &rewrite) {
    std::string whole(first);
    for (;;) {
        std::uint64_t size{};
        const char *piece = input.reader(state, input.data, &size);
        if (!piece || !size) break;
        whole.append(piece, static_cast<std::size_t>(size));
    }
    const std::string_view text = rewrite(std::move(whole));
    input.text = text.data();
    input.left = static_cast<std::uint32_t>(text.size());
}

// `parser` is what the game's f_parser is given. `trusted(reader)` says whether that is a function of the game's, and
// `wanted(text)` whether `rewrite` is to have the script, by its first piece. Anything that is not laid out as above is
// left alone. (Nothing here may need cleaning up while the reader runs: a script's own reader can raise a Lua error.)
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
    if (!piece || !size || size > 0xffffffffULL) return false; // nothing in it: the parser asks again and is told the same
    input->text = piece;
    input->left = static_cast<std::uint32_t>(size);
    const std::string_view first(piece, static_cast<std::size_t>(size));
    if (!wanted(first)) return false;
    replace(state, *input, first, rewrite);
    return true;
}
} // namespace dingosdk::lua_script_input
