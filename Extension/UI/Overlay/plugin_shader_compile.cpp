#include "plugin_shader_compile.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/user_data_paths.h"
#include <Windows.h>
#include <bcrypt.h>
#include <d3dcompiler.h>
#include <dxcapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <string_view>
#include <vector>
#pragma comment(lib, "bcrypt")

namespace dingosdk::plugin_shader_compile {
namespace {
using Microsoft::WRL::ComPtr;

// The game's own DirectX Shader Compiler, beside Skate.exe: dxil.dll first, so the compiler finds its validator (and
// what it makes is signed), then dxcompiler.dll. Loaded once, kept for the process's life. Null where either is not
// there or will not load.
DxcCreateInstanceProc dxc_create() {
    static std::once_flag once;
    static DxcCreateInstanceProc create{};
    std::call_once(once, [] {
        try {
            std::wstring exe(MAX_PATH, L'\0');
            const DWORD length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
            if (!length || length >= exe.size()) return;
            exe.resize(length);
            const auto folder = std::filesystem::path(exe).parent_path();
            const auto validator = folder / L"dxil.dll", compiler = folder / L"dxcompiler.dll";
            HMODULE dxil = LoadLibraryExW(validator.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            HMODULE dxc = dxil ? LoadLibraryExW(compiler.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH) : nullptr;
            if (dxc) create = reinterpret_cast<DxcCreateInstanceProc>(reinterpret_cast<void*>(GetProcAddress(dxc, "DxcCreateInstance")));
            logging::write(logging::Level::info, logging::Channel::graphics,
                           create ? "Plugin shaders: HLSL is compiled to DXIL with the game's own dxcompiler.dll and dxil.dll."
                                  : "Plugin shaders: the game's dxcompiler.dll and dxil.dll could not be loaded; HLSL is compiled to DXBC.");
        } catch (...) {
            create = nullptr;
        }
    });
    return create;
}

std::string shortened(std::string text) {
    while (!text.empty() && (text.back() == '\0' || text.back() == '\n' || text.back() == '\r')) text.pop_back();
    if (text.size() > 600) text = text.substr(0, 600) + "...";
    return text;
}

// With dxcompiler: DXIL, ps_6_0, HLSL 2018 (the language shaders for the older compiler are written in), optimised,
// its debug and reflection parts left out. False (and no error) where the compiler could not be made.
bool compile_dxil(const std::string& source, const std::string& name, Result& out) {
    const auto create = dxc_create();
    if (!create) return false;
    ComPtr<IDxcCompiler3> compiler;
    if (FAILED(create(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler))) || !compiler) return false;
    const std::wstring file(name.begin(), name.end());
    std::vector<LPCWSTR> arguments{file.c_str(), L"-E", L"main", L"-T", L"ps_6_0", L"-HV", L"2018", L"-O3", L"-Qstrip_debug", L"-Qstrip_reflect"};
    DxcBuffer buffer{};
    buffer.Ptr = source.data();
    buffer.Size = source.size();
    buffer.Encoding = DXC_CP_UTF8;
    ComPtr<IDxcResult> result;
    if (FAILED(compiler->Compile(&buffer, arguments.data(), static_cast<UINT32>(arguments.size()), nullptr, IID_PPV_ARGS(&result))) || !result) {
        out.error = "the shader compiler failed";
        return true;
    }
    HRESULT status{};
    result->GetStatus(&status);
    ComPtr<IDxcBlobUtf8> errors;
    if (result->HasOutput(DXC_OUT_ERRORS)) result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr);
    if (FAILED(status)) {
        out.error = errors && errors->GetStringLength() ? shortened(std::string(errors->GetStringPointer(), errors->GetStringLength()))
                                                         : std::string("it did not compile");
        return true;
    }
    ComPtr<IDxcBlob> object;
    if (FAILED(result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr)) || !object || !object->GetBufferSize()) {
        out.error = "the shader compiler gave nothing";
        return true;
    }
    out.code.assign(static_cast<const char*>(object->GetBufferPointer()), object->GetBufferSize());
    out.dxil = true;
    return true;
}
// Compiled now: with dxc where it loads, else the older compiler (DXBC, ps_5_0).
void compile(const std::string& source, const std::string& name, Result& out) {
    if (compile_dxil(source, name, out)) return;
    ComPtr<ID3DBlob> blob, error;
    if (FAILED(D3DCompile(source.data(), source.size(), name.c_str(), nullptr, nullptr, "main", "ps_5_0",
                          D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &error)) ||
        !blob) {
        out.error = error ? shortened(std::string(static_cast<const char*>(error->GetBufferPointer()), error->GetBufferSize()))
                          : std::string("it did not compile");
        return;
    }
    out.code.assign(static_cast<const char*>(blob->GetBufferPointer()), blob->GetBufferSize());
}

// Compiled shaders kept on disk (in ReSkate's cache folder, cache\shaders), so a plugin's HLSL is compiled once and not
// again at every launch (the Snow Skate mod's snow took 65 s with the older compiler, 2026-11-15; seconds with dxc).
// Each file is named for a SHA-256 of what decides what is made: this cache's version, the compiler (dxcompiler.dll's and
// dxil.dll's size and time, or the older compiler), its arguments, the file's name and the whole source, the prelude
// with it. A shader changed, a new prelude or a game update with another compiler is compiled afresh. Only what compiled
// is kept, at most most_cached files (the ones used longest ago go first). Nothing here is needed: a cache that cannot be
// read or written is compiled around.
constexpr std::size_t most_cached = 256;
constexpr const char* dxil_arguments = "-E main -T ps_6_0 -HV 2018 -O3 -Qstrip_debug -Qstrip_reflect";
constexpr const char* dxbc_arguments = "main ps_5_0 strict O3";

std::filesystem::path cache_folder() { return user_data::root() / L"cache" / L"shaders"; }

// A file's size and when it was last written, or nothing.
std::string stamp(const std::filesystem::path& file) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &data)) return "none";
    return std::format("{}:{}:{}:{}", data.nFileSizeHigh, data.nFileSizeLow, data.ftLastWriteTime.dwHighDateTime, data.ftLastWriteTime.dwLowDateTime);
}
// The compiler that would compile it now: the game's dxc (as dxc_create loads it), or the older one.
std::string compiler_identity(bool dxil) {
    if (!dxil) return std::string("d3dcompiler ") + dxbc_arguments;
    std::wstring exe(MAX_PATH, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    if (!length || length >= exe.size()) return {};
    exe.resize(length);
    const auto folder = std::filesystem::path(exe).parent_path();
    return "dxc " + stamp(folder / L"dxcompiler.dll") + " " + stamp(folder / L"dxil.dll") + " " + dxil_arguments;
}
std::string sha256_hex(const std::string& text) {
    unsigned char digest[32]{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(text.data())), static_cast<ULONG>(text.size()), digest,
                   sizeof(digest)) != 0)
        return {};
    std::string hex;
    for (const auto byte : digest) hex += std::format("{:02x}", byte);
    return hex;
}
// The file it would be kept in, or none (no compiler known, no hash).
std::filesystem::path cached_file(const std::string& source, const std::string& name, bool dxil) {
    const auto identity = compiler_identity(dxil);
    if (identity.empty()) return {};
    std::string keyed = "ReSkate compiled shader 2\n" + identity + "\n" + name + "\n";
    keyed += source;
    const auto key = sha256_hex(keyed);
    if (key.empty()) return {};
    return cache_folder() / (key + (dxil ? ".dxil" : ".dxbc"));
}
// A shader container (both kinds begin "DXBC" and say their size at 24).
bool container(const std::string& code) {
    if (code.size() < 32 || std::memcmp(code.data(), "DXBC", 4) != 0) return false;
    std::uint32_t size{};
    std::memcpy(&size, code.data() + 24, 4);
    return size == code.size();
}
// A cache file is the SHA-256 of the shader (as 64 hex digits), then the shader: one damaged on the disk (written when
// the power went, say) is known by it, and compiled again rather than given to the driver, which would refuse it at
// every launch.
bool read_cached(const std::filesystem::path& file, Result& out, bool dxil) {
    std::error_code error;
    if (file.empty() || !std::filesystem::is_regular_file(file, error)) return false;
    std::string text;
    {
        std::ifstream in(file, std::ios::binary);
        text.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!in.good() && !in.eof()) return false;
    } // (closed before it may be removed)
    std::string code = text.size() > 64 ? text.substr(64) : std::string();
    if (!container(code) || sha256_hex(code) != std::string_view(text).substr(0, 64)) {
        std::filesystem::remove(file, error); // (not a whole shader: compiled again, and kept anew)
        return false;
    }
    std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now(), error); // (used now: kept longer)
    out.code = std::move(code);
    out.dxil = dxil;
    return true;
}
// Kept: written beside it first and on the disk, then put in its place, so a file half written is never taken.
void keep(const std::filesystem::path& file, const std::string& code) {
    std::error_code error;
    if (file.empty() || !container(code)) return;
    const auto sum = sha256_hex(code);
    if (sum.size() != 64) return;
    std::filesystem::create_directories(file.parent_path(), error);
    auto partial = file;
    partial += std::format(".{}.part", GetCurrentThreadId());
    const HANDLE handle = CreateFileW(partial.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return;
    const std::string text = sum + code;
    DWORD wrote{};
    const bool written = WriteFile(handle, text.data(), static_cast<DWORD>(text.size()), &wrote, nullptr) && wrote == text.size() && FlushFileBuffers(handle);
    CloseHandle(handle);
    if (!written || !MoveFileExW(partial.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(partial, error);
        return;
    }
    // At most most_cached kept: those used longest ago go. (And any part left by a write that never finished, once it
    // is a few minutes old.)
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> kept;
    const auto stale = std::filesystem::file_time_type::clock::now() - std::chrono::minutes(10);
    for (const auto& entry : std::filesystem::directory_iterator(file.parent_path(), error)) {
        if (!entry.is_regular_file(error)) continue;
        const auto extension = entry.path().extension();
        const auto written_at = entry.last_write_time(error);
        if (extension == L".dxil" || extension == L".dxbc") kept.emplace_back(written_at, entry.path());
        else if (extension == L".part" && written_at < stale) std::filesystem::remove(entry.path(), error);
    }
    if (kept.size() <= most_cached) return;
    std::sort(kept.begin(), kept.end());
    for (std::size_t i = 0; i + most_cached < kept.size(); ++i) std::filesystem::remove(kept[i].second, error);
}
} // namespace

Result compile_pixel_shader(const std::string& source, const std::string& name) noexcept {
    Result out;
    std::filesystem::path cached;
    try {
        const bool dxil = dxc_create() != nullptr;
        try {
            cached = cached_file(source, name, dxil);
            if (read_cached(cached, out, dxil)) {
                logging::write(logging::Level::info, logging::Channel::graphics,
                               std::format("Plugin shaders: {} was compiled before; taken from the cache of compiled shaders.", name));
                return out;
            }
        } catch (...) {
            cached.clear();
            out = {};
        }
        compile(source, name, out);
        if (!out.code.empty() && out.dxil == dxil) { // (kept under the compiler it was keyed for)
            try {
                keep(cached, out.code);
            } catch (...) {}
        }
    } catch (...) {
        out.code.clear();
        out.error = "an exception was raised while compiling it";
    }
    return out;
}

} // namespace dingosdk::plugin_shader_compile
