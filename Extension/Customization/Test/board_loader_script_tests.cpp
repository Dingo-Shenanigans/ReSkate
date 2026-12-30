// The script that builds boards, with shapes (board_loader_script.h). A small script of the same make as the game's is
// run for real, in the plugins' Lua, and what it asks to load is what is looked at.
#include "Extension/Customization/board_loader_script.h"
#include "Extension/Scripting/lua_script_input.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

#include "lua.h"
#include "luacode.h"
#include "lualib.h"

namespace {
using namespace dingosdk;
int failures = 0;
void check(bool ok, const std::string &what) {
    if (ok) return;
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
}
void same(const std::string &got, const std::string &wanted, const std::string &what) {
    check(got == wanted, what + "\n  got    " + got + "\n  wanted " + wanted);
}

// ------------------------------------------------------------------ a script run

constexpr const char *board_script = R"lua(-- Builds a board, for the tests.
local tables = ...
local loader = {}
local Common = {}
local function load(name)
    asked[#asked + 1] = tostring(name)
    return name
end
function loader.loadAsset(args)
    given = args
    Common = args.CommonAssets
    local recipe = args.Recipe
    if not recipe.flags.WheelsOnly then
        load(Common.CommonDeck)
        load(recipe.assets.GripColor1.AppearanceShaderPreset)
        load(recipe.assets.BottomArt.AppearanceShaderPreset)
        load(recipe.assets.GripPattern.Texture)
        load(recipe.assets.Truck.ObjectBlueprint)
        load(recipe.assets.Truck.AppearanceShaderPreset)
    end
    load(Common.CommonWheel)
    load(recipe.assets.WheelColor.AppearanceShaderPreset)
    return {args.Slots.Deck, tables}, {"textures"}
end
return loader)lua";

// What the game gives the script: `known` are the names its bundle table has.
constexpr const char *game = R"lua(
asked = {}
known = {}
function findBundleRefTableFromAsset(name)
    if broken then error("the table cannot be read") end
    return known[name] and {} or nil
end
function board(cutout, truck)
    return {
        CommonAssets = {CommonDeck = "characters/deck/Deck_Gen_Popsicle", CommonWheel = "characters/wheel/wheel_gen_classic"},
        Slots = {Deck = "deck slot"},
        Recipe = {
            flags = {},
            assets = {
                GripColor1 = {AppearanceShaderPreset = "grip_00001_ap"},
                BottomArt = {AppearanceShaderPreset = "art_00001_ap"},
                GripPattern = {Texture = cutout},
                Truck = {ObjectBlueprint = truck or "truck_gen_default", AppearanceShaderPreset = "truck_gen_default_00001_ap"},
                WheelColor = {AppearanceShaderPreset = "wheel_00001_ap"},
            },
        },
    }
end
function build(args)
    asked = {}
    local items, textures = loader.loadAsset(args)
    return table.concat(asked, " ") .. " | " .. tostring(items[1]) .. " " .. tostring(items[2]) .. " " .. tostring(textures[1])
end
)lua";

void compile(lua_State *L, const std::string &text, const char *name) {
    lua_CompileOptions options{};
    options.optimizationLevel = 1;
    options.debugLevel = 1;
    std::size_t size{};
    char *bytecode = luau_compile(text.data(), text.size(), &options, &size);
    if (!bytecode) throw std::runtime_error("no bytecode");
    const auto status = luau_load(L, name, bytecode, size, 0);
    std::free(bytecode);
    if (status) throw std::runtime_error(lua_tostring(L, -1));
}
void call(lua_State *L, int arguments, int results) {
    if (lua_pcall(L, arguments, results, 0)) throw std::runtime_error(lua_tostring(L, -1));
}
// Runs `script` as the game does, then `ask`, and gives what `ask` returns.
std::string run(const std::string &script, const std::string &ask) {
    lua_State *L = luaL_newstate();
    struct Close { lua_State *L; ~Close() { lua_close(L); } } close{L};
    try {
        luaL_openlibs(L);
        compile(L, game, "=game");
        call(L, 0, 0);
        compile(L, script, "=script");
        lua_pushstring(L, "tables");
        call(L, 1, 1);
        lua_setglobal(L, "loader");
        compile(L, ask, "=ask");
        call(L, 0, 1);
        const char *text = lua_tostring(L, -1);
        return text ? text : "(nothing)";
    } catch (const std::exception &failure) {
        return std::string("error: ") + failure.what();
    }
}

void shapes() {
    const std::string plain = board_script, shaped = board_loader_script::with_shapes(board_script);
    const std::string id = "0123456789abcdef";
    const auto know = [&](std::initializer_list<const char *> leaves) {
        std::string text;
        for (const char *leaf : leaves) text += "known['rs_" + id + "_" + leaf + "'] = true ";
        return text;
    };
    const std::string rest = " | deck slot tables textures";
    const std::string usual = "characters/deck/Deck_Gen_Popsicle grip_00001_ap art_00001_ap plain_cutout truck_gen_default "
                              "truck_gen_default_00001_ap characters/wheel/wheel_gen_classic wheel_00001_ap" + rest;

    const std::string ordinary = know({"deck_gen_popsicle", "wheel_gen_classic", "truck_gen_default"}) + "return build(board('plain_cutout'))";
    same(run(plain, ordinary), usual, "the tests' own script asks for what a board has");
    same(run(shaped, ordinary), usual, "a board with no shape is built as before");
    same(run(shaped, "local args = board('plain_cutout') build(args) return tostring(given == args)"), "true",
         "a board with no shape is handed on as it came");

    const std::string cutout = "'reskate_shape_" + id + "'";
    same(run(shaped, know({"deck_gen_popsicle", "wheel_gen_classic", "truck_gen_default"}) + "return build(board(" + cutout + "))"),
         "rs_" + id + "_deck_gen_popsicle grip_00001_ap art_00001_ap reskate_shape_" + id + " rs_" + id + "_truck_gen_default "
         "truck_gen_default_00001_ap rs_" + id + "_wheel_gen_classic wheel_00001_ap" + rest,
         "a board with a shape has the shape's models, and its own looks and cutout");
    same(run(shaped, know({"deck_gen_popsicle", "truck_gen_default_00001_ap"}) + "return build(board('A/Folder/ReSkate_Shape_" + id + "'))"),
         "rs_" + id + "_deck_gen_popsicle grip_00001_ap art_00001_ap A/Folder/ReSkate_Shape_" + id + " truck_gen_default "
         "rs_" + id + "_truck_gen_default_00001_ap characters/wheel/wheel_gen_classic wheel_00001_ap" + rest,
         "what a shape has no copy of stays the game's, and a look it does have a copy of is its own");
    same(run(shaped, know({"deck_gen_popsicle", "truck_gen_default"}) + "return build(board(" + cutout + ", 'truck_of_a_mod'))"),
         "rs_" + id + "_deck_gen_popsicle grip_00001_ap art_00001_ap reskate_shape_" + id + " truck_of_a_mod "
         "truck_gen_default_00001_ap characters/wheel/wheel_gen_classic wheel_00001_ap" + rest,
         "trucks with a model of their own keep it");
    same(run(shaped, know({"wheel_gen_classic"}) + "local args = board(" + cutout + ") args.Recipe.flags.WheelsOnly = true return build(args)"),
         "rs_" + id + "_wheel_gen_classic wheel_00001_ap" + rest, "wheels shown alone are the shape's");
    same(run(shaped, "return build(board(" + cutout + "))"),
         "characters/deck/Deck_Gen_Popsicle grip_00001_ap art_00001_ap reskate_shape_" + id + " truck_gen_default "
         "truck_gen_default_00001_ap characters/wheel/wheel_gen_classic wheel_00001_ap" + rest,
         "a shape the game has nothing of is the game's own board");

    // Two boards one after the other: nothing of the first is left on the second.
    same(run(shaped, know({"deck_gen_popsicle"}) + "build(board(" + cutout + ")) return build(board('plain_cutout'))"), usual,
         "the board after one with a shape is built as before");
    // Names the shape's name is not made of: another cutout, and none at all.
    same(run(shaped, "return build(board('reskate_shape_of_a_mod'))").find("reskate_shape_of_a_mod") != std::string::npos ? "kept" : "lost",
         "kept", "a cutout of another name is a cutout");
    same(run(shaped, "local args = board(nil) return build(args)"), run(plain, "local args = board(nil) return build(args)"),
         "a board that names no cutout is built as before");
    same(run(shaped, "broken = true return build(board(" + cutout + "))"),
         "characters/deck/Deck_Gen_Popsicle grip_00001_ap art_00001_ap reskate_shape_" + id + " truck_gen_default "
         "truck_gen_default_00001_ap characters/wheel/wheel_gen_classic wheel_00001_ap" + rest,
         "a table that cannot be asked leaves the board the game's");
    same(run(board_loader_script::with_shapes(std::string("pcall = nil\n") + board_script), "return build(board(" + cutout + "))"),
         "characters/deck/Deck_Gen_Popsicle grip_00001_ap art_00001_ap reskate_shape_" + id + " truck_gen_default "
         "truck_gen_default_00001_ap characters/wheel/wheel_gen_classic wheel_00001_ap" + rest,
         "a game without what the shapes need builds its boards as before");
}

void scripts() {
    using board_loader_script::recognise;
    using board_loader_script::with_shapes;
    check(recognise(board_script), "the script that builds boards is recognised");
    check(!recognise("local loader = {} function loader.loadAsset(args) end return loader"), "another loader is not");
    check(!recognise(""), "nor is nothing");
    check(!recognise(with_shapes(board_script)), "nor one that has shapes already");
    // An error in the script still names the line it is on.
    const std::string failing = "local a = 1\nlocal b = 2\nerror('here')\nreturn {}";
    same(run(with_shapes(failing), "return ''"), run(failing, "return ''"), "an error keeps its line");
    // A script that ends in a comment, in a terminator, or in something that is no loader.
    same(run(with_shapes(std::string(board_script) + " -- the end"), "return type(loader.loadAsset)"), "function", "a comment at the end hides nothing");
    same(run(with_shapes(std::string(board_script) + '\0'), "return type(loader.loadAsset)"), "function", "a terminator is left out");
    same(run(with_shapes("return 7"), "return tostring(loader)"), "7", "what is no loader is returned as it is");
    same(run(with_shapes("return {other = 3}"), "return tostring(loader.other) .. type(loader.loadAsset)"), "3nil", "nor is one made of it");
}

// ------------------------------------------------------------------ the text taken from the reader

struct Pieces {
    std::vector<std::string> pieces;
    std::size_t next{}, calls{};
};
const char *read_piece(void *, void *data, std::uint64_t *size) {
    auto &from = *static_cast<Pieces *>(data);
    ++from.calls;
    // The game's Lua counts in 32 bits, so its readers write no more than that.
    const auto give = [&](std::uint32_t count) { std::memcpy(size, &count, sizeof(count)); };
    if (from.next == from.pieces.size()) { give(0); return nullptr; }
    const auto &piece = from.pieces[from.next++];
    give(static_cast<std::uint32_t>(piece.size()));
    return piece.data();
}
struct Parser {
    lua_script_input::Input *input{};
    std::array<std::byte, 0x40> rest{};
};
static_assert(addr::lua_natives::parser_input_offset == 0);
// What a parser would compile: the piece at hand, then what the reader still has.
std::string compiled(lua_script_input::Input &input) {
    std::string text(input.text ? input.text : "", input.left);
    for (;;) {
        std::uint64_t size{};
        const char *piece = input.reader(input.state, input.data, &size);
        if (!piece || !size) return text;
        text.append(piece, static_cast<std::size_t>(size));
    }
}

void reading() {
    int lua{}, other{};
    enum class Rewriting { changes, throws, gives_nothing };
    struct Case {
        std::string label;
        std::vector<std::string> pieces;
        std::string wanted;     // what is compiled
        bool taken{};
        void *state{};          // the input's, when it is another than the parser's
        bool trusted{true};
        Rewriting rewriting{};
    };
    const std::vector<Case> cases{
        {"a script in one piece is given changed", {"board script"}, "[board script]", true},
        {"a script in pieces is changed as a whole", {"board ", "scr", "ipt"}, "[board script]", true},
        {"another script stays as it is", {"menu script"}, "menu script", false},
        {"and so does one in pieces", {"menu ", "board"}, "menu board", false},
        {"an empty script stays empty", {}, "", false},
        {"an input of another state is left alone", {"board script"}, "board script", false, &other},
        {"and so is a reader that is not the game's", {"board script"}, "board script", false, nullptr, false},
        {"a script that cannot be changed stays as it is", {"board script"}, "board script", false, nullptr, true, Rewriting::throws},
        {"and so does one in pieces", {"board ", "scr", "ipt"}, "board script", false, nullptr, true, Rewriting::throws},
        {"and one that nothing was made of", {"board ", "script"}, "board script", false, nullptr, true, Rewriting::gives_nothing},
    };
    for (const auto &one : cases) {
        Pieces pieces{one.pieces, 0, 0};
        lua_script_input::Input input{0, 0, nullptr, &read_piece, &pieces, one.state ? one.state : &lua};
        Parser parser{&input, {}};
        lua_script_input::Buffer saved;
        static std::map<int, std::string> kept;
        const bool taken = lua_script_input::read_ahead(
            &lua, &parser, saved, [&](lua_script_input::Reader reader) { return one.trusted && reader == &read_piece; },
            [](std::string_view first) { return first.starts_with("board"); },
            [&](const std::string &whole) -> std::string_view {
                if (one.rewriting == Rewriting::throws) throw std::runtime_error("no memory");
                if (one.rewriting == Rewriting::gives_nothing) return {};
                return kept[static_cast<int>(kept.size())] = "[" + whole + "]";
            });
        check(taken == one.taken, one.label + ": whether it was taken");
        same(compiled(input), one.wanted, one.label);
        // Once for each piece and once for the end: the game's reader is not asked again after that.
        check(pieces.calls == one.pieces.size() + 1, one.label + ": its reader was called " + std::to_string(pieces.calls) + " times");
    }
    // What a script that was read to its end is read from: the end, each time, said in the 32 bits the game's Lua counts in.
    for (int again = 0; again < 2; ++again) {
        auto size = ~std::uint64_t{};
        check(!lua_script_input::nothing_more(&lua, nullptr, &size) && size == 0xffffffff00000000ULL, "a script that was read has no more");
    }
    // One the parser has begun on is not touched, and its reader is not called.
    Pieces pieces{{"board script"}, 0, 0};
    const std::string begun = "rest of a piece";
    lua_script_input::Input input{static_cast<std::uint32_t>(begun.size()), 0, begun.data(), &read_piece, &pieces, &lua};
    Parser parser{&input, {}};
    const auto trust = [](lua_script_input::Reader) { return true; };
    const auto want = [](std::string_view) { return true; };
    const auto same_text = [](std::string) -> std::string_view { return "changed"; };
    lua_script_input::Buffer saved;
    check(!lua_script_input::read_ahead(&lua, &parser, saved, trust, want, same_text) && !pieces.calls && input.text == begun.data(),
          "an input that has text in it is left alone");
    check(!lua_script_input::read_ahead(&lua, nullptr, saved, trust, want, same_text), "no parser is no script");
}

void split_loader() {
    int lua{};
    const std::string script = board_script;
    const auto trust = [](lua_script_input::Reader reader) { return reader == &read_piece; };
    const auto read = [&](std::vector<std::string> parts, std::string_view name, std::size_t fail_at, bool wrapped,
                          std::size_t expected_calls = 0) {
        Pieces pieces{std::move(parts)};
        lua_script_input::Input input{0, 0, nullptr, &read_piece, &pieces, &lua};
        Parser parser{&input, {}};
        lua_script_input::Buffer saved;
        std::string rewritten;
        const bool taken = lua_script_input::read_ahead(
            &lua, &parser, saved, trust,
            [&](std::string_view prefix) { return board_loader_script::probe(prefix, name); },
            [&](const std::string &text) -> std::string_view {
                if (!board_loader_script::recognise(text)) return {};
                return rewritten = board_loader_script::with_shapes(text);
            },
            [&](std::string &text, std::string_view piece) {
                if (pieces.calls == fail_at) throw std::bad_alloc{};
                lua_script_input::append_text(text, piece);
            });
        check(taken == wrapped, "only a complete board loader is wrapped");
        if (fail_at) check(pieces.calls == fail_at, "a failed append stops before the reader can overwrite its piece");
        if (name == "@menu.lua") check(pieces.calls == 1, "an unrelated script is still read lazily");
        if (expected_calls) check(pieces.calls == expected_calls, "an ambiguous script is only probed up to the limit");
        const auto result = compiled(input);
        check(pieces.calls == pieces.pieces.size() + 1, "every piece and EOF are read once");
        return result;
    };
    const std::string ask = "known['rs_0123456789abcdef_deck_gen_popsicle'] = true return build(board('reskate_shape_0123456789abcdef'))";
    for (const auto* name : {"", "@mods/Boards.lua", "@assets/SkateboardLoader.lua"}) {
        for (const auto split : {std::size_t{1}, script.find("CommonWheel"), script.find("loadAsset"),
                                 script.find("CommonDeck") + 3, script.find("local Common")}) {
            const auto result = read({script.substr(0, split), script.substr(split)}, name, 0, true);
            check(run(result, ask).starts_with("rs_0123456789abcdef_deck_gen_popsicle "), "the split loader asks for the shape's deck");
        }
        std::vector<std::string> bytes;
        for (const char c : script) bytes.emplace_back(1, c);
        same(read(std::move(bytes), name, 0, true), board_loader_script::with_shapes(script), "one-byte reads lost the board loader");
    }
    const std::string long_comment = "--" + std::string(8192, 'x') + "\n";
    same(read({"-", long_comment.substr(1), "return 42"}, "@mods/Other.lua", 0, false, 2),
         long_comment + "return 42", "a probe that stops in a piece returns it in full and leaves the rest for Lua");
    same(read({"-", script.substr(1), long_comment}, "@mods/Boards.lua", 0, true),
         board_loader_script::with_shapes(script + long_comment), "a loader recognised in the prefix can exceed the probe limit");
    same(read({"-", script.substr(1, 5), script.substr(6)}, {}, 2, false), script, "a failed probe replays the piece it could not keep");
    same(read({"return ", "123"}, "@menu.lua", 0, false), "return 123", "an unrelated script is unchanged");
    same(read({"function loader.loadAsset()", " end"}, "@menu.lua", 0, false),
         "function loader.loadAsset() end", "another named loader stays lazy");
    same(read({"local loader = {}\n", "return loader"}, "SkateboardLoader.lua", 0, false),
         "local loader = {}\nreturn loader", "a name alone cannot cause a rewrite");
    const auto split = script.find("CommonWheel") + std::strlen("CommonWheel");
    for (const auto fail : {1u, 2u, 3u})
        same(read({script.substr(0, split), script.substr(split, 5), script.substr(split + 5)}, {}, fail, false),
             script, "a failed append replays every original byte, including the piece just read");
}
} // namespace

int main() {
    try {
        shapes();
        scripts();
        reading();
        split_loader();
    } catch (const std::exception &failure) {
        std::cerr << "FAIL: " << failure.what() << '\n';
        ++failures;
    }
    if (!failures) std::cout << "The board script asks for a board's shape first.\n";
    return failures ? 1 : 0;
}
