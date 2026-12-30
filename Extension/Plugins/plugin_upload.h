#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

// A web request whose body is part of a file (reskate.http.request's body_file): read on the
// request's own thread a piece at a time, never all of it in memory, with its Content-MD5 when the
// plugin asked for one.
namespace dingosdk::plugins::upload {
// The most one request sends from a file.
inline constexpr std::uint64_t most_part = 1024ull << 20;
// A piece of it at a time.
inline constexpr std::size_t piece = 1u << 20;
// `length` bytes of `file` from `offset`, handed to `each` a piece at a time (false from it stops).
// Empty when done, else why not (the file is gone, or no longer holds that part).
std::string each_piece(const std::filesystem::path& file, std::uint64_t offset, std::uint64_t length,
                       const std::function<bool(std::string_view)>& each);
// The base64 of the part's MD5, as the Content-MD5 header has it, read the same way. Empty where it
// cannot be made (not Windows, or the file cannot be read), or when `cancelled` is set meanwhile.
std::string content_md5(const std::filesystem::path& file, std::uint64_t offset, std::uint64_t length,
                        const std::atomic<bool>* cancelled = nullptr);
}
