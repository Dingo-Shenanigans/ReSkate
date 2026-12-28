#include "world_detail.h"
#include "world_views.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/world_partition.h"
#include <Windows.h>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

namespace dingosdk::world_detail {
namespace {
namespace build = addr::world_partition;

using Update = void (*)(std::uintptr_t partition);
using CreateAgent = std::uintptr_t (*)(std::uintptr_t partition, const std::uintptr_t* name, const void* parameters);
using RemoveAgent = void (*)(std::uintptr_t partition, const std::uintptr_t* name);
using MakeString = void (*)(std::uintptr_t* out, const char* characters, std::uint32_t length);

constexpr std::uint64_t kept_ms = 3000;  // a view gone this long: its place is let go
constexpr std::uint64_t retry_ms = 5000; // a place the game did not make is asked for again after this
constexpr int spare_agents = 3;          // places of the game's 16 always left to the game

using SetSecondView = void (*)(std::uintptr_t manager, const float* transform, int, int, float fov_degrees);
using ClearSecondView = void (*)(std::uintptr_t manager, int, int);
using ManagerView = std::uintptr_t (*)(std::uintptr_t manager, int, int);

// A view's place in the game's detailed world, one for each of the level's two roles: the player's own place has one of
// each (the camera's and the player's), and what each loads is the level's data. All of it is the thread's that runs
// the game's update.
constexpr std::size_t roles = 2;
struct Place {
    std::uintptr_t name{};      // the game's string for its name, made once and kept
    std::uintptr_t agent{};     // the game's agent, while there is one (the game's to free)
    std::uintptr_t partition{}; // the partition it was made in
    std::uint64_t wanted{}, retry_at{};
};
struct State {
    std::uintptr_t base{};
    Update original{};
    bool started{};
    std::array<Place, world_views::most * roles> places;
    unsigned said{};
    bool second_view{};          // the game's view has its second transform from here
    int second_of{-1};           // (the view it was last given to)
    std::uint64_t second_wanted{};
    std::array<float, 16> second_transform{}; // (the last given it)
    // The places kept loaded (keep): asked for by the client thread, read by the game's.
    struct Kept {
        std::string owner;
        std::array<float, 3> place{};
        std::uint64_t until{};
    };
    std::mutex kept_mutex;
    std::array<Kept, most_kept> kept;
    std::array<Place, most_kept> kept_places;
};
State& state() {
    static auto* value = new State; // the process's lifetime: the game's thread calls in until the end
    return *value;
}

// What the game is asked or told, each behind a guard of its own: a fault in the game's code is the place's loss, not
// the game's.
bool make_name(std::uintptr_t base, std::uintptr_t& name, const char* characters) noexcept {
    __try {
        reinterpret_cast<MakeString>(base + build::make_string_contract.rva)(&name, characters, static_cast<std::uint32_t>(std::strlen(characters)));
        return name != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool remove_agent(std::uintptr_t base, std::uintptr_t partition, const std::uintptr_t& name) noexcept {
    __try {
        reinterpret_cast<RemoveAgent>(base + build::remove_agent_contract.rva)(partition, &name);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// (Any of its name is removed first: one already there is the game's own breakpoint.)
std::uintptr_t create_agent(std::uintptr_t base, std::uintptr_t partition, const std::uintptr_t& name, const float* transform,
                            std::int32_t role) noexcept {
    __try {
        reinterpret_cast<RemoveAgent>(base + build::remove_agent_contract.rva)(partition, &name);
        alignas(16) unsigned char parameters[build::parameters_size];
        std::memset(parameters, 0, sizeof(parameters));
        const std::int32_t realm = 0, kind = build::kind_placed, player = build::no_player;
        std::memcpy(parameters + build::parameters_realm_offset, &realm, sizeof(realm));
        std::memcpy(parameters + build::parameters_kind_offset, &kind, sizeof(kind));
        std::memcpy(parameters + build::parameters_transform_offset, transform, 16 * sizeof(float));
        parameters[build::parameters_transform_given_offset] = 1;
        std::memcpy(parameters + build::parameters_player_offset, &player, sizeof(player));
        std::memcpy(parameters + build::parameters_role_offset, &role, sizeof(role));
        return reinterpret_cast<CreateAgent>(base + build::create_agent_contract.rva)(partition, &name, parameters);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
bool move_agent(std::uintptr_t agent, const float* transform) noexcept {
    __try {
        std::memcpy(reinterpret_cast<void*>(agent + build::agent_transform_offset), transform, 16 * sizeof(float));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// The game's view's second transform set to a view's camera, or cleared: only through the two functions known, where
// the view manager's own table has them.
bool second_view(std::uintptr_t base, const float* transform) noexcept {
    __try {
        const std::uintptr_t manager = *reinterpret_cast<std::uintptr_t*>(base + build::view_manager);
        if (!manager) return false;
        const std::uintptr_t table = *reinterpret_cast<std::uintptr_t*>(manager);
        if (*reinterpret_cast<std::uintptr_t*>(table + build::view_manager_set_slot) != base + build::set_second_view_contract.rva ||
            *reinterpret_cast<std::uintptr_t*>(table + build::view_manager_clear_slot) != base + build::clear_second_view_contract.rva)
            return false;
        if (transform) reinterpret_cast<SetSecondView>(base + build::set_second_view_contract.rva)(manager, transform, 0, 0, -1.0f);
        else reinterpret_cast<ClearSecondView>(base + build::clear_second_view_contract.rva)(manager, 0, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// Whether the game's view's second transform is another's now: off, or not the one given it last (`transform`). The
// game's in-menu focus gives it its own as a menu opens, which is when the views stop.
bool second_view_taken(std::uintptr_t base, const float* transform) noexcept {
    __try {
        const std::uintptr_t manager = *reinterpret_cast<std::uintptr_t*>(base + build::view_manager);
        if (!manager) return false;
        const std::uintptr_t table = *reinterpret_cast<std::uintptr_t*>(manager);
        if (*reinterpret_cast<std::uintptr_t*>(table + build::view_manager_set_slot) != base + build::set_second_view_contract.rva ||
            *reinterpret_cast<std::uintptr_t*>(table + build::view_manager_clear_slot) != base + build::clear_second_view_contract.rva)
            return false;
        const std::uintptr_t view = reinterpret_cast<ManagerView>(*reinterpret_cast<std::uintptr_t*>(table + build::view_manager_view_slot))(manager, 0, 0);
        if (!view) return false;
        if (!*reinterpret_cast<const std::uint8_t*>(view + build::second_view_on_offset)) return true;
        return std::memcmp(reinterpret_cast<const void*>(view + build::second_view_transform_offset), transform, 16 * sizeof(float)) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// Still the agent that was made: the game's agent, one that stays where it is put, in the client's realm, its place
// among the partition's taken.
bool ours(std::uintptr_t base, std::uintptr_t partition, std::uintptr_t agent) noexcept {
    std::uintptr_t table{};
    std::int32_t realm{-1}, kind{-1};
    std::uint8_t place{0xff};
    std::uint64_t taken{};
    return memory::peek(agent, table) && table == base + build::agent_vtable && memory::peek(agent + build::agent_realm_offset, realm) && realm == 0 &&
           memory::peek(agent + build::agent_kind_offset, kind) && kind == build::kind_placed &&
           memory::peek(agent + build::agent_place_offset, place) && place < build::most_agents &&
           memory::peek(partition + build::partition_agents_in_use_offset, taken) && (taken >> place & 1);
}

// A place of the game's kept on `transform` while `wanted`, else let go `kept_ms` after it last was: made when the
// game has room for it, moved, or removed. `what` says whose it is in the log.
void tend_place(State& s, std::uintptr_t partition, Place& place, const char* name, bool wanted, const float* transform, std::size_t role,
                const char* what, std::size_t number, std::uint64_t now) {
    // (Another partition: the level's went, and its agents with it.)
    if (place.agent && place.partition != partition) place.agent = 0;
    if (!wanted) {
        if (place.agent && now - place.wanted > kept_ms) {
            (void)remove_agent(s.base, partition, place.name);
            place.agent = 0;
            if (s.said < 24) {
                ++s.said;
                logging::printf(logging::Level::info, logging::Channel::graphics, "%s %zu: the world round it is let go (role %zu).", what, number, role);
            }
        }
        return;
    }
    place.wanted = now;
    if (place.agent && !ours(s.base, partition, place.agent)) place.agent = 0;
    if (place.agent) {
        if (!move_agent(place.agent, transform)) place.agent = 0;
        return;
    }
    if (now < place.retry_at) return;
    place.retry_at = now + retry_ms;
    std::uint64_t taken{};
    if (!memory::peek(partition + build::partition_agents_in_use_offset, taken)) return;
    const int in_use = std::popcount(taken & ((1ull << build::most_agents) - 1));
    if (in_use + 1 + spare_agents > static_cast<int>(build::most_agents)) { // (spare_agents still free after it)
        if (s.said < 24) {
            ++s.said;
            logging::printf(logging::Level::warning, logging::Channel::graphics, "%s %zu: the game loads round %d places already: none is left for it.", what,
                            number, in_use);
        }
        return;
    }
    if (!place.name && !make_name(s.base, place.name, name)) return;
    place.agent = create_agent(s.base, partition, place.name, transform, static_cast<std::int32_t>(role));
    place.partition = partition;
    if (place.agent && !ours(s.base, partition, place.agent)) place.agent = 0;
    if (s.said < 24) {
        ++s.said;
        if (place.agent)
            logging::printf(logging::Level::info, logging::Channel::graphics,
                            "%s %zu: the game loads the world round it too (role %zu; %.0f, %.0f, %.0f; %d places before it), on thread %lu.", what, number,
                            role, transform[12], transform[13], transform[14], in_use, GetCurrentThreadId());
        else
            logging::printf(logging::Level::warning, logging::Channel::graphics, "%s %zu: the game made no place to load the world round it (role %zu).", what,
                            number, role);
    }
}

// Before the game's update of the client's detailed world: each view's places made, moved to its camera, or let go;
// the game's view's second transform kept on the camera of the view that looks at what is farthest from the game's own
// (what is near the game's camera it loads for that already); and each kept place tended as a player's.
void tend(State& s, std::uintptr_t partition) {
    std::uintptr_t client{}, ready{};
    if (!memory::peek(s.base + build::partitions, client) || client != partition) return;
    if (!memory::peek(partition + build::partition_ready_offset, ready) || !ready) return;
    static constexpr std::array<const char*, world_views::most * roles> names{"ReSkateWorldView1", "ReSkateWorldView1Player", "ReSkateWorldView2",
                                                                              "ReSkateWorldView2Player"};
    static constexpr std::array<const char*, most_kept> kept_names{"ReSkateKeptPlace1", "ReSkateKeptPlace2"};
    const auto now = GetTickCount64();
    std::array<bool, world_views::most> wanted{};
    std::array<std::array<float, 16>, world_views::most> transforms{};
    int farthest = -1;
    float farthest_apart = -1.0f;
    for (std::size_t view = 0; view < world_views::most; ++view) {
        std::array<float, 12> camera{};
        std::array<float, 3> game_eye{};
        wanted[view] = world_views::place(static_cast<int>(view), camera, &game_eye);
        // Rows as the game's own camera's transform has them (right, up, back: world_partition.h), and its position with
        // the 1 after it that the game's own transforms have. (Set every tick, changed or not: the game's view may have been given another meanwhile.)
        auto& transform = transforms[view];
        for (std::size_t r = 0; r < 4; ++r)
            for (std::size_t c = 0; c < 3; ++c) transform[r * 4 + c] = camera[r * 3 + c];
        transform[15] = 1.0f;
        if (!wanted[view]) continue;
        const float dx = camera[9] - game_eye[0], dy = camera[10] - game_eye[1], dz = camera[11] - game_eye[2];
        const float apart = dx * dx + dy * dy + dz * dz;
        if (apart > farthest_apart) farthest_apart = apart, farthest = static_cast<int>(view);
    }
    bool second_set = false;
    if (farthest >= 0) {
        alignas(32) float transform[16]{};
        std::memcpy(transform, transforms[static_cast<std::size_t>(farthest)].data(), sizeof(transform));
        if (second_view(s.base, transform)) {
            second_set = true;
            s.second_wanted = now;
            std::memcpy(s.second_transform.data(), transform, sizeof(transform));
            if (s.second_of != farthest && s.said < 24) {
                ++s.said;
                logging::printf(logging::Level::info, logging::Channel::graphics,
                                "World view %d: the game's view has its camera as its second place to load meshes and textures for.", farthest + 1);
            }
            s.second_of = farthest;
            s.second_view = true;
        }
    }
    for (std::size_t view = 0; view < world_views::most; ++view) {
        alignas(32) float transform[16]{};
        std::memcpy(transform, transforms[view].data(), sizeof(transform));
        for (std::size_t role = 0; role < roles; ++role) {
            const std::size_t i = view * roles + role;
            tend_place(s, partition, s.places[i], names[i], wanted[view], transform, role, "World view", view + 1, now);
        }
    }
    // The kept places, as players (role 1): what a player standing there would find is there, collision and all.
    std::array<bool, most_kept> keep_wanted{};
    std::array<std::array<float, 3>, most_kept> keep_at{};
    {
        std::lock_guard lock(s.kept_mutex);
        for (std::size_t k = 0; k < most_kept; ++k) {
            keep_wanted[k] = !s.kept[k].owner.empty() && now < s.kept[k].until;
            keep_at[k] = s.kept[k].place;
        }
    }
    for (std::size_t k = 0; k < most_kept; ++k) {
        alignas(32) float transform[16]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, keep_at[k][0], keep_at[k][1], keep_at[k][2], 1};
        tend_place(s, partition, s.kept_places[k], kept_names[k], keep_wanted[k], transform, 1, "Kept place", k + 1, now);
    }
    if (s.second_view && !second_set && now - s.second_wanted > kept_ms) {
        // (Not when the game has given it another since: its in-menu focus does as a menu opens, and the views stop then.)
        if (!second_view_taken(s.base, s.second_transform.data())) (void)second_view(s.base, nullptr);
        s.second_view = false;
        s.second_of = -1;
    }
    // Fewer than spare_agents of the game's places free (more players came, or the game made places of its own): ours let
    // go, the kept places first, until there are or none of ours is left.
    std::uint64_t taken{};
    if (!memory::peek(partition + build::partition_agents_in_use_offset, taken)) return;
    int free_now = static_cast<int>(build::most_agents) - std::popcount(taken & ((1ull << build::most_agents) - 1));
    std::array<Place*, most_kept + world_views::most * roles> order{};
    std::size_t at = 0;
    for (auto& place : s.kept_places) order[at++] = &place;
    for (auto it = s.places.rbegin(); it != s.places.rend(); ++it) order[at++] = &*it;
    for (Place* place : order) {
        if (free_now >= spare_agents) break;
        if (!place->agent || place->partition != partition) continue;
        (void)remove_agent(s.base, partition, place->name);
        place->agent = 0;
        place->retry_at = now + retry_ms;
        ++free_now;
        if (s.said < 24) {
            ++s.said;
            logging::printf(logging::Level::warning, logging::Channel::graphics,
                            "World views: the game has fewer than %d of its places free: one of ReSkate's is let go of.", spare_agents);
        }
    }
}

void update_hook(std::uintptr_t partition) {
    auto& s = state();
    try {
        tend(s, partition);
    } catch (...) { /* A place not kept is never worth the game's update. */ }
    s.original(partition);
}
}

void start(std::uintptr_t base) noexcept {
    auto& s = state();
    if (s.started || !base) return;
    s.started = true;
    for (const auto& contract : build::contracts) {
        std::array<unsigned char, 32> actual{};
        if (!memory::peek(base + contract.rva, actual) || actual != contract.bytes) {
            logging::log(logging::Level::warning, logging::Channel::graphics,
                         "World views: this game's detailed world is not as ReSkate knows it (the native contract at 0x{:x} did not match): a view far "
                         "from the player shows what the game has loaded there.",
                         contract.rva);
            return;
        }
    }
    s.base = base;
    void* const target = reinterpret_cast<void*>(base + build::update_contract.rva);
    void* original{};
    HookStatus status;
    {
        HookBatch batch;
        status = hook_prepare(target, reinterpret_cast<void*>(&update_hook), &original);
        if (status == HookOk && !original) status = HookUnsupportedFunction;
        if (status == HookOk) {
            s.original = reinterpret_cast<Update>(original); // published before the hook is on
            status = hook_enable(target);
            if (status != HookOk) (void)hook_remove(target);
        }
    }
    if (status != HookOk) {
        logging::log(logging::Level::warning, logging::Channel::graphics, "World views: hooking the game's detailed world failed ({}).",
                     hook_status_string(status));
        return;
    }
    logging::write(logging::Level::info, logging::Channel::graphics, "World views: the game's detailed world is hooked for this session.");
}
bool keep(std::string_view owner, std::size_t index, std::optional<std::array<float, 3>> place) noexcept {
    try {
        if (owner.empty()) return false;
        auto& s = state();
        const auto now = GetTickCount64();
        std::lock_guard lock(s.kept_mutex);
        // Its own place (index) among the owner's: the one it had, else a free one (or one whose lease ran out).
        const std::string key = std::string(owner) + '#' + std::to_string(index);
        State::Kept* mine = nullptr;
        for (auto& k : s.kept)
            if (k.owner == key) mine = &k;
        if (!place) {
            if (mine) mine->until = 0, mine->owner.clear();
            return true;
        }
        if (!std::isfinite((*place)[0]) || !std::isfinite((*place)[1]) || !std::isfinite((*place)[2])) return false;
        if (!mine)
            for (auto& k : s.kept)
                if (k.owner.empty() || now >= k.until) {
                    mine = &k;
                    break;
                }
        if (!mine) return false;
        mine->owner = key;
        mine->place = *place;
        mine->until = now + 300;
        return true;
    } catch (...) {
        return false;
    }
}

void release(std::string_view owner) noexcept {
    try {
        auto& s = state();
        const std::string prefix = std::string(owner) + '#';
        std::lock_guard lock(s.kept_mutex);
        for (auto& k : s.kept)
            if (k.owner.starts_with(prefix)) k.until = 0, k.owner.clear();
    } catch (...) {}
}
}
