// The file work of reskate.videos (export_videos.h), apart from the game and its logging: the tests run it on a folder of
// their own (plugin_tests.cpp), export_videos.cpp on threads of its own.
#include "export_videos.h"
#include "Engine/Core/Platform/path_text.h"
#include <windows.h>
#include <format>

namespace dingosdk::export_videos {
namespace {
namespace fs = std::filesystem;
bool taken(const fs::path& target) {
    std::error_code error;
    if (fs::exists(target, error)) return true;
    auto part = target;
    part += L".part";
    return fs::exists(part, error);
}
// A call of Windows' on a file, tried again while the file is held, for a second or so: an antivirus or a search indexer
// opens a video just written (the copy, or the game's own) for a moment, and a rename or a delete is refused while it
// holds the file, with a sharing violation, or with "access denied" (error 5) when the file is waiting to be deleted or is
// held in some antivirus modes. The same three errors the launcher's install waits out (Launcher/mod_manager.cpp
// move_unpacked); a real "access denied" is told a second later. The call's own result, GetLastError its last error.
template <class Step> bool when_shared(Step step) {
    for (int attempt = 0;; ++attempt) {
        if (step()) return true;
        const DWORD code = GetLastError();
        if ((code != ERROR_SHARING_VIOLATION && code != ERROR_LOCK_VIOLATION && code != ERROR_ACCESS_DENIED) || attempt == 9) {
            SetLastError(code);
            return false;
        }
        Sleep(100);
    }
}
} // namespace

fs::path free_name(const fs::path& folder, const fs::path& name) {
    auto target = folder / name;
    for (int n = 2; taken(target) && n < 1000; ++n) target = folder / (name.stem().wstring() + std::format(L" ({})", n) + name.extension().wstring());
    return target;
}

bool let_go(const fs::path& path) {
    // Sharing reads alone: a handle the game writes through refuses this open (it has an access this does not share), and
    // while this handle is open, a moment, an open of the game's that reads is shared and one that writes is refused.
    // Sharing writes too would hide a writer from this check, so the moment is kept short instead (the handle is closed
    // at once, and list() asks twice a second at most, for the videos written lately alone).
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    CloseHandle(file);
    return true;
}

Moved move_file(const fs::path& source, const fs::path& folder, bool copy) {
    Moved result{path_utf8(source.filename()), {}, {}};
    std::error_code error;
    fs::create_directories(folder, error);
    auto target = free_name(folder, source.filename());
    DWORD code = 0;
    if (!copy) {
        // On the same drive a rename is atomic: the file is whole under its real name or not there at all (and never over a
        // file: a name taken meanwhile is tried again with the next free one).
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (attempt) target = free_name(folder, source.filename());
            if (when_shared([&] { return MoveFileExW(source.c_str(), target.c_str(), 0) != 0; })) {
                result.to = path_utf8(target.filename());
                return result;
            }
            code = GetLastError();
            if (code != ERROR_ALREADY_EXISTS && code != ERROR_FILE_EXISTS) break;
        }
        copy = code == ERROR_NOT_SAME_DEVICE;
    }
    if (copy) {
        // Another drive: copy under <name>.part, so that a game closed mid-copy leaves no partial video under a real name;
        // write the copy through to the disk (CopyFileExW does not, and MOVEFILE_WRITE_THROUGH flushes the rename alone, so
        // after a power cut the file could stand under its real name with its contents not yet written while the game's was
        // gone); then rename it whole and only then delete the game's file.
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (attempt) target = free_name(folder, source.filename()); // (the name was taken meanwhile)
            auto part = target;
            part += L".part";
            if (!CopyFileExW(source.c_str(), part.c_str(), nullptr, nullptr, nullptr, COPY_FILE_FAIL_IF_EXISTS)) {
                code = GetLastError();
                if (code == ERROR_FILE_EXISTS || code == ERROR_ALREADY_EXISTS) continue;
                when_shared([&] { return DeleteFileW(part.c_str()) != 0; });
                break;
            }
            {
                // The flush needs a handle with write access, and shares everything: a program that has the new file open
                // meanwhile (an antivirus, an indexer) must not fail the move, and its own open must not be refused.
                HANDLE file = INVALID_HANDLE_VALUE;
                const bool written = when_shared([&] {
                                         file = CreateFileW(part.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                                         return file != INVALID_HANDLE_VALUE;
                                     }) &&
                                     FlushFileBuffers(file);
                if (!written) code = GetLastError();
                if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
                if (!written) {
                    when_shared([&] { return DeleteFileW(part.c_str()) != 0; });
                    break;
                }
            }
            if (when_shared([&] { return MoveFileExW(part.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH) != 0; })) { // (never over a file)
                result.to = path_utf8(target.filename());
                // The plugin is told too (`to` and `why` both): the game still lists the video, and a second move of it
                // would make a " (2)" copy.
                if (!when_shared([&] { return DeleteFileW(source.c_str()) != 0; }))
                    result.why = std::format("it was copied there, but the game's file could not be deleted (error {})", GetLastError());
                return result;
            }
            code = GetLastError();
            when_shared([&] { return DeleteFileW(part.c_str()) != 0; });
            if (code != ERROR_ALREADY_EXISTS && code != ERROR_FILE_EXISTS) break;
        }
    }
    result.why = std::format("Windows could not move it (error {})", code);
    return result;
}

std::vector<std::string> remove_left_parts_in(const fs::path& folder) {
    std::vector<std::string> removed;
    std::error_code error;
    if (!fs::is_directory(folder, error)) return removed;
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        const auto name = path_utf8(it->path().filename());
        std::error_code kind;
        if (!left_part_name(name) || !it->is_regular_file(kind)) continue;
        if (fs::remove(it->path(), kind)) removed.push_back(name);
    }
    return removed;
}
} // namespace dingosdk::export_videos
