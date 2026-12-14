#include "spotify_web.h"
#include "spotify_web_pages.h"
#include "spotify_web_wait.h"
#include "spotify_web_keep.h"
#include "spotify_cover.h"
#include "spotify_device.h"
#include "local_music_ui.h"
#include "Engine/Core/Json/json.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Vfs/https_download.h"
#include "Extension/Boot/user_data_redirect.h"
#include "Engine/Core/Platform/wide_text.h"
#include "Engine/Core/Text/url.h"
#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>
#include <bcrypt.h>
#include <dpapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <winhttp.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#pragma comment(lib, "winhttp")
#pragma comment(lib, "bcrypt")
#pragma comment(lib, "crypt32")
#pragma comment(lib, "ws2_32")
#pragma comment(lib, "shell32")

namespace dingosdk::spotify_web {
namespace {
constexpr wchar_t agent[] = L"ReSkate";
constexpr char scopes[] = "playlist-read-private playlist-read-collaborative user-modify-playback-state user-read-playback-state user-library-read";

std::mutex mutex; // everything below it
std::condition_variable wake;
std::deque<std::string> commands; // "login", "logout", "refresh", "play <id>"
std::string client_id, refresh_token, user_name, problem_text;
std::vector<Playlist> known;
std::vector<Queued> lined_up;
std::atomic<std::uint64_t> queue_asked{};
bool is_busy{};
std::atomic<bool> started{};
// (The worker's alone.)
std::string access_token;
std::uint64_t access_until{};
// Until when Spotify asked to be left alone (a 429's Retry-After).
std::uint64_t quiet_until{};
// Until when the sign-in is not renewed again, after Spotify would not renew it for a reason that
// is not the sign-in's own (token): everything asked of Spotify asks for a token first, and each
// would be another refusal.
std::uint64_t renew_after{};
// The answers paced() gave as a 429 (Spotify's, or one taken to be while a long wait lasts), counted.
std::uint64_t refused_for_wait{};
// Whose the playlists last fetched are (Spotify's id for the account).
std::string known_user;
// The playlist last started on the game's own device (play), at which track, when, and in which
// selection of the player's: started again in the Spotify app if the device is given up on over
// it (play_again_here; spotify_web_wait.h). Under the mutex. (The selection such a start is
// good for goes with it in its command: spotify_web_wait.h's Play.)
DevicePick device_pick;

void say(logging::Level level, const std::string& text) noexcept {
    try {
        logging::log(level, logging::Channel::music, "Spotify account: {}", text);
    } catch (...) {}
}
void problem(const std::string& text) {
    {
        std::lock_guard lock(mutex);
        problem_text = text;
    }
    if (!text.empty()) say(logging::Level::warning, text);
}

std::string base64url(const unsigned char* data, std::size_t size) {
    static constexpr char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    for (std::size_t i = 0; i < size; i += 3) {
        const std::uint32_t value = (std::uint32_t{data[i]} << 16) | (i + 1 < size ? std::uint32_t{data[i + 1]} << 8 : 0) | (i + 2 < size ? data[i + 2] : 0);
        out.push_back(digits[value >> 18]);
        out.push_back(digits[(value >> 12) & 63]);
        if (i + 1 < size) out.push_back(digits[(value >> 6) & 63]);
        if (i + 2 < size) out.push_back(digits[value & 63]);
    }
    return out;
}
std::string random_text(std::size_t bytes) {
    std::vector<unsigned char> data(bytes);
    if (BCryptGenRandom(nullptr, data.data(), static_cast<ULONG>(data.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return {};
    return base64url(data.data(), data.size());
}
std::string sha256_base64url(const std::string& text) {
    unsigned char digest[32]{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(text.data())), static_cast<ULONG>(text.size()), digest, sizeof(digest)) != 0) return {};
    return base64url(digest, sizeof(digest));
}

// The token that renews the sign-in, kept so that only this Windows account can read it.
std::string sealed(const std::string& text) {
    DATA_BLOB in{static_cast<DWORD>(text.size()), reinterpret_cast<BYTE*>(const_cast<char*>(text.data()))}, out{};
    if (text.empty() || !CryptProtectData(&in, L"ReSkate Spotify", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    std::string hex;
    for (DWORD i = 0; i < out.cbData; ++i) hex += std::format("{:02x}", out.pbData[i]);
    LocalFree(out.pbData);
    return hex;
}
std::string unsealed(const std::string& hex) {
    std::vector<BYTE> bytes;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 0; };
        bytes.push_back(static_cast<BYTE>(digit(hex[i]) * 16 + digit(hex[i + 1])));
    }
    DATA_BLOB in{static_cast<DWORD>(bytes.size()), bytes.data()}, out{};
    if (bytes.empty() || !CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    std::string text(reinterpret_cast<const char*>(out.pbData), out.cbData);
    LocalFree(out.pbData);
    return text;
}
std::filesystem::path kept_file() { return redirected_local_app_data().parent_path() / L"spotify.json"; }
// The disk, for keeping the sign-in and reading it (spotify_web_keep.h).
struct DiskFiles {
    bool write(const std::filesystem::path& file, std::string_view text) {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        const bool written = out.good();
        out.close();
        return written && !out.fail();
    }
    std::optional<std::string> read(const std::filesystem::path& file) {
        std::ifstream in(file, std::ios::binary);
        if (!in) return std::nullopt;
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    // (A few tries: something else may hold the file open for a moment.)
    bool replace(const std::filesystem::path& from, const std::filesystem::path& to) {
        for (int tries = 0; tries < 3; ++tries) {
            std::error_code failed;
            std::filesystem::rename(from, to, failed);
            if (!failed) return true;
            if (tries < 2) Sleep(50);
        }
        return false;
    }
    void remove(const std::filesystem::path& file) {
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
    }
};
void keep() {
    try {
        Json json = Json::object();
        bool unsealed_token{};
        {
            std::lock_guard lock(mutex);
            json["client_id"] = client_id;
            auto token = sealed(refresh_token);
            unsealed_token = token.empty() && !refresh_token.empty();
            json["refresh_token"] = std::move(token);
        }
        const auto file = kept_file();
        if (unsealed_token) {
            // (Windows would not seal the token, and a file written without it holds no sign-in:
            // the one kept before, which may still be good, is left as it is.)
            say(logging::Level::warning, std::format("the sign-in could not be sealed to be kept in {}; what was kept there before is left as it is, and it may have to be signed in again the next time the game is started.",
                wide_to_utf8(file.filename().wstring())));
            return;
        }
        // Written whole in a place of its own first, then moved on into the file's
        // (spotify_web_keep.h): whatever step fails, the newest that was written whole is the
        // one read the next time, and what was kept before is not spoiled by one that could not
        // be. Spotify may give a new token with each renewal and take the old one back: a file
        // cut short, or one that could not be written with nothing said of it, was a sign-in "no
        // longer good" the next time the game was started.
        std::error_code failed;
        std::filesystem::create_directories(file.parent_path(), failed);
        DiskFiles files;
        const auto name = wide_to_utf8(file.filename().wstring());
        switch (keep_file(files, file, json.dump(2))) {
        case Keeping::in_place: break;
        case Keeping::beside:
        case Keeping::unplaced:
            say(logging::Level::warning, std::format("the sign-in could not be put in {}; it is kept beside it, and taken from there the next time the game is started.", name));
            break;
        case Keeping::not_written:
            say(logging::Level::warning, std::format("the sign-in could not be kept in {} (it could not be written); what was kept before is left as it is, and it may have to be signed in again the next time the game is started.", name));
            break;
        }
    } catch (...) {}
}
void read_kept() {
    // (The newest copy that is whole and that this Windows account can read: one that could not
    // be put in the file's place when it was kept is beside it, keep(), and is put there now.)
    try {
        DiskFiles files;
        std::string id, token;
        const auto usable = [&](const std::string& text, bool newer) {
            try {
                const auto json = Json::parse(text);
                std::string client = json.value("client_id", "");
                const std::string kept = json.value("refresh_token", "");
                auto read = unsealed(kept);
                if (newer && read.empty() && !kept.empty()) return false; // (not one this Windows account can read)
                id = std::move(client);
                token = std::move(read);
                return true;
            } catch (...) {
                return false;
            }
        };
        if (!read_kept_file(files, kept_file(), usable)) return;
        std::lock_guard lock(mutex);
        client_id = id;
        refresh_token = token;
    } catch (...) {}
}

struct Reply {
    unsigned long status{};
    std::string body;
    unsigned long retry_after{}; // (seconds, with a 429 or a 503 that names a wait)
};
struct Handle {
    HINTERNET h{};
    ~Handle() { if (h) WinHttpCloseHandle(h); }
};
Reply request(const wchar_t* method, const wchar_t* host, const std::wstring& path, const std::wstring& headers, const std::string& body) {
    Reply reply;
    Handle session{WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.h) return reply;
    WinHttpSetTimeouts(session.h, 10000, 10000, 15000, 15000);
    Handle connection{WinHttpConnect(session.h, host, INTERNET_DEFAULT_HTTPS_PORT, 0)};
    Handle call{connection.h ? WinHttpOpenRequest(connection.h, method, path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr};
    if (!call.h || !WinHttpSendRequest(call.h, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), static_cast<DWORD>(-1),
            body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()), static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) ||
        !WinHttpReceiveResponse(call.h, nullptr))
        return reply;
    DWORD status{}, size = sizeof(status);
    WinHttpQueryHeaders(call.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
    reply.status = status;
    if (status == 429 || status == 503) {
        DWORD after{};
        size = sizeof(after);
        if (WinHttpQueryHeaders(call.h, WINHTTP_QUERY_RETRY_AFTER | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &after, &size, WINHTTP_NO_HEADER_INDEX)) reply.retry_after = after;
    }
    char buffer[8192];
    for (DWORD got{}; WinHttpReadData(call.h, buffer, sizeof(buffer), &got) && got && reply.body.size() < 4 * 1024 * 1024;) reply.body.append(buffer, got);
    return reply;
}

std::string redirect() { return std::format("http://127.0.0.1:{}/callback", callback_port); }

// The tokens out of Spotify's answer to a sign-in or a renewal.
bool take_tokens(const Reply& reply) {
    try {
        const auto json = Json::parse(reply.body);
        if (reply.status != 200 || !json.contains("access_token")) return false;
        access_token = json.value("access_token", "");
        access_until = GetTickCount64() + (json.contains("expires_in") ? json.at("expires_in").get<std::uint64_t>() : 3600) * 1000;
        renew_after = 0;
        if (const auto renewed = json.value("refresh_token", ""); !renewed.empty()) {
            {
                std::lock_guard lock(mutex);
                refresh_token = renewed;
            }
            keep();
        }
        return !access_token.empty();
    } catch (...) {
        return false;
    }
}
// Whether nothing is asked of Spotify for now because it would not renew the sign-in (token):
// what token() said of that is the problem, and is not said over by what went unasked meanwhile.
bool renewal_waits() { return GetTickCount64() < renew_after; }

// A token to ask with, renewed when it is near its end. Empty when the player is not signed in.
std::string token() {
    if (!access_token.empty() && GetTickCount64() + 60000 < access_until) return access_token;
    std::string client, renewal;
    {
        std::lock_guard lock(mutex);
        client = client_id;
        renewal = refresh_token;
    }
    access_token.clear();
    if (client.empty() || renewal.empty() || renewal_waits()) return {};
    const auto reply = request(L"POST", L"accounts.spotify.com", L"/api/token", L"Content-Type: application/x-www-form-urlencoded",
        "grant_type=refresh_token&refresh_token=" + url_escaped(renewal) + "&client_id=" + url_escaped(client));
    if (!take_tokens(reply)) {
        if (sign_in_withdrawn(reply.status, reply.body)) {
            {
                std::lock_guard lock(mutex);
                refresh_token.clear();
            }
            keep();
            problem("the sign-in is no longer good; sign in again (music spotify login)");
        } else if (const auto wait = renewal_wait_ms(reply.status, reply.retry_after)) {
            // (Something else Spotify will not take, such as the application's id; or Spotify asking
            // to be left alone, for as long as it says; or trouble of its own: the sign-in is kept,
            // and not asked to be renewed again for a while. A wait Spotify named was not kept to,
            // and one in trouble was asked again by everything that wanted a token: the review,
            // 2026-12-12. Nothing is set to ask again by itself when the wait is over, unless a
            // playlist picked is held for it (wait_until): it is whatever next wants a token that
            // does, and the line says so. It said "tried again in", which nothing did.)
            renew_after = GetTickCount64() + wait;
            problem(reply.status == 400 || reply.status == 401
                        ? std::format("Spotify did not renew the sign-in ({}: {}); it is kept, and the next request can ask again after {} s", reply.status, refusal_of(reply.body), (wait + 999) / 1000)
                        : std::format("Spotify could not renew the sign-in for now ({}); it is kept, and the next request can ask again after {} s", reply.status, (wait + 999) / 1000));
        } else {
            problem(std::format("Spotify could not be reached to renew the sign-in ({})", reply.status));
        }
        return {};
    }
    return access_token;
}
// Asks Spotify with a token already had (token(): not empty).
Reply api_with(const std::string& bearer, const wchar_t* method, const std::string& path, const std::string& body = {}) {
    auto reply = request(method, L"api.spotify.com", utf8_to_wide(path), utf8_to_wide("Authorization: Bearer " + bearer) + (body.empty() ? L"" : L"\r\nContent-Type: application/json"), body);
    if (reply.status == 429) quiet_until = GetTickCount64() + std::max<std::uint64_t>(reply.retry_after, 1) * 1000;
    return reply;
}
Reply api(const wchar_t* method, const std::string& path, const std::string& body = {}) {
    const auto bearer = token();
    if (bearer.empty()) return {};
    return api_with(bearer, method, path, body);
}

// Waits for the browser to come back to the redirect address, and answers it. The code, or
// empty.
std::string await_callback(const std::string& expected_state) {
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return {};
    std::string code;
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(callback_port);
    if (listener != INVALID_SOCKET && bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 && listen(listener, 4) == 0) {
        const auto until = GetTickCount64() + 180000;
        while (code.empty() && GetTickCount64() < until) {
            fd_set ready;
            FD_ZERO(&ready);
            FD_SET(listener, &ready);
            timeval wait{1, 0};
            if (select(0, &ready, nullptr, nullptr, &wait) <= 0) continue;
            const SOCKET client = accept(listener, nullptr, nullptr);
            if (client == INVALID_SOCKET) continue;
            DWORD timeout = 3000;
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
            std::string text;
            char buffer[2048];
            while (text.find("\r\n") == std::string::npos && text.size() < 8192) {
                const int got = recv(client, buffer, sizeof(buffer), 0);
                if (got <= 0) break;
                text.append(buffer, static_cast<std::size_t>(got));
            }
            const auto line = text.substr(0, text.find("\r\n"));
            const auto value = [&](const std::string& name) -> std::string {
                const auto at = line.find(name + "=");
                if (at == std::string::npos) return {};
                const auto from = at + name.size() + 1;
                return line.substr(from, line.find_first_of("& ", from) - from);
            };
            bool good{};
            if (line.starts_with("GET /callback") && value("state") == expected_state) {
                code = value("code");
                good = !code.empty();
                if (!good) code = "-"; // refused in the browser: stop waiting
            }
            const std::string page = std::string("<html><body style=\"font-family:sans-serif;background:#121212;color:#fff;text-align:center;padding-top:20vh\"><h2>") +
                (good ? "ReSkate is signed in to Spotify" : "ReSkate was not signed in") + "</h2><p>You can close this and go back to the game.</p></body></html>";
            const auto answer = std::format("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}", page.size(), page);
            send(client, answer.data(), static_cast<int>(answer.size()), 0);
            shutdown(client, SD_SEND);
            closesocket(client);
        }
    } else {
        problem(std::format("port {} on this computer, which the sign-in comes back to, is in use", callback_port));
    }
    if (listener != INVALID_SOCKET) closesocket(listener);
    WSACleanup();
    return code == "-" ? std::string() : code;
}

// While the playlists are fetched, Spotify's Web API is asked no more often than this, and a
// "too many requests" (429) is waited out as Spotify says (Retry-After) when that is short. Each
// player asks with an application of their own, whose limit Spotify does not tell: fetching every
// playlist at once, as fast as it could, was what went over it.
constexpr std::uint64_t paced_ms = 200, longest_wait_s = 10;
// (The worker's alone.)
std::uint64_t last_asked{};
// A playlist held to be started later (spotify_web_wait.h): one picked while Spotify's wait
// lasts, until it is over, and one of the game's own through that and through a pause of the
// game's music. (The worker's alone.)
PlayHold hold;
// Until when a playlist picked is held: Spotify's wait, or the sign-in's (token), which is
// waited out the same way. A pick made while the sign-in was not being renewed was let go with
// nothing said, there being no token to start it with.
std::uint64_t wait_until() { return std::max(quiet_until, renew_after); }

// The starts of the game's own that are on its way (OwnStarts, spotify_web_wait.h): in line,
// being started, or held, and not asked for too long ago. Nothing else is asked of the app
// meanwhile (start_kept). What is held is said by the worker as it changes; the line where
// it changes, under its lock.
OwnStarts own_starts;
void note_kept() { own_starts.held(hold.games_for(), hold.since()); }
// A command the worker has taken to do, until it is done with: counted as on its way.
class Doing {
public:
    Doing() = default;
    explicit Doing(std::string_view command) { take(command); }
    Doing(const Doing&) = delete;
    Doing& operator=(const Doing&) = delete;
    ~Doing() { end(); }
    void take(std::string_view command) {
        end();
        command_ = command;
        own_starts.taken(command_);
    }
    void end() noexcept {
        if (!command_.empty()) own_starts.done(command_);
        command_.clear();
    }

private:
    std::string command_;
};

// Starts a playlist. `play`: the start as it waited in line, asked once more whether it is
// still wanted just before Spotify is told to play.
enum class Start {
    done,  // started, or not to be (said as the problem, or in the log)
    wait,  // Spotify asked for a wait instead (a 429), or the sign-in is not being renewed for now
    later, // the game has the music paused: to be started when it plays again
};
Start start_playlist(const Play& play);
// Whether a start is still wanted now (spotify_web_wait.h); said in the log when it is not.
void say_too_late() { say(logging::Level::info, "the playlist is not started: it was asked for more than two minutes ago."); }
Wanted wanted_now(const Play& play) {
    // (Nor one asked for too long ago, wherever the time went: start_within_ms.)
    if (too_late(play, GetTickCount64())) {
        say_too_late();
        return Wanted::no;
    }
    const auto is = wanted(play, external_player::selection(), external_player::game_paused());
    if (is == Wanted::later) say(logging::Level::info, "the playlist the game was to start again in Spotify's app is kept for when the game plays again: the game has the music paused.");
    if (is == Wanted::no) say(logging::Level::info, "the playlist the game was to start again in Spotify's app is let go: the player has asked something else of their music since.");
    return is;
}
// The play held, when it is due (PlayHold): Spotify's wait is over, and one of the game's own
// is wanted now, the game's music playing. One of those that the player has asked something
// else since is let go here, while it waits, as is one held too long.
std::string due_now() {
    const auto is = hold.held_wanted(external_player::selection(), external_player::game_paused());
    if (is == Wanted::no) say(logging::Level::info, "the playlist the game was to start again in Spotify's app is let go: the player has asked something else of their music since.");
    return hold.due(GetTickCount64(), wait_until(), is);
}
// Into the log: a playlist picked during Spotify's wait, held for its end or (a wait too long)
// not.
void say_held() {
    const auto until = wait_until();
    const auto seconds = (until - std::min(until, GetTickCount64()) + 999) / 1000;
    if (renew_after > quiet_until) {
        // (What token() said of the sign-in is the problem shown, and is not said over.)
        say(logging::Level::info, std::format("the sign-in is not asked to be renewed again for {} s: the playlist picked {}.", seconds,
            hold.holding() ? "starts when it is" : "is let go (too long to hold it for)"));
        return;
    }
    if (hold.holding()) say(logging::Level::info, std::format("Spotify asks for a wait of {} s (too many requests): the playlist picked starts when it is over.", seconds));
    else problem(std::format("Spotify asks for a wait of {} s (too many requests): pick the playlist again once it is over", seconds));
}
void run_play(const std::string& command) {
    // (One the game started again by itself, play_again_here, is for the selection of the
    // player's there was then: let go when they have asked something else of their music while
    // it waited its turn here, or was held through a wait. Asked here, before anything is done
    // for it, and again in start_playlist just before Spotify is told to play.)
    const auto play = play_of(command);
    switch (wanted_now(play)) {
    // (This one alone is let go. What was held went with it, which by then could be a newer
    // pick waiting for Spotify: the fourth review of 2026-12-12.)
    case Wanted::no: break;
    case Wanted::later: hold.keep(command, GetTickCount64()); break;
    case Wanted::yes:
        switch (start_playlist(play)) {
        case Start::wait:
            // (Asked again once the wait is over, unless the player picks another first.)
            hold.again(command, GetTickCount64(), wait_until());
            say_held();
            break;
        case Start::later: hold.keep(command, GetTickCount64()); break;
        case Start::done: break;
        }
        break;
    }
    note_kept();
}
// A playlist the player picked: started now, or held while Spotify's wait lasts.
void play_picked(std::string command) {
    command = hold.picked(std::move(command), GetTickCount64(), wait_until());
    if (!command.empty()) return run_play(command);
    say_held();
    note_kept();
}
// A playlist the player picked while the playlists are fetched is started now, not after them;
// so is one held through a wait that is now over. (One picked while a wait lasts is left in line
// for it.)
void start_waiting_play() {
    if (GetTickCount64() < wait_until()) return;
    std::string command;
    Doing doing;
    bool newer{};
    {
        std::lock_guard lock(mutex);
        // (Only one next in line, after looks at the queue: one asked for after a sign-out, say,
        // waits for it.)
        const auto found = std::find_if(commands.begin(), commands.end(), [](const std::string& waiting) { return waiting != "queue" && waiting != "refresh" && waiting != "unpick"; });
        if (found != commands.end() && found->starts_with("play ")) {
            command = std::move(*found);
            commands.erase(found);
            doing.take(command); // (before the line is said again: OwnStarts)
            own_starts.lined(commands);
        }
        // (A pick or a let-go waiting in line is newer than the one held. A pick taken here is the
        // last of them: line_up keeps no other with it.)
        newer = std::any_of(commands.begin(), commands.end(), [](const std::string& waiting) { return waiting.starts_with("play ") || waiting == "unpick"; });
    }
    if (!command.empty()) play_picked(std::move(command));
    else if (newer) hold.clear();
    else if (auto due = due_now(); !due.empty()) {
        doing.take(due); // (it was held until now, and is said held until the next note_kept)
        run_play(due);
    }
    note_kept(); // (before `doing` ends)
}
// Asked at the pace above. A wait Spotify asked for (a 429's Retry-After) is waited out when it
// is short, and the same is asked again, twice at the most; while a longer one lasts, Spotify is
// not asked at all (the answer is taken to be another 429).
Reply paced(const std::string& path) {
    for (int tries = 0;; ++tries) {
        start_waiting_play();
        if (const auto tick = GetTickCount64(); tick < quiet_until) {
            if (quiet_until - tick > longest_wait_s * 1000 || tries > 2) {
                ++refused_for_wait;
                return {429, {}, static_cast<unsigned long>((quiet_until - tick) / 1000)};
            }
            say(logging::Level::debug, std::format("Spotify asked for a wait of {} ms (too many requests).", quiet_until - tick));
            Sleep(static_cast<DWORD>(quiet_until - tick));
        }
        if (const auto since = GetTickCount64() - last_asked; since < paced_ms) Sleep(static_cast<DWORD>(paced_ms - since));
        last_asked = GetTickCount64();
        auto reply = api(L"GET", path);
        if (reply.status != 429 || tries >= 2) {
            if (reply.status == 429) ++refused_for_wait;
            return reply;
        }
    }
}
// A page of songs: Spotify's answer (200 when it was had and read), its songs, Spotify's count
// of them all, and where the next page is.
struct Page {
    unsigned long status{};
    std::vector<Track> tracks;
    std::uint64_t total{};
    std::string next;
};
Page page_of(const std::string& path) {
    Page page;
    const auto reply = paced(path);
    page.status = reply.status;
    if (reply.status != 200) return page;
    try {
        const auto json = Json::parse(reply.body);
        page.tracks = pages::tracks_in(json);
        if (json.contains("total") && json.at("total").is_number()) page.total = json.at("total").get<std::uint64_t>();
        page.next = pages::next_of(json);
    } catch (...) {
        page.status = 0; // (unreadable: as if it had not been had)
    }
    return page;
}
// What the music screen has room for (local_music_assets.cpp keeps its rows under it): the pages
// after a playlist's first are fetched only while there is room for their songs.
struct Room {
    std::set<std::string, std::less<>> songs;
    std::size_t places{};
    void count(const std::vector<Track>& tracks) {
        for (const auto& track : tracks) songs.insert(track.artist + " - " + track.title);
        places += tracks.size();
    }
    bool full() const { return songs.size() >= profile_runtime::music_ui_most_songs || places >= profile_runtime::music_ui_most_places / 2; }
};
// A playlist's songs (or Liked Songs'), page by page while there is room (spotify_web_pages.h).
using pages::Filled;
Filled fill(std::vector<Track>& tracks, Page page, Room& room) {
    return pages::fill(tracks, std::move(page), room, page_of);
}

// A copy of the songs of each playlist as last fetched, with the playlist's version
// (Spotify's "snapshot_id"): a playlist that has not changed since is not fetched again. (One
// had only in part, for want of room, is fetched again when there is room for more of it now.)
// Liked Songs have no version: theirs is had again when their count or first page has changed. In
// <Local AppData>\ReSkate\spotify-playlists.json, for the account it was fetched for; forgotten
// when the player signs out.
struct Saved {
    std::string version; // (Liked Songs': their count)
    std::vector<Track> tracks;
    bool part{}; // (the music screen had no room for the rest)
};
struct SavedCopy {
    std::string user;
    std::map<std::string, Saved, std::less<>> playlists;
};
std::filesystem::path saved_file() { return redirected_local_app_data().parent_path() / L"spotify-playlists.json"; }
SavedCopy read_saved() {
    SavedCopy copy;
    try {
        std::ifstream in(saved_file(), std::ios::binary);
        if (!in) return copy;
        // (Larger than Spotify's pages: a hundred playlists' songs and more.)
        const auto json = Json::parse(std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()), JsonLimits{32 * 1024 * 1024, 32, 16384 * 256});
        copy.user = json::text_of(json, "user");
        if (!json.contains("playlists") || !json.at("playlists").is_object()) return copy;
        for (const auto& [id, entry] : json.at("playlists").items()) {
            Saved saved{json::text_of(entry, "version"), {}, entry.contains("part") && entry.at("part").is_boolean() && entry.at("part").get<bool>()};
            if (saved.version.empty() || !entry.contains("tracks") || !entry.at("tracks").is_array()) continue;
            const auto& tracks = entry.at("tracks");
            for (std::size_t i = 0; i < tracks.size(); ++i) {
                const auto& track = tracks.at(i);
                if (!track.is_array() || track.size() != 3 || !track.at(std::size_t{0}).is_string() || !track.at(std::size_t{1}).is_string() || !track.at(std::size_t{2}).is_string()) continue;
                saved.tracks.push_back({track.at(std::size_t{0}).string(), track.at(std::size_t{1}).string(), track.at(std::size_t{2}).string()});
            }
            copy.playlists.emplace(id, std::move(saved));
        }
    } catch (...) {
        return {};
    }
    return copy;
}
void write_saved(const SavedCopy& copy) {
    try {
        Json playlists = Json::object();
        for (const auto& [id, saved] : copy.playlists) {
            Json tracks = Json::array();
            for (const auto& track : saved.tracks) tracks.push_back(Json::array({track.artist, track.title, track.uri}));
            Json entry = Json::object();
            entry["version"] = saved.version;
            entry["tracks"] = std::move(tracks);
            if (saved.part) entry["part"] = true;
            playlists[id] = std::move(entry);
        }
        Json json = Json::object();
        json["user"] = copy.user;
        json["playlists"] = std::move(playlists);
        std::error_code ignored;
        std::filesystem::create_directories(saved_file().parent_path(), ignored);
        std::ofstream(saved_file(), std::ios::binary | std::ios::trunc) << json.dump();
    } catch (...) {}
}
void forget_saved() {
    std::error_code ignored;
    std::filesystem::remove(saved_file(), ignored);
}

// What Spotify has lined up (its "queue"): the song playing and those to come.
void fetch_queue() {
    // (While Spotify asks for a wait, it is not asked: what was lined up stays as it was.)
    if (GetTickCount64() < quiet_until) return;
    const auto reply = api(L"GET", "/v1/me/player/queue");
    if (reply.status == 429) return;
    std::vector<Queued> found;
    if (reply.status == 200) {
        try {
            const auto json = Json::parse(reply.body);
            const auto take = [&](const Json& song) {
                if (!song.is_object() || found.size() >= 40) return;
                Queued queued{{}, song.value("name", ""), song.value("uri", ""), {}};
                if (song.contains("artists") && song.at("artists").is_array() && song.at("artists").size() && song.at("artists").at(std::size_t{0}).is_object())
                    queued.artist = song.at("artists").at(std::size_t{0}).value("name", "");
                // (The smallest of its album's pictures: they are listed from the largest.)
                if (song.contains("album") && song.at("album").is_object() && song.at("album").contains("images") && song.at("album").at("images").is_array() && song.at("album").at("images").size()) {
                    const auto& images = song.at("album").at("images");
                    if (const auto& image = images.at(images.size() - 1); image.is_object()) queued.cover = image.value("url", "");
                    if (!queued.cover.starts_with("https://")) queued.cover.clear();
                }
                if (!queued.title.empty()) found.push_back(std::move(queued));
            };
            if (json.contains("currently_playing")) take(json.at("currently_playing"));
            if (json.contains("queue") && json.at("queue").is_array())
                for (std::size_t i = 0; i < json.at("queue").size(); ++i) take(json.at("queue").at(i));
        } catch (...) {}
    }
    std::lock_guard lock(mutex);
    lined_up = std::move(found);
}

// The player's playlists, Liked Songs first, each with its songs while the music screen has room
// for them. A playlist whose songs could not be had this time (Spotify asked for a wait, or did
// not answer) keeps those it had, rather than being left with none.
void fetch_playlists() {
    const auto refused_before = refused_for_wait;
    std::vector<Playlist> before;
    {
        std::lock_guard lock(mutex);
        before = known;
    }
    const auto had = read_saved();
    std::string user_id;
    if (const auto me = paced("/v1/me"); me.status == 200) {
        try {
            const auto json = Json::parse(me.body);
            user_id = json::text_of(json, "id");
            std::lock_guard lock(mutex);
            user_name = json::text_of(json, "display_name");
        } catch (...) {}
    }
    // (The copy is only for the account it was made for.)
    const bool same_user = !user_id.empty() && had.user == user_id;
    const auto saved = [&](const std::string& id) -> const Saved* {
        if (!same_user) return nullptr;
        const auto found = had.playlists.find(id);
        return found == had.playlists.end() ? nullptr : &found->second;
    };
    const auto previous = [&](const std::string& id) {
        // (Those had before, unless they were another account's: signed in again as someone else.)
        if (user_id.empty() || user_id == known_user)
            for (const auto& playlist : before)
                if (playlist.id == id && !playlist.tracks.empty()) return playlist.tracks;
        const auto* copy = saved(id);
        return copy ? copy->tracks : std::vector<Track>{};
    };
    SavedCopy copy{user_id, {}};
    Room room;
    std::vector<Playlist> found;
    // Liked Songs first, when the sign-in lets them be read (one made before this asked for
    // that does not: signing in again does).
    if (auto first = page_of("/v1/me/tracks?limit=" + std::to_string(pages::page_size)); first.status == 200) {
        Playlist liked{liked_songs, "Liked Songs", {}, {}};
        const auto count = std::to_string(first.total);
        const auto* copied = saved(liked_songs);
        // (Unchanged since the copy: the same count, and the same songs at the top.)
        if (copied && copied->version == count && copied->tracks.size() >= first.tracks.size() &&
            std::equal(first.tracks.begin(), first.tracks.end(), copied->tracks.begin(), [](const Track& a, const Track& b) { return a.uri == b.uri; })) {
            liked.tracks = copied->tracks;
            room.count(liked.tracks);
            copy.playlists[liked_songs] = *copied;
        } else if (const auto filled = fill(liked.tracks, std::move(first), room); filled != Filled::failed) {
            // (Had in part, it is still the copy: Liked Songs come first, and fill the same room.)
            copy.playlists[liked_songs] = {count, liked.tracks, filled == Filled::part};
        } else {
            if (auto kept = previous(liked_songs); kept.size() > liked.tracks.size()) liked.tracks = std::move(kept);
            // (The copy stays as it was, so the next try does not start Liked Songs from nothing.)
            if (copied) copy.playlists[liked_songs] = *copied;
        }
        found.push_back(std::move(liked));
    } else if (first.status == 401 || first.status == 403) {
        say(logging::Level::info, "Liked Songs need the sign-in made again (music spotify login).");
    } else if (auto kept = previous(liked_songs); !kept.empty()) {
        found.push_back({liked_songs, "Liked Songs", {}, std::move(kept)});
        if (const auto* copied = saved(liked_songs)) copy.playlists[liked_songs] = *copied;
    }
    // The playlists, a hundred at the most: the music screen takes 256 playlists in all, the
    // game's own and YouTube Music's among them, and with more it is given none.
    // (Before Spotify's changes of February 2026 a playlist's songs were its "tracks": asked for
    // that way once, when "items" is not found, and from then on when that is had.)
    enum class OldPaths { unknown, no, yes } old_paths{};
    // (When the list is not had to its end, the playlists stay as they were; the copies of those
    // had so far are kept, with the others' as they were, so the next try asks for less.)
    const auto keep_copies_so_far = [&] {
        if (user_id.empty()) return;
        auto kept = copy;
        if (same_user)
            for (const auto& [id, old] : had.playlists) kept.playlists.try_emplace(id, old);
        write_saved(kept);
    };
    int list_pages{};
    for (std::string path = "/v1/me/playlists?limit=50"; !path.empty() && list_pages < 10; ++list_pages) {
        const auto reply = paced(path);
        if (reply.status != 200) {
            keep_copies_so_far();
            if (reply.status == 429) problem("Spotify asked for a wait (too many requests): the playlists are as they were; in a while, Refresh playlists fetches them again");
            else if (reply.status) problem(std::format("the playlists could not be fetched ({})", reply.status));
            return;
        }
        try {
            const auto json = Json::parse(reply.body);
            if (!json.contains("items") || !json.at("items").is_array()) {
                keep_copies_so_far();
                return;
            }
            path = pages::next_of(json);
            const auto& items = json.at("items");
            for (std::size_t i = 0; i < items.size(); ++i) {
                const auto& item = items.at(i);
                if (!item.is_object()) continue;
                Playlist playlist{json::text_of(item, "id"), json::text_of(item, "name"), {}, {}};
                if (playlist.id.empty() || playlist.name.empty() || playlist.id.size() > 64 ||
                    !std::all_of(playlist.id.begin(), playlist.id.end(), [](unsigned char c) { return std::isalnum(c) != 0; }) ||
                    std::any_of(found.begin(), found.end(), [&](const Playlist& listed) { return listed.id == playlist.id; })) // (on two pages, as the list changed between them)
                    continue;
                if (std::count_if(found.begin(), found.end(), [](const Playlist& listed) { return listed.id != liked_songs; }) >= 100) {
                    path.clear();
                    break;
                }
                // Its picture, fetched and made into what the music screen shows.
                if (item.contains("images") && item.at("images").is_array() && item.at("images").size() && item.at("images").at(std::size_t{0}).is_object()) {
                    const auto address = json::text_of(item.at("images").at(std::size_t{0}), "url");
                    if (address.starts_with("https://"))
                        if (const auto image = https::get_text(utf8_to_wide(address), 4 * 1024 * 1024, 15, agent))
                            playlist.artwork = spotify_cover::serve(std::vector<std::uint8_t>(image->begin(), image->end()), "playlist-" + playlist.id + ".png");
                }
                // Its songs: as copied when it has not changed since, otherwise fetched.
                const auto version = json::text_of(item, "snapshot_id");
                // (A copy had in part is used while there is no more room now than when it was made.)
                if (const auto* copied = saved(playlist.id); copied && !version.empty() && copied->version == version && (!copied->part || room.full())) {
                    playlist.tracks = copied->tracks;
                    room.count(playlist.tracks);
                    copy.playlists[playlist.id] = *copied;
                } else {
                    auto first = page_of(pages::first_page_of(playlist.id, old_paths == OldPaths::yes));
                    if (first.status == 404 && old_paths == OldPaths::unknown) {
                        first = page_of(pages::first_page_of(playlist.id, true));
                        old_paths = first.status == 200 ? OldPaths::yes : OldPaths::no;
                    }
                    const auto status = first.status;
                    const auto filled = status == 200 ? fill(playlist.tracks, std::move(first), room) : Filled::failed;
                    if (filled != Filled::failed) {
                        if (!version.empty()) copy.playlists[playlist.id] = {version, playlist.tracks, filled == Filled::part};
                    } else if (status == 200 || status == 429 || status == 0 || status >= 500) {
                        // (Not had this time, or not all of it: what it had, when that is more.)
                        if (auto kept = previous(playlist.id); kept.size() > playlist.tracks.size()) playlist.tracks = std::move(kept);
                        if (const auto* old = saved(playlist.id)) copy.playlists[playlist.id] = *old;
                    }
                }
                found.push_back(std::move(playlist));
            }
        } catch (...) {
            keep_copies_so_far();
            problem("Spotify's list of playlists could not be read");
            return;
        }
    }
    say(logging::Level::info, std::format("{} playlist(s) fetched.", found.size()));
    // (Spotify asked for a wait that was not waited out: the songs of those after it were not had. Told by what was
    // refused, as the wait may have ended by now, before the songs fetched after it.)
    const bool cut_short = refused_for_wait != refused_before || GetTickCount64() < quiet_until;
    if (!user_id.empty()) write_saved(copy);
    {
        std::lock_guard lock(mutex);
        known = std::move(found);
        known_user = user_id;
        problem_text = cut_short ? "Spotify asked for a wait (too many requests): some playlists' songs are as they were; in a while, Refresh playlists fetches them again" : std::string();
    }
    if (cut_short) say(logging::Level::warning, "Spotify asked for a wait (too many requests): some playlists' songs are as they were.");
    profile_runtime::request_music_catalog_refresh();
}

void sign_in() {
    std::string client;
    {
        std::lock_guard lock(mutex);
        client = client_id;
    }
    if (client.empty()) return problem("no client id is set (music spotify client <id>)");
    const auto verifier = random_text(64), state = random_text(16);
    const auto challenge = sha256_base64url(verifier);
    if (verifier.empty() || challenge.empty()) return problem("the sign-in could not be prepared");
    const auto address = "https://accounts.spotify.com/authorize?response_type=code&client_id=" + url_escaped(client) + "&scope=" + url_escaped(scopes) +
        "&redirect_uri=" + url_escaped(redirect()) + "&state=" + state + "&code_challenge_method=S256&code_challenge=" + challenge;
    ShellExecuteW(nullptr, L"open", utf8_to_wide(address).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    say(logging::Level::info, "waiting for the sign-in in the browser.");
    const auto code = await_callback(state);
    if (code.empty()) return problem("the sign-in was not finished in the browser");
    const auto reply = request(L"POST", L"accounts.spotify.com", L"/api/token", L"Content-Type: application/x-www-form-urlencoded",
        "grant_type=authorization_code&code=" + url_escaped(code) + "&redirect_uri=" + url_escaped(redirect()) + "&client_id=" + url_escaped(client) + "&code_verifier=" + verifier);
    if (!take_tokens(reply)) return problem(std::format("Spotify refused the sign-in ({})", reply.status));
    say(logging::Level::info, "signed in.");
    fetch_playlists();
}

Start start_playlist(const Play& play) {
    const auto& playlist = play.playlist;
    const auto& track = play.track;
    Json wanted = Json::object();
    if (playlist == liked_songs) {
        // Spotify has nothing to start Liked Songs by: those fetched are handed to it. (A
        // hundred at the most, from the picked song on, or the last hundred when it is near the
        // end: Spotify takes only so many in one start, and before more than fifty were fetched
        // there were never more.)
        std::vector<std::string> uris;
        std::uint64_t position{};
        {
            std::lock_guard lock(mutex);
            for (const auto& known_playlist : known)
                if (known_playlist.id == liked_songs)
                    for (const auto& song : known_playlist.tracks) {
                        if (song.uri == track) position = uris.size();
                        uris.push_back(song.uri);
                    }
        }
        if (uris.empty()) {
            problem("there are no Liked Songs to play");
            return Start::done;
        }
        const std::size_t from = uris.size() > 100 ? std::min<std::size_t>(static_cast<std::size_t>(position), uris.size() - 100) : 0;
        position -= from;
        Json songs = Json::array();
        for (std::size_t i = from; i < uris.size() && i < from + 100; ++i) songs.push_back(uris[i]);
        wanted["uris"] = std::move(songs);
        if (position) {
            Json offset = Json::object();
            offset["position"] = position;
            wanted["offset"] = std::move(offset);
        }
    } else {
        wanted["context_uri"] = "spotify:playlist:" + playlist;
        if (!track.empty()) {
            Json offset = Json::object();
            offset["uri"] = track;
            wanted["offset"] = std::move(offset);
        }
    }
    const auto body = wanted.dump();
    // (The game's own device was on and has stopped for this run, spotify_device.h: Spotify may
    // take it for the active player for a while yet, and what plays on another device is not heard
    // in the game. The Spotify app on this computer is asked for by name, and no other player.)
    const bool only_here = spotify_device::off() != spotify_device::Off::none;
    // (Told to play in this order, each time: the token is had, the start is looked at once
    // more, and it is sent with that token: send_start, spotify_web_wait.h. A renewal's time is
    // then never between that look and the request, on this path or the one below. With no
    // token to be had the reply is none, as api() says it.)
    std::optional<Start> ended;
    const auto put = [&](const std::string& path) {
        Reply sent{};
        // (The last look at its time is taken where those who ask whether it is on its way
        // take theirs, OwnStarts' sends: from a yes there until the request is over it is
        // being sent, whatever the time by then.)
        const auto still_wanted = [&] {
            const auto is = wanted_now(play);
            if (is != Wanted::yes) return is;
            if (own_starts.sends(play, [] { return GetTickCount64(); })) return Wanted::yes;
            say_too_late();
            return Wanted::no;
        };
        struct Sending {
            ~Sending() { own_starts.sent(); }
        } sending;
        switch (send_start([] { return token(); }, still_wanted, [&](const std::string& bearer) { sent = api_with(bearer, L"PUT", path, body); })) {
        case Sent::later: ended = Start::later; break;
        case Sent::cancelled: ended = Start::done; break;
        case Sent::sent:
        case Sent::no_token: break;
        }
        return sent;
    };
    auto reply = only_here ? Reply{404} : put("/v1/me/player/play");
    if (ended) return *ended;
    // (The sign-in is not being renewed for now, token(): held for when it is, as through a wait
    // of Spotify's. It was let go with nothing said.)
    if (reply.status == 0 && !only_here && renewal_waits()) return Start::wait;
    if (reply.status == 404) { // no player of theirs is the active one: this computer's is made it
        std::string device;
        const auto devices = api(L"GET", "/v1/me/player/devices");
        if (devices.status == 429 || (devices.status == 0 && renewal_waits())) return Start::wait;
        if (devices.status == 200) {
            try {
                const auto json = Json::parse(devices.body);
                const auto& list = json.at("devices");
                std::vector<Device> listed;
                for (std::size_t i = 0; i < list.size(); ++i) {
                    const auto& entry = list.at(i);
                    // (Spotify gives no id for a player it takes no commands for.)
                    const auto text = [&](std::string_view key) { return entry.contains(key) && entry.at(key).is_string() ? entry.at(key).string() : std::string(); };
                    listed.push_back({text("id"), text("name"), text("type"), entry.contains("is_restricted") && entry.at("is_restricted").is_boolean() && entry.at("is_restricted").get<bool>()});
                }
                // (The Spotify app on this computer is named after it, by either of its names.)
                std::vector<std::string> here;
                for (const auto kind : {ComputerNamePhysicalDnsHostname, ComputerNamePhysicalNetBIOS}) {
                    wchar_t name[256]{};
                    DWORD length = 256;
                    if (GetComputerNameExW(kind, name, &length) && length) here.push_back(wide_to_utf8(std::wstring(name, length)));
                }
                device = device_to_start(listed, here, spotify_device::name, only_here);
            } catch (...) {}
        }
        if (device.empty()) {
            problem(only_here ? "Spotify's app on this computer is not among the players Spotify lists for the account, so the playlist was not started: "
                                "open Spotify here, pick \"This computer\" as its device, and pick the playlist again"
                              : "Spotify is not open on any device to play the playlist on");
            return Start::done;
        }
        // (The list took a moment to come, and the token may have gone past its renewal with
        // it: what the player asked meanwhile counts, up to the request itself. A pause made
        // while the list was fetched was played over, and so was one made while the token was
        // renewed after it. The reviews of 2026-12-12.)
        reply = put("/v1/me/player/play?device_id=" + url_escaped(device));
        if (ended) return *ended;
    }
    if (reply.status == 429 || (reply.status == 0 && renewal_waits())) return Start::wait;
    if (reply.status == 403) {
        problem("Spotify only lets Premium accounts start a playlist from another application");
        return Start::done;
    }
    if (reply.status != 200 && reply.status != 202 && reply.status != 204) {
        problem(std::format("the playlist could not be started ({})", reply.status));
        return Start::done;
    }
    say(logging::Level::debug, "started playlist " + playlist + (track.empty() ? std::string() : " at " + track) + ".");
    return Start::done;
}

void run() noexcept {
    const bool initialized = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); // (the pictures are converted on this thread)
    read_kept();
    try {
        if (!token().empty()) fetch_playlists();
    } catch (...) {}
    for (;;) {
        // (A playlist held comes first, once nothing it waited on is left: Spotify's wait is
        // over, and for one of the game's own the game's music plays. due_now.)
        std::string command = due_now();
        // (On its way from here until this turn of the loop is over, whatever it comes to:
        // said held until the note_kept below, and counted as being done from now.)
        Doing doing(command);
        if (command.empty()) note_kept(); // (one let go of while it waited is no longer held)
        bool held{};
        {
            std::unique_lock lock(mutex);
            // (One picked since, waiting in line, is the newer: it is started instead. A let-go
            // waiting means the player has played something else.)
            if (!command.empty() && std::any_of(commands.begin(), commands.end(), [](const std::string& waiting) { return waiting.starts_with("play ") || waiting == "unpick"; })) {
                command.clear();
                doing.end();
            }
            held = !command.empty();
            if (command.empty()) {
                is_busy = false;
                const auto ready = [] { return !commands.empty(); };
                // (Woken for a play that is held, when its wait is over: Spotify's, or the
                // sign-in's, which had no time to wake for. And in a moment for one of the
                // game's own, to look whether the game plays again, and whether the player has
                // asked something else meanwhile.)
                if (const auto until = hold.wake_at(GetTickCount64(), wait_until())) {
                    const auto tick = GetTickCount64();
                    if (!wake.wait_for(lock, std::chrono::milliseconds(*until > tick ? *until - tick : 0), ready)) continue; // (the wait is over)
                } else {
                    wake.wait(lock, ready);
                }
                command = std::move(commands.front());
                commands.pop_front();
                doing.take(command); // (before the line is said again: OwnStarts)
                own_starts.lined(commands);
            }
            is_busy = command != "queue" && command != "unpick"; // (a look at the queue is not something the player waits on)
        }
        try {
            if (command == "login") sign_in();
            else if (command == "queue") fetch_queue();
            else if (command == "unpick") hold.clear();
            else if (command == "refresh") fetch_playlists();
            else if (command.starts_with("client ")) {
                {
                    std::lock_guard lock(mutex);
                    client_id = command.substr(7);
                }
                renew_after = 0; // (another application's id: asked anew)
                keep();
            }
            else if (command == "logout") {
                access_token.clear();
                {
                    std::lock_guard lock(mutex);
                    refresh_token.clear();
                    known.clear();
                    lined_up.clear();
                    device_pick.forget();
                    user_name.clear();
                    problem_text.clear();
                }
                keep();
                forget_saved();
                hold.clear();
            } else if (held) {
                run_play(command); // (started as held: another wait counts from when it was picked)
            } else if (command.starts_with("play ")) {
                play_picked(std::move(command));
            }
        } catch (...) {}
        // (One of the game's own that was held has now been started, held again, or let go of.)
        note_kept();
    }
    if (initialized) CoUninitialize();
}
void ask(std::string command) {
    start();
    {
        std::lock_guard lock(mutex);
        // (Of picks and let-gos, only the last asked for matters: spotify_web_wait.h.)
        line_up(commands, std::move(command));
        own_starts.lined(commands);
    }
    wake.notify_one();
}
} // namespace

void start() noexcept {
    if (started.exchange(true)) return;
    try {
        std::thread(run).detach();
    } catch (...) {}
}
void set_client(const std::string& id) { ask("client " + id); }
std::string client() {
    std::lock_guard lock(mutex);
    return client_id;
}
void login() { ask("login"); }
void logout() {
    // (The player's own doing, and the end of what the game was to start for them by itself:
    // counted now, not when Spotify's thread comes to it, which a start in line before it is
    // looked at against. It was not counted, and that start was made. The review, 2026-12-12.)
    external_player::selected();
    ask("logout");
}
void forget_pick() noexcept {
    try {
        {
            // (Nor is the playlist kept for the game's device the one meant any longer.)
            std::lock_guard lock(mutex);
            device_pick.forget();
        }
        if (started.load()) ask("unpick");
    } catch (...) {}
}
void refresh() { ask("refresh"); }
namespace {
// Starts what was picked: on the game's own device when an account is on it, in Spotify's app
// otherwise.
void start_picked(const std::string& playlist, const std::string& track, std::optional<std::uint64_t> wanted_for = std::nullopt) {
    // On the game's own device (spotify_device.h) when an account is on it: it is told itself.
    // (A pick held through Spotify's wait is let go: this one is newer.)
    if (spotify_device::connected()) {
        forget_pick();
        {
            std::lock_guard lock(mutex);
            device_pick.picked(playlist, track, GetTickCount64(), external_player::selection());
        }
        if (playlist != liked_songs) return spotify_device::load("spotify:playlist:" + playlist, track);
        // (Five hundred at the most, from the picked song on, or the last five hundred when it is
        // near the end: before more than fifty were fetched there were never more.)
        std::vector<std::string> uris;
        std::size_t index{};
        {
            std::lock_guard lock(mutex);
            for (const auto& known_playlist : known)
                if (known_playlist.id == liked_songs)
                    for (const auto& song : known_playlist.tracks) {
                        if (song.uri == track) index = uris.size();
                        uris.push_back(song.uri);
                    }
        }
        const std::size_t from = uris.size() > 500 ? std::min(index, uris.size() - 500) : 0;
        std::string tracks;
        for (std::size_t i = from; i < uris.size() && i < from + 500; ++i) tracks += (tracks.empty() ? "" : " ") + uris[i];
        if (!tracks.empty()) spotify_device::load_tracks(tracks, static_cast<unsigned>(index - from));
        return;
    }
    // (Played in Spotify's app: a device whose connection to Spotify has dropped is not to take
    // the playing back over it once it is on again, spotify_device.h.)
    spotify_device::let_go();
    // (With the time it is asked at: it is made within two minutes of now, or not at all.)
    ask(play_command(playlist, track, wanted_for, GetTickCount64()));
}
} // namespace
void play(const std::string& playlist, const std::string& track) {
    // (The player's own pick: what the game was about to do for them by itself is let go, and so
    // is a playlist kept for the game's device before this one. And it is music asked for,
    // whatever they had paused before it.)
    external_player::picked();
    {
        std::lock_guard lock(mutex);
        device_pick.forget();
    }
    start_picked(playlist, track);
}
Again play_again_here(std::uint64_t within_ms, std::uint64_t selection) {
    // (The player has asked something else of their music since: nothing is started for them,
    // which is not the same as there being no playlist to start.)
    if (external_player::selection() != selection) return Again::cancelled;
    std::optional<DevicePick::Pick> pick;
    {
        std::lock_guard lock(mutex);
        if (refresh_token.empty()) return Again::none;
        pick = device_pick.again(GetTickCount64(), within_ms, selection);
    }
    if (!pick) return Again::none;
    // (Good for this selection only, however long it waits its turn: run_play.)
    start_picked(pick->playlist, pick->track, selection);
    return Again::started;
}
bool start_kept(std::uint64_t selection) noexcept {
    try {
        return own_starts.any(selection, [] { return GetTickCount64(); });
    } catch (...) {
        return false;
    }
}
std::vector<Playlist> playlists() {
    std::lock_guard lock(mutex);
    return known;
}
std::vector<Queued> queue() {
    std::lock_guard lock(mutex);
    return refresh_token.empty() ? std::vector<Queued>{} : lined_up;
}
void want_queue(bool now) {
    {
        std::lock_guard lock(mutex);
        if (refresh_token.empty()) return;
    }
    const auto tick = GetTickCount64();
    if (!now && tick - queue_asked.load(std::memory_order_relaxed) < 4000) return;
    queue_asked.store(tick, std::memory_order_relaxed);
    ask("queue");
}
State state() {
    std::lock_guard lock(mutex);
    return {!client_id.empty(), !refresh_token.empty(), is_busy, user_name, problem_text, known.size()};
}
} // namespace dingosdk::spotify_web
