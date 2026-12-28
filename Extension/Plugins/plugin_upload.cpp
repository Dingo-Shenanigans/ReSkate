#include "plugin_upload.h"
#include <algorithm>
#include <array>
#include <fstream>
#ifdef _WIN32
#include <Windows.h>
#include <bcrypt.h>
#endif

namespace dingosdk::plugins::upload {
std::string each_piece(const std::filesystem::path& file, std::uint64_t offset, std::uint64_t length,
                       const std::function<bool(std::string_view)>& each) {
    if (length > most_part) return "at most 1 GB of a file is sent in one request";
    std::error_code error;
    const auto size = std::filesystem::file_size(file, error);
    if (error) return "the file to send cannot be read";
    if (offset > size || length > size - offset) return "the file to send no longer holds that part";
    std::ifstream in(file, std::ios::binary);
    if (!in || !in.seekg(static_cast<std::streamoff>(offset))) return "the file to send cannot be read";
    std::string buffer(static_cast<std::size_t>(std::min<std::uint64_t>(length, piece)), '\0');
    for (std::uint64_t left = length; left > 0;) {
        const auto now = static_cast<std::size_t>(std::min<std::uint64_t>(left, piece));
        if (!in.read(buffer.data(), static_cast<std::streamsize>(now))) return "the file to send cannot be read";
        if (!each(std::string_view(buffer.data(), now))) return "it could not be sent";
        left -= now;
    }
    return {};
}

std::string content_md5(const std::filesystem::path& file, std::uint64_t offset, std::uint64_t length, const std::atomic<bool>* cancelled) {
#ifdef _WIN32
    BCRYPT_HASH_HANDLE hash{};
    if (BCryptCreateHash(BCRYPT_MD5_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0) != 0) return {};
    const auto why = each_piece(file, offset, length, [&](std::string_view bytes) {
        if (cancelled && cancelled->load()) return false;
        return BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())), static_cast<ULONG>(bytes.size()), 0) == 0;
    });
    std::array<unsigned char, 16> digest{};
    const bool done = why.empty() && BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) == 0;
    BCryptDestroyHash(hash);
    if (!done) return {};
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
    (void)file, (void)offset, (void)length, (void)cancelled;
    return {};
#endif
}
}
