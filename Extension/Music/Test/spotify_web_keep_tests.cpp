#include "Extension/Music/spotify_web_keep.h"
#include <cstdio>
#include <map>
#include <set>

using dingosdk::spotify_web::Keeping;
using dingosdk::spotify_web::keep_file;
using dingosdk::spotify_web::read_kept_file;

namespace {
using Path = std::filesystem::path;
// A disk whose steps can be made to fail.
struct Disk {
    std::map<Path, std::string> files;
    std::set<Path> no_replace_to; // these cannot be replaced (held open by another)
    std::set<Path> no_remove;     // nor these removed
    bool full{};                  // a write is cut short
    bool garbles{};               // a write says it went well, and did not

    bool write(const Path& path, std::string_view text) {
        if (full) {
            files[path] = std::string(text.substr(0, text.size() / 2));
            return false;
        }
        files[path] = garbles ? std::string(text.substr(0, text.size() / 2)) : std::string(text);
        return true;
    }
    std::optional<std::string> read(const Path& path) const {
        const auto found = files.find(path);
        return found == files.end() ? std::nullopt : std::optional(found->second);
    }
    bool replace(const Path& from, const Path& to) {
        const auto found = files.find(from);
        if (found == files.end() || no_replace_to.contains(to)) return false;
        files[to] = std::move(found->second);
        files.erase(from);
        return true;
    }
    void remove(const Path& path) {
        if (!no_remove.contains(path)) files.erase(path);
    }
};
// A sign-in as it is read: whole ones end as they should, and the newer copies are only taken
// when this account can read them ("sealed-by-another" cannot be).
struct Read {
    std::string text;
    bool operator()(const std::string& kept, bool newer) {
        if (!kept.ends_with("}")) return false;
        if (newer && kept.find("sealed-by-another") != std::string::npos) return false;
        text = kept;
        return true;
    }
};
} // namespace

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        if (!ok) { std::printf("FAIL: %s\n", message); ++failures; }
    };
    const Path file = "spotify.json", staged = "spotify.json.new", writing = "spotify.json.tmp";
    const std::string t0 = "{token-0}", t1 = "{token-1}", t2 = "{token-2}", t3 = "{token-3}";
    const auto restart = [&](Disk& disk) {
        Read read;
        return read_kept_file(disk, file, read) ? read.text : std::string();
    };

    {
        // As it goes: the file is the new one, and nothing is left beside it.
        Disk disk;
        check(keep_file(disk, file, t0) == Keeping::in_place && disk.files == std::map<Path, std::string>{{file, t0}}, "kept: in the file, with nothing beside it");
        check(keep_file(disk, file, t1) == Keeping::in_place && disk.files == std::map<Path, std::string>{{file, t1}}, "kept again: the file is the newer");
        check(restart(disk) == t1, "read at the next start");
        Disk none;
        check(restart(none).empty(), "nothing kept: nothing read");
    }
    {
        // The second review's two failures in a row (2026-12-12). Spotify gives token 1 and takes
        // token 0 back; the file cannot be replaced, so token 1 waits beside it. Then token 2
        // cannot be written (the disk is full). Token 1 is still the one read at the next start.
        Disk disk;
        keep_file(disk, file, t0);
        disk.no_replace_to.insert(file);
        check(keep_file(disk, file, t1) == Keeping::beside && disk.files == std::map<Path, std::string>{{file, t0}, {staged, t1}}, "the file cannot be replaced: the new one is whole beside it, and the file as it was");
        disk.full = true;
        check(keep_file(disk, file, t2) == Keeping::not_written, "the next cannot be written");
        check(disk.files == std::map<Path, std::string>{{file, t0}, {staged, t1}}, "and what was kept is all as it was: the one beside the file is not removed");
        disk.full = false;
        disk.no_replace_to.clear();
        check(restart(disk) == t1, "the next start reads the one beside the file, the newest that is whole");
        check(disk.files == std::map<Path, std::string>{{file, t1}}, "and puts it in the file's place");
        check(restart(disk) == t1, "where it is read from after that");
    }
    {
        // The same with the cut-short copy left lying (it could not be removed either), and a
        // write that says it went well but did not: neither is ever read for the sign-in.
        Disk disk;
        keep_file(disk, file, t0);
        disk.no_replace_to.insert(file);
        keep_file(disk, file, t1);
        disk.full = true;
        disk.no_remove.insert(writing);
        check(keep_file(disk, file, t2) == Keeping::not_written && disk.files.contains(writing) && disk.files.at(staged) == t1, "cut short and not removable: left, with the one beside the file untouched");
        check(restart(disk) == t1, "passed over at the next start for the newest that is whole");
        disk.full = false;
        disk.garbles = true;
        check(keep_file(disk, file, t2) == Keeping::not_written && disk.files.at(staged) == t1, "written wrong with no error said: found when it is read back, before anything is replaced");
        disk.garbles = false;
        disk.no_remove.clear();
        check(keep_file(disk, file, t3) == Keeping::beside && disk.files == std::map<Path, std::string>{{file, t0}, {staged, t3}}, "the next that is written whole takes the place beside the file");
        check(restart(disk) == t3, "and is the one read");
    }
    {
        // Twice the file cannot be replaced: the second takes the first's place beside it.
        Disk disk;
        keep_file(disk, file, t0);
        disk.no_replace_to.insert(file);
        keep_file(disk, file, t1);
        check(keep_file(disk, file, t2) == Keeping::beside && disk.files == std::map<Path, std::string>{{file, t0}, {staged, t2}}, "a second that cannot replace the file: the newer is beside it");
        check(restart(disk) == t2 && disk.files == std::map<Path, std::string>{{file, t0}, {staged, t2}}, "read from there while the file still cannot be replaced, and left there");
        // Nor the one beside it: the newest stays where it was written, and is read from there.
        disk.no_replace_to.insert(staged);
        check(keep_file(disk, file, t3) == Keeping::unplaced && disk.files == std::map<Path, std::string>{{file, t0}, {staged, t2}, {writing, t3}}, "neither can be replaced: whole where it was written, the others as they were");
        check(restart(disk) == t3, "and read from there");
        disk.no_replace_to.clear();
        check(restart(disk) == t3 && disk.files == std::map<Path, std::string>{{file, t3}}, "moved all the way into the file's place once it can be");
    }
    {
        // A newer copy this Windows account cannot read is passed over for the file itself; the
        // file is taken as it is.
        Disk disk;
        disk.files[file] = t0;
        disk.files[staged] = "{sealed-by-another}";
        check(restart(disk) == t0 && disk.files.contains(staged), "a copy beside the file that cannot be read: the file is");
        Disk only;
        only.files[file] = "{sealed-by-another}";
        check(restart(only) == "{sealed-by-another}", "the file itself is taken as it is");
        Disk cut;
        cut.files[file] = "{token";
        check(restart(cut).empty(), "a file cut short holds no sign-in");
    }

    if (failures == 0) std::printf("spotify_web_keep: all passed\n");
    return failures == 0 ? 0 : 1;
}
