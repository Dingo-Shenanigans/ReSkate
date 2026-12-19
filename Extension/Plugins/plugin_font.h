#pragma once
#include "plugin_ui.h"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A plugin's own fonts (its manifest's "fonts") for the texts it draws on the overlay: a font file's
// metrics, which measure a text, and its glyphs as grey coverage, which draw it. A plugin's font is
// untrusted, so Windows alone reads it: DirectWrite, given the file's bytes from memory
// (plugin_font_directwrite.h, which reskate.picture's texts use too). Nothing of ours, and not Dear
// ImGui's stb_truetype, parses one. Windows only (plugin_font.cpp).
namespace dingosdk::plugins::font {
// Fonts held in memory, never written to disk: the game's own faces (Extension/UI/Overlay/game_faces.h),
// which are licensed and so are not left loose on a player's disk. Each is named by a key in this
// scheme, given wherever a font file's path is taken below, and its bytes come from here alone: such a
// key is never looked up on disk, even where it would name a file (Windows reads "a:b" as a stream of
// the file "a"). A plugin's own font files are full paths, which never start with it.
inline constexpr std::string_view memory_scheme = "reskate-memory:";
bool memory_key(const std::filesystem::path& file) noexcept;
// A font's bytes held under `key` (one of the scheme), in place of any held before; each holding has a
// generation of its own, so a font held again is read again. Any thread.
void hold_memory_font(std::string_view key, std::shared_ptr<const std::string> bytes);
// The bytes held under `key`, or nothing.
std::shared_ptr<const std::string> memory_font(std::string_view key);
// The generation of the bytes held under `key` (never 0), or 0 when none are.
std::uint64_t memory_font_generation(std::string_view key);

// A font file's metrics as plugin_ui.h's FontMetrics (`own`): at size 1, each character's advance
// with no kerning, the box of each of the characters 32 to 127, which of those the font lacks, and
// every character past 127 it has (at most 65536). The size is a line's height, the font's ascent
// and descent together, as the menus' fonts' sizes are. Nothing for a file DirectWrite does not read
// as a font. Read once a file and kept, and read again when the file's time or size has changed (a
// memory key's: its generation and size).
// Any thread.
std::shared_ptr<const plugin_ui::detail::FontMetrics> metrics(const std::filesystem::path& file);
// The same when they have been read already, without looking at the file: nothing otherwise.
std::shared_ptr<const plugin_ui::detail::FontMetrics> known_metrics(const std::filesystem::path& file);

// One glyph as DirectWrite draws it with its pen at (0, 0) on the baseline: grey coverage, a byte a
// pixel, `width` x `height` of them, the box's top left at (`left`, `top`) from the pen (y downward).
struct Coverage {
    // blank: nothing to draw (a space). missing: the font has no glyph for it, or one too large to keep.
    enum class Kind : std::uint8_t { drawn, blank, missing } kind{Kind::missing};
    std::uint32_t code{};
    int left{}, top{}, width{}, height{};
    std::vector<std::uint8_t> grey;
};
// The glyphs of `codes` in a font file at `size` pixels a line, one for each code and in their order;
// one wider or taller than `most_side` pixels is missing. False when the font cannot be read. Greys
// are antialiased coverage, never ClearType's. Any thread, one call at a time.
bool rasterise(const std::filesystem::path& file, float size, std::span<const std::uint32_t> codes, int most_side, std::vector<Coverage>& out);
}
