#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

// A web request whose body is part of a file (reskate.http.request's body_file): read on the
// request's own thread, with its Content-MD5 when the plugin asked for one.
namespace dingosdk::plugins::upload {
// The most one request sends from a file.
inline constexpr std::uint64_t most_part = 128u << 20;
// `length` bytes of `file` from `offset` into `out`. Empty when done, else why not (the file is
// gone, or no longer holds that part).
std::string read_part(const std::filesystem::path& file, std::uint64_t offset, std::uint64_t length, std::string& out);
// The base64 of the bytes' MD5, as the Content-MD5 header has it. Empty where it cannot be made
// (not Windows).
std::string content_md5(std::string_view bytes);
}
