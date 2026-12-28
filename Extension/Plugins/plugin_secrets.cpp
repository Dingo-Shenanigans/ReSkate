#include "plugin_secrets.h"
#include "Engine/Core/Json/json.h"
#include <fstream>
#include <iterator>
#ifdef _WIN32
#include <Windows.h>
#include <dpapi.h>
#endif

namespace dingosdk::plugins::secrets {
namespace {
constexpr std::size_t most_file = 256u << 10;

// The sign-ins kept: none when there is no file yet; nothing at all when there is one that cannot be
// opened or read (another program has it open, or it was cut short), so that a set or forget never
// writes over the others.
std::optional<Json> read(const std::filesystem::path& file) {
    try {
        std::error_code error;
        if (!std::filesystem::exists(file, error)) return error ? std::nullopt : std::optional<Json>(Json::object());
        std::ifstream in(file, std::ios::binary);
        if (!in) return std::nullopt;
        std::string text(most_file + 1, '\0');
        in.read(text.data(), static_cast<std::streamsize>(text.size()));
        text.resize(static_cast<std::size_t>(in.gcount()));
        if (text.size() > most_file) return std::nullopt;
        auto json = Json::parse(text, {most_file, 4, 1024});
        if (!json.is_object()) return std::nullopt;
        return json;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

// Whole or not at all: beside it, then moved into place.
std::string write(const std::filesystem::path& file, const Json& json) {
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    auto temporary = file;
    temporary += ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        const auto text = json.dump();
        if (!out || !out.write(text.data(), static_cast<std::streamsize>(text.size()))) return "it cannot be written";
    }
    std::filesystem::rename(temporary, file, error);
    if (error) {
        std::filesystem::remove(temporary, error);
        return "it cannot be written";
    }
    return {};
}

[[maybe_unused]] std::string to_hex(const unsigned char* data, std::size_t size) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        out += digits[data[i] >> 4];
        out += digits[data[i] & 15];
    }
    return out;
}

[[maybe_unused]] std::string from_hex(std::string_view text) {
    const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    std::string out;
    if (text.size() % 2) return out;
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const int high = digit(text[i]), low = digit(text[i + 1]);
        if (high < 0 || low < 0) return {};
        out += static_cast<char>(high * 16 + low);
    }
    return out;
}

#ifdef _WIN32
DATA_BLOB blob(std::string_view bytes) {
    return {static_cast<DWORD>(bytes.size()), reinterpret_cast<BYTE*>(const_cast<char*>(bytes.data()))};
}
std::string protect(std::string_view value, std::string_view plugin) {
    DATA_BLOB in = blob(value), entropy = blob(plugin), out{};
    if (!CryptProtectData(&in, L"ReSkate plugin sign-in", &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    auto hex = to_hex(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return hex;
}
std::string unprotect(std::string_view hex, std::string_view plugin) {
    const auto bytes = from_hex(hex);
    if (bytes.empty()) return {};
    DATA_BLOB in = blob(bytes), entropy = blob(plugin), out{};
    if (!CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    std::string value(reinterpret_cast<const char*>(out.pbData), out.cbData); // (wiped by Secret)
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return value;
}
#else
std::string protect(std::string_view, std::string_view) { return {}; }
std::string unprotect(std::string_view, std::string_view) { return {}; }
#endif
}

std::string set(const std::filesystem::path& file, std::string_view plugin, std::string_view name, const Secret& secret) {
    const auto data = protect(secret.value, plugin);
    if (data.empty()) return "a sign-in cannot be kept here";
    auto kept = read(file);
    if (!kept) return "the sign-ins kept cannot be read now";
    auto& json = *kept;
    if (!json.contains(std::string(name)) && json.items().size() >= most_secrets) return "a plugin keeps at most 8 sign-ins";
    auto hosts = Json::array();
    for (const auto& host : secret.hosts) hosts.push_back(host);
    auto record = Json::object();
    record["hosts"] = std::move(hosts);
    record["data"] = data;
    json[name] = std::move(record);
    return write(file, json);
}

std::optional<Secret> get(const std::filesystem::path& file, std::string_view plugin, std::string_view name) {
    const auto kept = read(file);
    if (!kept) return std::nullopt;
    const auto& json = *kept;
    const std::string key(name);
    if (!json.contains(key)) return std::nullopt;
    const auto& record = json.at(key);
    if (!record.is_object() || !record.contains("data") || !record.at("data").is_string() || !record.contains("hosts") ||
        !record.at("hosts").is_array())
        return std::nullopt;
    Secret secret;
    secret.sealed = record.at("data").string();
    secret.value = unprotect(secret.sealed, plugin);
    if (secret.value.empty()) return std::nullopt;
    for (const auto& host : record.at("hosts"))
        if (host.is_string()) secret.hosts.push_back(host.string());
    return secret;
}

std::string forget(const std::filesystem::path& file, std::string_view name) {
    auto kept = read(file);
    if (!kept) return "the sign-ins kept cannot be read now";
    if (!kept->erase(name)) return {};
    return write(file, *kept);
}
}
