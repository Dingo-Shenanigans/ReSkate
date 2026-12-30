#include "board_loader_script.h"
#include "Engine/Core/Text/ascii.h"
#include "Engine/Vfs/board_shape_names.h"
#include <algorithm>

namespace dingosdk::board_loader_script {
namespace {
// The script becomes a function of its own on the same first line: its line numbers, its locals and what it is given
// ("...") stay as they were.
constexpr std::string_view opening = "local reskateLoader = (function(...) ";
// (Lua 5.2, the game's, and Luau, the tests', both run this.)
constexpr std::string_view closing = R"lua(
end)(...)
if type(reskateLoader) == "table" and type(reskateLoader.loadAsset) == "function" and type(pcall) == "function" and
    type(setmetatable) == "function" and type(ipairs) == "function" and type(string) == "table" then
    local plainLoad = reskateLoader.loadAsset
    -- What `changed` holds, and for everything else what `original` does.
    local function view(original, changed)
        return setmetatable(changed, {__index = original})
    end
    local function withShape(args, shape)
        -- The shape's copy of an asset where there is one, else the asset itself.
        local function own(name, usual)
            local leaf = usual
            if type(name) == "string" then leaf = string.match(string.lower(name), "([^/]+)$") end
            if leaf == nil then return name end
            local copy = "$ASSET" .. shape .. "_" .. leaf
            if findBundleRefTableFromAsset(copy) ~= nil then return copy end
            return name
        end
        local recipe, common = args.Recipe, args.CommonAssets
        local assets = recipe.assets
        local parts = {}
        for _, slot in ipairs({"GripColor1", "BottomArt", "Truck", "WheelColor"}) do
            local part = assets[slot]
            if part ~= nil then
                parts[slot] = view(part, {
                    ObjectBlueprint = own(part.ObjectBlueprint),
                    AppearanceShaderPreset = own(part.AppearanceShaderPreset),
                })
            end
        end
        return view(args, {
            Recipe = view(recipe, {assets = view(assets, parts)}),
            CommonAssets = view(common, {
                CommonDeck = own(common.CommonDeck, "deck_gen_popsicle"),
                CommonWheel = own(common.CommonWheel, "wheel_gen_classic"),
            }),
        })
    end
    reskateLoader.loadAsset = function(args)
        -- A board that wears no shape is built as if none of this were here, and so is one this cannot make out.
        local read, shape = pcall(function()
            return string.match(string.lower(args.Recipe.assets.GripPattern.Texture), "$CUTOUT(%x+)$")
        end)
        if read and shape ~= nil then
            local made, shaped = pcall(withShape, args, shape)
            if made then args = shaped end
        end
        return plainLoad(args)
    end
end
return reskateLoader
)lua";

std::string filled(std::string text, std::string_view mark, std::string_view with) {
    for (auto at = text.find(mark); at != std::string::npos; at = text.find(mark, at + with.size())) text.replace(at, mark.size(), with);
    return text;
}
} // namespace

std::optional<bool> probe(std::string_view prefix, std::string_view name) noexcept {
    if (prefix.starts_with(opening) || prefix.starts_with('\x1b')) return false;
    if (name.starts_with('@') || name.starts_with('=')) name.remove_prefix(1);
    const auto slash = name.find_last_of("/\\");
    if (slash != std::string_view::npos) name.remove_prefix(slash + 1);
    const auto lower = [](char c) { return ascii_lower(c); };
    if (std::ranges::equal(name, std::string_view("skateboardloader.lua"), {}, lower)) return true;
    if (prefix.find("CommonDeck") != std::string_view::npos || prefix.find("CommonWheel") != std::string_view::npos) return true;
    // A mod's loader can have any name or none. Other named loaders also define
    // loadAsset, so that alone is not enough to read an entire file.
    const bool named = name.size() >= 4 && std::ranges::equal(name.substr(name.size() - 4), std::string_view(".lua"), {}, lower);
    if (!named && (prefix.find("loadAsset") != std::string_view::npos || prefix.find("local loader") != std::string_view::npos ||
                   prefix.find("function loader") != std::string_view::npos)) return true;
    // Leave simple return chunks and other files' bare function declarations to Lua.
    // A partial token, comments or module setup may precede the first board name.
    const auto begin = prefix.find_first_not_of(" \t\r\n");
    if (begin != std::string_view::npos) {
        const auto start = prefix.substr(begin);
        if (start.starts_with("return ") || (named && start.starts_with("function "))) return false;
    }
    return std::nullopt;
}

bool recognise(std::string_view text) noexcept {
    return text.find("CommonDeck") != std::string_view::npos && text.find("CommonWheel") != std::string_view::npos &&
           text.find("loadAsset") != std::string_view::npos && !text.starts_with(opening);
}

std::string with_shapes(std::string_view text) {
    // (A text kept with its terminator would end in a character Lua cannot read.)
    while (text.ends_with('\0')) text.remove_suffix(1);
    return std::string(opening) + std::string(text) +
           filled(filled(std::string(closing), "$ASSET", mods::board_shape_asset_prefix), "$CUTOUT", mods::board_shape_cutout_prefix);
}
} // namespace dingosdk::board_loader_script
