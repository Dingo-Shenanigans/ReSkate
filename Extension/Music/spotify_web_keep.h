#pragma once
#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

// How the player's Spotify sign-in is kept in its file, and read from it (spotify_web.cpp), so
// that one that could not be kept is never the end of the one kept before.
//
// Spotify may give a new token with each renewal and take the old one back, so the newest that
// was written whole is the one to read, and no step of keeping the next may spoil it. There are
// three places, the newest that is whole first:
//   <file>.tmp   the one being written. Written and read back before anything else is touched;
//                one that is cut short is removed, and is passed over when read (it does not
//                parse) if it could not be.
//   <file>.new   one written whole that could not be put in the file's place.
//   <file>       the file.
// A whole .tmp takes the .new's place (so the .new is never older than the file once the file
// is replaced: it is the same copy moved on), and that takes the file's. Each step leaves the
// newest whole copy before the older ones in that order, wherever it stops. (What is not kept
// safe: a .tmp left whole because neither of the other two could be replaced is written over
// by the next one kept, there being no fourth place.)
//
// The .new was written to directly, and removed when writing it failed: a second sign-in that
// could not be written took with it the first, which was waiting there because it could not be
// put in the file's place, and the file itself held a token Spotify had taken back (the second
// review of 2026-12-12).
//
// `Files` is the disk, or a stand-in for it in the tests:
//   bool write(path, text)                 whether all of it was written and the file closed
//   std::optional<std::string> read(path)  none when it cannot be opened
//   bool replace(from, to)                 puts `from` in `to`'s place (whether or not `to` is there)
//   void remove(path)
namespace dingosdk::spotify_web {

inline constexpr wchar_t writing_suffix[] = L".tmp";
inline constexpr wchar_t staged_suffix[] = L".new";

// The three places, newest first.
inline std::array<std::filesystem::path, 3> kept_copies(const std::filesystem::path& file) {
    auto writing = file, staged = file;
    writing += writing_suffix;
    staged += staged_suffix;
    return {std::move(writing), std::move(staged), file};
}

enum class Keeping {
    in_place,    // it is the file
    beside,      // it is whole in the .new: the file could not be replaced
    unplaced,    // it is whole in the .tmp: not even the .new could be
    not_written, // it could not be written whole: what was kept before is all as it was
};
template <class Files> Keeping keep_file(Files& files, const std::filesystem::path& file, std::string_view text) {
    const auto [writing, staged, primary] = kept_copies(file);
    if (!files.write(writing, text) || files.read(writing) != text) {
        files.remove(writing);
        return Keeping::not_written;
    }
    if (!files.replace(writing, staged)) return Keeping::unplaced;
    if (!files.replace(staged, primary)) return Keeping::beside;
    return Keeping::in_place;
}

// The newest copy that `usable` takes (asked of each in turn with its text, and whether it is
// a newer one than the file itself), moved on towards the file's place as far as it will go.
// Whether there was one.
template <class Files, class Usable> bool read_kept_file(Files& files, const std::filesystem::path& file, Usable&& usable) {
    const auto copies = kept_copies(file);
    for (std::size_t i = 0; i < copies.size(); ++i) {
        const auto text = files.read(copies[i]);
        if (!text || !usable(*text, i + 1 < copies.size())) continue;
        for (std::size_t at = i; at + 1 < copies.size(); ++at)
            if (!files.replace(copies[at], copies[at + 1])) break;
        return true;
    }
    return false;
}

} // namespace dingosdk::spotify_web
