#include "plugin_upload.h"
#include <array>
#include <fstream>
#ifdef _WIN32
#include <Windows.h>
#include <bcrypt.h>
#endif

namespace dingosdk::plugins::upload {
std::string read_part(const std::filesystem::path& file, std::uint64_t offset, std::uint64_t length, std::string& out) {
    out.clear();
    if (length > most_part) return "at most 128 MB of a file is sent in one request";
    std::error_code error;
    const auto size = std::filesystem::file_size(file, error);
    if (error) return "the file to send cannot be read";
    if (offset > size || length > size - offset) return "the file to send no longer holds that part";
    std::ifstream in(file, std::ios::binary);
    if (!in || !in.seekg(static_cast<std::streamoff>(offset))) return "the file to send cannot be read";
    out.resize(static_cast<std::size_t>(length));
    if (length && !in.read(out.data(), static_cast<std::streamsize>(length))) return "the file to send cannot be read";
    return {};
}

std::string content_md5(std::string_view bytes) {
#ifdef _WIN32
    std::array<unsigned char, 16> digest{};
    if (BCryptHash(BCRYPT_MD5_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                   static_cast<ULONG>(bytes.size()), digest.data(), static_cast<ULONG>(digest.size())) != 0)
        return {};
    constexpr char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < digest.size(); i += 3) {
        const unsigned a = digest[i], b = i + 1 < digest.size() ? digest[i + 1] : 0, c = i + 2 < digest.size() ? digest[i + 2] : 0;
        const unsigned n = (a << 16) | (b << 8) | c;
        out += letters[n >> 18];
        out += letters[(n >> 12) & 63];
        out += i + 1 < digest.size() ? letters[(n >> 6) & 63] : '=';
        out += i + 2 < digest.size() ? letters[n & 63] : '=';
    }
    return out;
#else
    (void)bytes;
    return {};
#endif
}
}
