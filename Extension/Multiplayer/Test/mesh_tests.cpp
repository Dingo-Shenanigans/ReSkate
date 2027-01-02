// Exercises the real session admission/routing implementation with an in-memory
// Steam transport. Native actors/UI are stubbed; no game process is opened.
#include "Extension/Multiplayer/Session/session.cpp"
#include "Extension/Multiplayer/Session/session_view.cpp"
#include "Extension/Multiplayer/Session/session_send.cpp"
#include "Extension/Multiplayer/Session/session_receive.cpp"
#include "Extension/Multiplayer/Session/session_commands.cpp"
#include "Extension/Multiplayer/Session/session_party.cpp"
#include "Engine/Game/World/park_randomization.h"
#include <iostream>
#include <map>
#include <set>

namespace dingosdk {
bool read_local_camera_transform(std::uintptr_t, std::uintptr_t, std::array<float, 16>&) noexcept { return false; }
ParksModel simulated_parks;
std::vector<std::pair<std::uint64_t, ParkChoices>>* simulated_park_receives{};
std::uint64_t simulated_park_receiver{};
ParksModel local_profile_parks() { return simulated_parks; }
void set_lobby_park_mode(bool, bool) {}
bool simulated_object_guest{};
void set_lobby_object_guest(bool guest) { simulated_object_guest = guest; }
WorldLayersModel simulated_host_layers;
WorldLayersModel local_profile_world_layers() { return simulated_host_layers; }
void apply_host_world_layers(bool, const WorldLayerChoices &) {}
void apply_host_park_choices(const ParkChoices& choices) {
    if (simulated_park_receives) simulated_park_receives->emplace_back(simulated_park_receiver, choices);
}
std::optional<NetworkObjectSnapshot> capture_local_network_objects() { return {}; }
void set_remote_network_objects(std::string_view, std::span<const NetworkObjectOwner>) {}
void clear_remote_network_objects() {}
void set_network_object_owner_solid(std::uint64_t, bool) {}
std::vector<std::pair<std::uint64_t, std::uint64_t>> removed_object_owners;
void remove_remote_network_objects(std::uint64_t owner, std::uint64_t epoch) {
    if (owner && epoch) removed_object_owners.emplace_back(owner, epoch);
}
std::string network_object_status() { return {}; }
bool simulated_placement_allowed = true;
void set_lobby_object_placement_allowed(bool allowed) { simulated_placement_allowed = allowed; }
bool simulated_scaling_allowed = true;
void set_lobby_object_scaling_allowed(bool allowed) noexcept { simulated_scaling_allowed = allowed; }
unsigned simulated_object_limit{};
void set_lobby_object_limit(unsigned limit) noexcept { simulated_object_limit = limit; }
unsigned lobby_object_limit() noexcept { return simulated_object_limit; }
unsigned simulated_guest_wipes{};
bool clear_lobby_guest_objects() { ++simulated_guest_wipes; return true; }
}
namespace dingosdk {
// (The session groups its hook installs; no hook is installed here.)
HookBatch::HookBatch() noexcept {}
HookBatch::~HookBatch() {}
bool teleport_local_skater(const std::array<float, 3>&) { return true; }
ControllerBindingsModel local_profile_controller_bindings() { return {}; }
void update_board_lock(std::uintptr_t, std::uintptr_t, bool) noexcept {}
// Given no entity, both forget the colours of the item's own that they saved.
unsigned hoodie_colours_forgotten{}, board_colours_forgotten{};
void update_developer_hoodie(std::uintptr_t, std::uintptr_t entity, std::uint64_t, std::uint64_t, DeveloperHoodieState &,
                             const multiplayer::MarkStyles &) noexcept { hoodie_colours_forgotten += !entity; }
void update_developer_board(std::uintptr_t, std::uintptr_t entity, std::uint64_t, std::uint64_t, DeveloperBoardState &,
                            const multiplayer::MarkStyles &) noexcept { board_colours_forgotten += !entity; }
}
namespace dingosdk::multiplayer {
// The backend's lists are not read here: a check lists the players it means.
std::set<std::pair<std::uint64_t, IdentityList>> simulated_identities;
bool identity_listed(std::uint64_t id, IdentityList list) noexcept { return simulated_identities.contains({id, list}); }
bool local_allows_player_collision(std::uintptr_t, std::uintptr_t) noexcept { return false; }
void update_remote_collision(std::uintptr_t, std::uintptr_t, const Pose &, bool, std::uint64_t) noexcept {}
unsigned collisions_cleared{};
void clear_remote_collision(std::uintptr_t) noexcept { ++collisions_cleared; }
void expire_remote_collision(std::uintptr_t, std::uint64_t) noexcept {}
}
namespace dingosdk::mods {
// Every simulated player runs the same process, so they share one scoring state.
ScoringState simulated_scoring{true, 0, {}};
ScoringState scoring_state() noexcept { return simulated_scoring; }
}
namespace dingosdk::physics_tuning {
void prepare() noexcept {}
std::optional<Encoded> local_differences(std::uintptr_t, std::size_t) { return {}; }
void enforce(std::uintptr_t, std::uintptr_t, std::span<const std::uint8_t>) noexcept {}
void release(std::uintptr_t) noexcept {}
std::string status() { return {}; }
}
namespace dingosdk::profile_runtime {
void install_script_error_log(std::uintptr_t) noexcept {}
void install_board_wear_hold(std::uintptr_t) noexcept {}
// No paid store items in the mesh's outfits (session.cpp leaves them out of reskate.session.outfit).
bool reserved_cosmetic(std::string_view) { return false; }
bool simulated_profile_store_ready = true;
std::map<std::string, Json, std::less<>> simulated_profile;
bool local_profile_store_ready() noexcept { return simulated_profile_store_ready; }
std::optional<bool> local_preference(std::string_view key) noexcept {
    const auto value = local_value(key);
    if (value && value->is_boolean()) return value->get<bool>();
    return {};
}
void set_local_preference(std::string_view key, bool value) noexcept {
    set_local_values({{std::string(key), value}});
}
std::optional<Json> local_value(std::string_view key) noexcept {
    if (!simulated_profile_store_ready) return {};
    const auto it = simulated_profile.find("ReSkate." + std::string(key));
    if (it == simulated_profile.end()) return {};
    return it->second;
}
void set_local_values(const std::vector<std::pair<std::string, Json>>& values) noexcept {
    if (!simulated_profile_store_ready) return;
    for (const auto& [key, value] : values) simulated_profile["ReSkate." + key] = value;
}
}

namespace dingosdk::multiplayer {
// Voice capture and playback need audio devices; the mesh carries no voice here.
struct VoiceChat::Impl {};
VoiceChat::VoiceChat() = default;
VoiceChat::~VoiceChat() = default;
void VoiceChat::configure(VoiceSettings) {}
VoiceModel VoiceChat::model() const { return {}; }
void VoiceChat::mute(std::uint64_t, bool) {}
void VoiceChat::volume(std::uint64_t, float) {}
void VoiceChat::update(VoiceScene) {}
void VoiceChat::reset() {}
void VoiceChat::process_native(std::uintptr_t) noexcept {}
void VoiceChat::receive(const Packet&) {}
std::vector<VoiceData> VoiceChat::take_capture() { return {}; }
}
// No plugins, throwdown kit, skater push or local profile: the session's calls into them find nothing.
namespace dingosdk {
bool prepare_on_board_teleport(std::uintptr_t, std::uintptr_t) noexcept { return false; }
PlayerCardModel local_profile_player_card() { return {}; }
}
namespace dingosdk::skater_push {
bool holding() noexcept { return false; }
}
namespace dingosdk::throwdowns::kit {
Match match() noexcept { return {}; }
bool hidden(std::uint64_t) noexcept { return false; }
}
namespace dingosdk::plugins {
void receive_message(std::uint64_t, const std::vector<std::uint8_t>&, bool) noexcept {}
std::vector<std::vector<std::uint8_t>> take_outgoing() noexcept { return {}; }
}
namespace dingosdk::cosmetic_cache {
Settings simulated_cc_settings{};
Settings cached_settings() { return simulated_cc_settings; }
std::map<std::string, std::filesystem::path> simulated_cached_items;
std::map<std::string, std::string> simulated_cached_mods;
std::optional<std::filesystem::path> find_cached_item(const std::string& item_lower, std::uint64_t) {
    const auto it = simulated_cached_items.find(item_lower);
    return it != simulated_cached_items.end() ? std::optional{it->second} : std::nullopt;
}
std::string find_cached_item_mod(const std::string& item_lower) {
    const auto it = simulated_cached_mods.find(item_lower);
    return it != simulated_cached_mods.end() ? it->second : std::string{};
}
bool decode_item_blob(std::span<const std::byte> blob, std::vector<std::byte>& out_toc,
                      std::vector<std::byte>& out_cas, std::string& error) {
    if (blob.empty()) { error = "empty"; return false; }
    out_toc.assign(blob.begin(), blob.end());
    out_cas.assign(blob.begin(), blob.end());
    return true;
}
bool save_item_blob(const std::string& item_lower, std::span<const std::byte>,
                    std::filesystem::path& out_path, std::string&, std::string_view mod_folder) {
    out_path = std::filesystem::path("mem_cache") / (item_lower + ".rcos");
    simulated_cached_items[item_lower] = out_path;
    if (!mod_folder.empty()) simulated_cached_mods[item_lower] = std::string(mod_folder);
    return true;
}
std::size_t evict_to_cap(std::uint64_t, const std::filesystem::path&) { return 0; }
}
namespace dingosdk::live_cosmetics {
std::set<std::string> simulated_installed_items;
std::set<std::string> simulated_streamed_items;
std::vector<std::pair<std::string, std::filesystem::path>> simulated_mount_requests;
std::map<std::string, std::vector<std::byte>> simulated_blobs;
bool simulated_index_ready = true;
bool simulated_policy_enabled{};
bool simulated_policy_friends{};
std::vector<std::uint64_t> simulated_policy_friends_ids;
std::vector<std::uint64_t> simulated_policy_ignored_ids;
std::atomic<std::uint64_t> simulated_policy_rev{1};

std::uint64_t catalog_revision() noexcept { return 1; }
void warm_item_packages() noexcept {}
bool item_index_is_ready() noexcept { return simulated_index_ready; }
void request_load_cached_item(std::string item_lower, std::filesystem::path file_path) {
    simulated_mount_requests.emplace_back(std::move(item_lower), std::move(file_path));
}
bool is_catalog_item_installed(std::string_view item_name) {
    return simulated_installed_items.contains(std::string(item_name));
}
bool is_streamed_item(std::string_view item_name) noexcept {
    return simulated_streamed_items.contains(std::string(item_name));
}
bool extract_item_blob(const std::string& item_name, std::vector<std::byte>& out_blob,
                       std::string& error, std::string* out_mod_folder) {
    const auto it = simulated_blobs.find(item_name);
    if (it == simulated_blobs.end()) { error = "missing"; return false; }
    out_blob = it->second;
    if (out_mod_folder) *out_mod_folder = "Test-Mod";
    return true;
}
bool validate_decoded_item(std::span<const std::byte>, std::span<const std::byte>, std::string&) { return true; }
void update_streamed_cosmetics_policy(bool enabled, bool friends_only,
                                      std::vector<std::uint64_t> friend_ids,
                                      std::vector<std::uint64_t> ignored_ids) {
    simulated_policy_enabled = enabled;
    simulated_policy_friends = friends_only;
    simulated_policy_friends_ids = std::move(friend_ids);
    simulated_policy_ignored_ids = std::move(ignored_ids);
    simulated_policy_rev.fetch_add(1, std::memory_order_relaxed);
}
bool streamed_cosmetics_allowed_for(std::uint64_t player) noexcept {
    if (!simulated_policy_enabled) return false;
    if (std::ranges::find(simulated_policy_ignored_ids, player) != simulated_policy_ignored_ids.end()) return false;
    if (simulated_policy_friends &&
        std::ranges::find(simulated_policy_friends_ids, player) == simulated_policy_friends_ids.end())
        return false;
    return true;
}
std::uint64_t streamed_cosmetics_policy_revision() noexcept { return simulated_policy_rev.load(std::memory_order_relaxed); }
}
namespace dingosdk::mod_store {
std::shared_ptr<const Listing> listing() { return {}; }
PackageSafety package_safety(std::string_view) { return PackageSafety::safe_listed; }
}
namespace dingosdk::item_origins {
std::set<std::string> simulated_game_items;
bool game_item(std::string_view key) { return simulated_game_items.contains(std::string(key)); }
}

namespace dingosdk::multiplayer {
struct SimulatedNetwork {
    static inline std::set<std::pair<std::uint64_t, std::uint64_t>> blocked;
    static inline bool lose_unreliable{}, lose_reports{};
    static inline bool slow_join{};
    static inline bool cosmetics_first{}, audit_lanes{};
    static inline std::uint64_t hold_control_to{};
    static inline std::array<unsigned, 3> lane_sends{};
    static inline std::map<std::uint64_t, std::uint64_t> queues;
    // What a message's arrival time is (TransportMessage::arrived); 0: the transport does not say.
    static inline std::uint64_t clock{};
    static std::pair<std::uint64_t, std::uint64_t> pair(std::uint64_t a, std::uint64_t b) {
        return {std::min(a, b), std::max(a, b)};
    }
};
struct SteamTransport::Impl {
    static inline std::uint64_t next_id = 76561198000000000ULL;
    static inline std::map<std::uint64_t, Impl *> bus;
    TransportStatus state;
    unsigned capacity = max_players;
    std::set<std::uint64_t> allowed;
    struct Queued { TransportMessage message; TrafficLane lane{}; };
    std::vector<Queued> inbox;
    std::uint64_t host{}, unreliable{};
    void link(std::uint64_t id) {
        if (std::none_of(state.peers.begin(), state.peers.end(), [&](const auto &p) { return p.id == id; }))
            state.peers.push_back({id, true});
    }
};
SteamTransport::SteamTransport() : impl_(std::make_unique<Impl>()) {
    impl_->state.local_id = ++Impl::next_id;
    Impl::bus[impl_->state.local_id] = impl_.get();
}
SteamTransport::~SteamTransport() {
    stop();
    Impl::bus.erase(impl_->state.local_id);
}
bool SteamTransport::open() { return impl_->state.ready = true; }
bool SteamTransport::host(unsigned capacity) {
    stop();
    open();
    if (capacity < 2 || capacity > max_players) return false;
    impl_->capacity = capacity;
    impl_->state.hosting = true;
    return true;
}
bool SteamTransport::join(std::uint64_t id, std::uint32_t, std::uint16_t) {
    if (SimulatedNetwork::slow_join) Sleep(2);
    stop();
    open();
    impl_->host = id;
    impl_->allowed.insert(id);
    return connect_peer(id);
}
bool SteamTransport::connect_peer(std::uint64_t id) {
    auto &p = *impl_;
    const auto other = Impl::bus.find(id);
    if (!p.allowed.contains(id) || other == Impl::bus.end() ||
        SimulatedNetwork::blocked.contains(SimulatedNetwork::pair(id, p.state.local_id)))
        return false;
    auto &q = *other->second;
    if (q.state.hosting && q.state.peers.size() >= q.capacity - 1 &&
        std::none_of(q.state.peers.begin(), q.state.peers.end(), [&](const auto &peer) { return peer.id == p.state.local_id; }))
        return false;
    if (!q.state.hosting && !q.allowed.contains(p.state.local_id))
        return false;
    p.link(id);
    q.link(p.state.local_id);
    return true;
}
void SteamTransport::allow_peers(std::span<const Member> members) {
    impl_->allowed.clear();
    impl_->allowed.insert(impl_->host);
    for (const auto &m : members)
        if (m.id != impl_->state.local_id)
            impl_->allowed.insert(m.id);
    auto peers = impl_->state.peers;
    for (const auto &p : peers)
        if (!impl_->allowed.contains(p.id))
            disconnect(p.id, "Removed");
}
void SteamTransport::disconnect(std::uint64_t id, const char *reason) {
    impl_->state.detail = reason;
    if (auto it = Impl::bus.find(id); it != Impl::bus.end())
        it->second->state.detail = reason;
    std::erase_if(impl_->state.peers, [&](const auto &p) { return p.id == id; });
    if (auto it = Impl::bus.find(id); it != Impl::bus.end())
        std::erase_if(it->second->state.peers, [&](const auto &p) { return p.id == impl_->state.local_id; });
}
std::int64_t SteamTransport::pending(std::uint64_t) const { return 0; }
void SteamTransport::stop() {
    auto peers = impl_->state.peers;
    for (const auto &p : peers)
        disconnect(p.id, "");
    impl_->allowed.clear();
    impl_->host = 0;
    impl_->state.hosting = false;
    impl_->inbox.clear();
}
void SteamTransport::poll() {
    impl_->state.telemetry = true;
    impl_->state.queue_us = SimulatedNetwork::queues[impl_->state.local_id];
}
bool SteamTransport::send(std::uint64_t id, std::span<const std::uint8_t> bytes, bool reliable, bool, TrafficLane lane) {
    auto &p = *impl_;
    if (std::none_of(p.state.peers.begin(), p.state.peers.end(), [&](const auto &v) { return v.id == id; }))
        return false;
    ++p.state.sent;
    p.state.sent_bytes += bytes.size();
    const auto decoded = decode_wire(bytes);
    if (SimulatedNetwork::audit_lanes) {
        auto kind = decoded ? std::optional(decoded->kind) : std::nullopt;
        if (bytes.size() > 4 && std::equal(bytes.begin(), bytes.begin() + 4, "RMB1")) {
            if (const auto baseline = decode_wire(bytes.subspan(4))) kind = baseline->kind;
        } else if (bytes.size() >= 30 && bytes[0] == 'R' && bytes[1] == 'M' && (bytes[2] == 'D' || bytes[2] == 'S'))
            kind = static_cast<PacketKind>(bytes[20] | (unsigned{bytes[21]} << 8));
        if (!kind || lane != traffic_lane(*kind)) throw std::runtime_error("Stream/reference sent on the wrong Steam lane");
        ++SimulatedNetwork::lane_sends[static_cast<std::size_t>(lane)];
    }
    if (SimulatedNetwork::lose_reports && decoded && decoded->kind == PacketKind::routes)
        return true;
    if (!reliable && SimulatedNetwork::lose_unreliable && ++p.unreliable % 5 == 0)
        return true;
    Impl::bus.at(id)->inbox.push_back({{p.state.local_id, {bytes.begin(), bytes.end()}, SimulatedNetwork::clock}, lane});
    return true;
}
void SteamTransport::send_batch(std::span<TransportSend> messages) {
    for (auto &message : messages)
        message.sent = send(message.id, message.bytes, message.reliable, message.fresh, message.lane);
}
std::vector<TransportMessage> SteamTransport::receive() {
    auto queued = std::exchange(impl_->inbox, {});
    if (SimulatedNetwork::cosmetics_first)
        std::stable_sort(queued.begin(), queued.end(), [](const auto &a, const auto &b) {
            return a.lane == TrafficLane::cosmetics && b.lane != TrafficLane::cosmetics;
        });
    std::vector<TransportMessage> messages;
    for (auto &item : queued) {
        if (SimulatedNetwork::hold_control_to == impl_->state.local_id && item.lane == TrafficLane::control)
            impl_->inbox.push_back(std::move(item));
        else messages.push_back(std::move(item.message));
    }
    return messages;
}
const TransportStatus &SteamTransport::status() const { return impl_->state; }
std::string SteamTransport::name(std::uint64_t id) { return "Player " + std::to_string(id); }
bool SteamTransport::socket_test() { return true; }
std::vector<std::string> SteamTransport::take_direct_notes() { return {}; }
bool SteamTransport::host_local_loopback(std::uint64_t, std::uint16_t, unsigned,
                                         std::array<std::uint8_t, 16> &out_token, std::uint16_t &out_port) {
    out_token.fill(0);
    out_port = 0;
    return false;
}
bool SteamTransport::join_local_loopback(std::uint64_t, std::uint64_t, std::uint16_t,
                                         const std::array<std::uint8_t, 16> &) {
    return false;
}
bool SteamTransport::is_local_loopback() const noexcept { return false; }

// No native/game/UI calls in this harness.
NativeFrame tick_frame;
unsigned capture_delay_ms{};
bool captured_full_pose{};
float shown_root{};
std::uint64_t shown_at{};
NativeFrame capture_local(std::uintptr_t, std::uintptr_t) {
    if (capture_delay_ms) Sleep(capture_delay_ms);
    return tick_frame;
}
NativeFrame capture_local(std::uintptr_t base, std::uintptr_t client, bool full_pose) {
    captured_full_pose = full_pose;
    return capture_local(base, client);
}
// Keep the two native lifetimes independent: the game can destroy either one.
struct SimulatedActors {
    bool skater{}, board{};
    std::uintptr_t local{};
    unsigned spawns{}, hides{};
    std::string_view reason;
    std::uint64_t removed_player{};
    bool refused{}; // the game does not make or keep it
    unsigned refusals{};
    unsigned boards{}; // made on their own, for a skater that was there already
    bool board_refused{}, board_failed{}; // the game fails to make one; that it did, until the session has asked
    unsigned board_tries{};
    SkaterModels models{45, 14, false, {}};
    unsigned looks{}, said{}; // looks at its models, and those that asked for names to say them
    bool unreadable{};        // its models cannot be read
    WornOutfit outfit;
    unsigned skater_recipes{}, board_recipes{};  // put on, or tried
    bool outfit_refused{}, board_outfit_refused{}; // the game rejects the one or the other
    unsigned put_on{}, refreshes{};                // recipes the game took, and its effects asked for again
};
PeerStorage<SimulatedActors> actors;
DWORD simulated_work_ms{}; // how long showing a player takes
std::optional<SkaterModels> remote_models(std::uintptr_t, bool names, std::string *why) noexcept {
    auto &actor = actors.current();
    if (!actor.skater) return {};
    if (actor.unreadable) {
        if (why) *why = "Unreadable by the test.";
        return {};
    }
    ++(names ? actor.said : actor.looks);
    return actor.models;
}
bool remote_skater_matches(const NativeFrame &local) noexcept {
    const auto &actor = actors.current();
    return actor.skater && actor.local == local.entity;
}
bool remote_skater_lost(const NativeFrame &local) noexcept {
    const auto &actor = actors.current();
    return !actor.skater && actor.local == local.entity;
}
bool show_remote(std::uintptr_t, std::uintptr_t, const NativeFrame &local, const Pose &pose, std::string &detail, ActorMode mode) {
    auto &actor = actors.current();
    if (simulated_work_ms) Sleep(simulated_work_ms);
    if (actor.refused) {
        ++actor.refusals;
        detail = "Refused by the test.";
        return false;
    }
    if (mode == ActorMode::hide_existing) {
        if (!actor.skater) return false;
        if (pose.root.position[1] > -1000.f || pose.board.empty() || pose.board.front().position[1] > -1000.f)
            throw std::runtime_error("A hidden skater or board was left in sight");
        ++actor.hides;
    } else if (!actor.skater) {
        if (mode != ActorMode::show) return false;
        actor.skater = true;
        actor.board = !pose.board.empty();
        actor.local = local.entity;
        actor.outfit = {};
        ++actor.spawns;
    } else if (!actor.board && !actor.board_failed && !pose.board.empty() && mode == ActorMode::show) {
        ++actor.board_tries;
        if (actor.board_refused) {
            actor.board_failed = true;
        } else {
            actor.board = true;
            actor.outfit.forget_board();
            ++actor.boards;
        }
    } else if (pose.board.empty()) {
        actor.board = false; // the player has none now
    }
    shown_root = pose.root.position[0];
    shown_at = now_us();
    return true;
}
void remove_remote(std::uintptr_t, const char *reason) noexcept {
    auto &actor = actors.current();
    actor.skater = actor.board = actor.board_failed = false;
    actor.outfit = {};
    actor.reason = reason;
    actor.removed_player = peer_player_id;
}
// What has to be put on, and when, is decided as in the game; only the putting on is simulated.
std::uint64_t outfit_clock_ms{}, simulated_stand_ins{};
Dressing update_remote_cosmetics(std::uintptr_t, const NativeFrame &local, const Appearance &appearance, std::uint64_t,
                                 std::string &detail, bool their_turn) {
    static std::uint64_t next_restyle{};
    auto &actor = actors.current();
    if (!actor.skater) return {};
    return actor.outfit.dress(appearance, {plugin_feed::hidden_items_revision(), simulated_stand_ins},
                              actor.board && local.board_entity, outfit_clock_ms ? outfit_clock_ms : now_us() / 1000, their_turn,
                              next_restyle, [&](const CosmeticRecipe &, bool board) {
                                  ++(board ? actor.board_recipes : actor.skater_recipes);
                                  if (board ? actor.board_outfit_refused : actor.outfit_refused) {
                                      detail = "Rejected by the test.";
                                      return false;
                                  }
                                  ++actor.put_on;
                                  return true;
                              });
}
std::uint64_t remote_pose_updates() noexcept { return 0; }
std::uint64_t remote_board_pose_updates() noexcept { return 0; }
NativeAnimationStats remote_animation_stats() noexcept { return {}; }
std::uintptr_t remote_skater_entity() noexcept { return actors.current().skater ? 1u : 0u; }
std::uintptr_t remote_board_entity() noexcept { return actors.current().board ? 2u : 0u; }
std::uint64_t remote_board_tries() noexcept { return actors.current().board_tries; }
std::optional<std::string> take_remote_board_failure() {
    auto &actor = actors.current();
    if (actor.board || !std::exchange(actor.board_failed, false)) return {};
    return "Refused by the test.";
}
std::uint64_t remote_skater_generation() noexcept { return 0; }
void note_remote_distance(float) noexcept {}
void update_native_party(std::uintptr_t, const PartyRoster &, unsigned, bool) noexcept {}
void set_native_party_server(std::uint64_t, std::string_view) noexcept {}
void set_native_party_changes(bool) noexcept {}
bool post_native_party_invite(std::uint64_t) noexcept { return false; }
void set_native_nametags_enabled(bool) noexcept {}
void set_native_compass_enabled(bool) noexcept {}
void prepare_native_indicators(std::uintptr_t) noexcept {}
void prepare_player_ui(std::uintptr_t) noexcept {}
void prepare_remote_audio(std::uintptr_t) noexcept {}
void prepare_effects(std::uintptr_t) noexcept {}
std::vector<Impact> drain_impacts() { return {}; }
void play_impact(const Impact &) noexcept {}
void note_remote_outfit(std::uint64_t) noexcept { ++actors.current().refreshes; }
void tick_remote_effects(std::uint64_t) noexcept {}
void reset_effects() noexcept {}
bool install_entity_hooks(std::uintptr_t, std::string &) noexcept { return true; }
void publish_custom_nametags(std::uintptr_t, std::vector<NametagPlayer>, std::optional<std::array<float, 3>>, bool, bool, float, float, bool) noexcept {}
void set_custom_nametags_enabled(bool) noexcept {}
GameUiState sample_game_ui_state(std::uintptr_t) noexcept { return {}; }
void note_local_skater(const Transform &) noexcept {}
void initialize_native_throwdowns(std::uintptr_t) noexcept {}
// The relay itself needs the game; routing is checked through each node's inbox.
std::vector<std::vector<std::uint8_t>> tick_throwdown_relay(std::uintptr_t, const ThrowdownRelayInput &) { return {}; }
std::vector<std::string> take_throwdown_relay_notices() { return {}; }
void receive_throwdown_relay(std::uint64_t, std::span<const std::uint8_t>) {}
bool throwdown_relay_hides(std::uint64_t) noexcept { return false; }
std::optional<std::array<float, 3>> throwdown_relay_celebration_offset(std::uint64_t, const std::array<float, 3> &) noexcept { return std::nullopt; }
bool throwdown_relay_waits_offboard() noexcept { return false; }
std::shared_ptr<const SteamSocialSnapshot> steam_social_snapshot() {
    static const auto snapshot = std::make_shared<SteamSocialSnapshot>();
    return snapshot;
}
std::optional<Appearance> capture_cosmetics(std::uintptr_t, const NativeFrame &, std::string &) { return {}; }
void prepare_audio_capture(std::uintptr_t, const NativeFrame &) noexcept {}
std::vector<AudioSample> drain_audio_capture(std::uint64_t) { return {}; }
void update_remote_audio(std::uintptr_t, const NativeFrame &, const Pose &, const AudioState &) noexcept {}
void stop_remote_audio() noexcept {}
void reset_audio() noexcept {}
std::string native_audio_status() { return {}; }
std::uint64_t captured_audio_frames() noexcept { return 0; }
std::uint64_t played_audio_frames() noexcept { return 0; }
void set_surface_sound(std::uint32_t, std::uint32_t) noexcept {}
bool surface_sound_used() noexcept { return false; }
void update_player_ui(std::uintptr_t, const Pose *, std::string) noexcept {}
void update_party_position(const Pose *) noexcept {}
std::string player_ui_status() { return {}; }
std::uint64_t player_map_updates() noexcept { return 0; }
std::unique_ptr<LobbyApi> make_steam_lobby_api() { return {}; }

namespace {
void check(bool value, const char *why) {
    if (!value)
        throw std::runtime_error(why);
}
// Exercise the public UI command queue and Steam lobby completion through tick(),
// rather than starting a simulated Session after admission has already begun.
struct JoinLobby final : LobbyApi {
    std::uint64_t host_id{};
    bool completed{};
    std::map<std::string, std::string> metadata;
    void open() override { Sleep(2); }
    std::uint64_t create(unsigned) override { return 0; }
    std::uint64_t search() override { return 1; }
    std::uint64_t join(std::uint64_t) override { return 2; }
    std::optional<LobbyResult> poll(std::uint64_t, LobbyCall kind) override {
        if (kind == LobbyCall::list) return LobbyResult{true, 0, 1, 1};
        if (kind == LobbyCall::join && completed) return LobbyResult{true, 9001, 0, 1};
        return {};
    }
    void leave(std::uint64_t) override {}
    std::uint64_t at(int) override { return 9001; }
    std::uint64_t owner(std::uint64_t) override { return host_id; }
    std::string data(std::uint64_t, const char *key) override { return metadata[key]; }
    bool data(std::uint64_t, const char *, const std::string &) override { return true; }
    bool joinable(std::uint64_t, bool) override { return true; }
    bool visibility(std::uint64_t, bool) override { return true; }
    std::string name() override { return "Host"; }
};
void join_tick_checks() {
    auto &guest = session();
    SimulatedNetwork::slow_join = true;
    tick_frame.ready = true;
    tick_frame.pose.skater.resize(1);
    const std::string map = "Levels/Root/Root|Levels/Beach/Beach";
    auto host_storage = std::make_unique<Session>();
    auto &host = *host_storage;
    host.mode = Mode::host;
    host.secret = 73;
    host.epoch = 100;
    host.map = map_hash(map);
    host.map_name = map;
    host.started_map = true;
    host.transport.host(8);
    host.host_id = host.transport.status().local_id;
    const auto code = format_invite({host.host_id, host.secret});
    for (unsigned route = 0; route < 3; ++route) for (bool protected_lobby : {false, true}) {
        const bool browser = route != 0, friend_join = route == 2;
        if (friend_join && protected_lobby) continue; // Password rejection is covered by the lobby adapter tests.
        stop(guest, "Next join test");
        check(!simulated_object_guest, "Leaving retained the guest object layout");
        check(!guest.joined_public_lobby, "Stopping must clear the public friend-join target");
        const auto password = protected_lobby ? "test password" : "";
        host.password = password_key(password, host.secret);
        networking(host, tick_frame, now_us());
        JoinLobby *api{};
        if (browser) {
            auto backend = std::make_unique<JoinLobby>();
            api = backend.get();
            api->host_id = host.host_id;
            api->metadata = {{"rs_kind", "reskate-co-skate"},
                {"rs_protocol", std::to_string(protocol_version)},
                {"rs_build", std::string(supported_build::game_sha256)},
                {"rs_name", "Host"}, {"rs_map", map}, {"rs_code", code},
                {"rs_players", "1"}, {"rs_capacity", "8"}, {"rs_open", "1"},
                {"rs_password", protected_lobby ? "1" : "0"}};
            guest.lobbies = SteamLobbies(std::move(backend));
            if (!friend_join) {
                guest.lobbies.refresh(1000000);
                guest.lobbies.tick(1100000);
            }
        }
        check(queue_command(friend_join ? "join-friend-lobby" : browser ? "join-lobby" : "join", browser ? "9001" : code, password),
              "UI join request was not queued");
        tick(0, 0, true, map, nullptr);
        if (browser) {
            check(guest.lobbies.status().joining, "Fresh browser request timed out in its starting tick");
            api->completed = true;
            Sleep(110); // The real lobby adapter polls at 100 ms intervals.
            tick(0, 0, true, map, nullptr);
        }
        check(guest.mode == Mode::join && guest.awaiting_map,
              "Fresh join timed out in its starting tick");
        check(simulated_object_guest, "Joining did not isolate the guest's personal object layout");
        for (unsigned frame = 0; frame < 50 && !guest.peers[0].handshaken; ++frame) {
            networking(host, tick_frame, now_us());
            tick(0, 0, true, map, nullptr);
            Sleep(1);
        }
        check(guest.mode == Mode::join && player_count(guest) == 2 && !guest.awaiting_map,
              "Queued join did not complete map/password/admission handshake");
        check(guest.joined_public_lobby == (browser ? 9001ULL : 0ULL), "Only verified lobby joins retain a public presence target");
        // Party requests (menus and the game's own party buttons) go through the same queue.
        check(queue_command("party", "status", {}), "A party request was not queued");
        tick(0, 0, true, map, nullptr);
        check(guest.requests.empty(), "A queued party request was not run");
        // So do the host's switches in both menus: each has to be let into the queue. The
        // physics tuning one was left out, and its switch did nothing in either menu.
        for (const char *setting : {"object-placement", "noclip-allow", "nobail-allow", "boosts-allow", "tuning-enforce",
                                    "world-layer-sync", "clear-objects"}) {
            const bool queued = queue_command(setting, "toggle", {});
            if (!queued) std::cerr << "Refused: " << setting << "\n";
            check(queued, "A menu's host setting was refused before it reached the session");
            tick(0, 0, true, map, nullptr);
            check(guest.requests.empty(), "A queued host setting was not run");
        }
        if (friend_join) {
            check(queue_command("join-friend-lobby", "9002", {}), "Steam friend join request should enter the normal queue");
            tick(0, 0, true, map, nullptr);
            check(guest.mode == Mode::join && guest.host_id == host.host_id && guest.joined_public_lobby == 9001,
                  "A Steam join click must not replace an active session");
            // Picking the server they are on in the browser changes nothing either; picking
            // another one leaves this session for it.
            check(queue_command("join-lobby", "9001", {}), "A browser pick should enter the normal queue");
            tick(0, 0, true, map, nullptr);
            check(guest.mode == Mode::join && guest.host_id == host.host_id && guest.joined_public_lobby == 9001,
                  "Picking the current server replaced the session");
            check(queue_command("join-lobby", "9002", {}), "A browser hop should enter the normal queue");
            tick(0, 0, true, map, nullptr);
            check(guest.joined_public_lobby != 9001 && guest.status != "Leave your current session before joining another lobby.",
                  "A guest could not hop to another server from the browser");
        }
    }
    stop(guest, "Timeout checks");
    networking(host, tick_frame, now_us());
    check(queue_command("join", code, {}), "Timeout join was not queued");
    tick(0, 0, true, map, nullptr);
    check(guest.mode == Mode::join, "Fresh timeout-check join failed");
    guest.join_started = now_us() - map_fetch_policy::map_load_us - 1;
    tick(0, 0, true, map, nullptr);
    check(guest.mode == Mode::off && guest.status.find("timed out") != std::string::npos,
          "The real join timeout was disabled");
    check(queue_command("join", code, {}), "Stale join was not queued");
    guest.requests.back()->queued = now_us() - 10000001;
    tick(0, 0, true, map, nullptr);
    check(guest.mode == Mode::off, "Expired UI command was executed");
    stop(guest, "Join tick checks complete");
    guest.lobbies = SteamLobbies(nullptr);
    tick_frame = {};
    SimulatedNetwork::slow_join = false;
    std::cout << "Join tick checks: queued code/browser joins, password admission, pending Steam calls, "
                 "real timeout and stale commands passed.\n";
}
// While the game holds a black screen for the models (skater_hold.h), whoever has a skater keeps it, and nobody new gets one
// until it is over.
void skater_hold_checks() {
    auto &s = session();
    tick_frame = {};
    tick_frame.ready = true;
    tick_frame.pose.skater.resize(395);
    tick_frame.pose.board.resize(17);
    command("echo", {}, {});
    tick(0, 0, true, "Levels/Root/Root|Levels/Beach/Beach", nullptr);
    check(s.mode == Mode::echo, "Local Echo did not start for the skater checks");
    const auto start = now_us();
    auto &peer = s.peers[0];
    peer.poses.clear();
    auto at = packet(s, PacketKind::pose, start);
    at.pose = tick_frame.pose;
    auto outfit = packet(s, PacketKind::cosmetics, start);
    outfit.appearance = {{skater_recipe_key, 2, {}, {{1, "Outfit", {}}}},
                         {board_recipe_key, 1, {}, {{2, "Deck", {}}}}};
    check(peer.poses.push(at, start) && peer.appearance.push(outfit), "The waiting player's pose or outfit was rejected");
    const auto frame = [&](std::uint64_t ms) { render(s, 0, tick_frame, start + ms * 1000); };
    new_skaters_wait = true;
    frame(10);
    frame(500);
    check(!peer.visible, "A new player's skater was made behind a black screen");
    new_skaters_wait = false;
    frame(510);
    check(peer.visible, "A player who waited for the black screen was not shown after it");
    new_skaters_wait = true;
    frame(520);
    check(peer.visible, "A player who was shown went with a black screen");
    new_skaters_wait = false;

    // Native callbacks can temporarily select a different peer.
    {
        const PeerScope outer(0, peer.member.id);
        {
            const PeerScope inner(1);
            check(!peer_player_id && peer_slot == 1, "A callback attributed work to the wrong player");
        }
        check(peer_player_id == peer.member.id && !peer_slot, "Nested callback did not restore the peer");
    }
    // A plugin hides a player without removing the actor.
    auto &actor = actors.slots[0];
    actor.reason = {};
    peer.far_interval = 50000;
    peer.next_far_sample = start + 550000;
    plugin_feed::hide("test", peer.member.id, true);
    frame(530);
    check(peer.visible && peer.render_hidden && actor.reason.empty(), "Hiding removed a remote skater");
    plugin_feed::release_hidden("test");
    frame(540);
    check(peer.visible && !peer.render_hidden && actor.reason.empty(), "Hidden skater did not return");

    const auto distance = s.player_distance;
    s.player_distance = 75.f;
    const auto move = [&](std::uint64_t ms, float metres) {
        tick_frame.pose.root.position[0] = metres;
        s.next_shown_rank = 0;
        frame(ms);
    };
    const auto fresh_pose = [&](std::uint64_t ms) {
        peer.poses.clear();
        ++at.sequence;
        at.time_us = start + ms * 1000;
        check(peer.poses.push(at, at.time_us), "Fresh pose rejected");
    };
    const auto spawns = actor.spawns;
    actor.hides = collisions_cleared = 0;
    move(550, 85.f);
    check(peer.visible && !peer.distance_remove_at, "Lost the distance margin for a visible skater");
    move(560, 100.f);
    check(!peer.visible && !peer.ui_visible && actor.skater && actor.board && actor.hides == 1 && collisions_cleared == 1,
          "Crossing the limit did not hide and keep the skater");
    new_skaters_wait = true;
    move(580, 0.f);
    check(peer.visible && !peer.distance_remove_at && actor.spawns == spawns && actor.reason.empty(),
          "A quick return rebuilt a skater or left it waiting");
    new_skaters_wait = false;
    move(600, 100.f);
    frame(5599);
    check(!peer.visible && actor.skater && actor.hides == 2 && actor.reason.empty(), "Lost the second grace period");
    frame(5600);
    check(!actor.skater && !actor.board && !peer.distance_remove_at && actor.removed_player == peer.member.id &&
          actor.reason == "too far", "Distance expiry left an actor behind or lost its reason");
    fresh_pose(5700);
    move(5700, 0.f);
    check(peer.visible && actor.spawns == spawns + 1, "A return after expiry had a second delay");

    // A stale visible flag must not bypass the spawn budget, even between far samples.
    peer.far_interval = 50000;
    peer.next_far_sample = start + 5750000;
    new_skaters_wait = true;
    actor.skater = false;
    frame(5710);
    check(!peer.visible && !actor.board && !actor.skater, "A lost skater left a board or respawned behind the screen");
    new_skaters_wait = false;
    frame(5720);
    check(peer.visible && actor.board && actor.spawns == spawns + 2, "A lost actor did not come back");
    move(5800, 100.f);
    actor.skater = false;
    frame(5900);
    check(!peer.visible && !actor.board && !peer.distance_remove_at, "A hidden skater left its board or timer");
    // The second in a row, so the next one waits. (skater_turn_checks sits those waits out.)
    check(peer.losses == 2 && peer.next_spawn == start + 8900000, "A skater lost out of range was not counted");
    peer.losses = 0;
    peer.next_spawn = 0;
    move(6000, 0.f);
    actor.reason = {};
    frame(13700);
    check(peer.visible && actor.reason.empty(), "A held pose caused an early removal");
    frame(13701);
    check(!peer.visible && actor.reason == "no pose data" && peer.next_spawn == start + 16701000,
          "Missing data lost its removal reason or retry delay");
    fresh_pose(16800);
    move(16800, 0.f);
    move(16900, 100.f);
    peer.appearance.clear();
    frame(17000);
    check(!actor.skater && !peer.distance_remove_at && actor.reason == "no outfit data",
          "An out-of-range actor outlived its outfit");
    check(peer.appearance.push(outfit), "Could not restore the outfit");
    fresh_pose(20100);
    move(20100, 0.f);
    auto &other = s.peers[1];
    other.member.id = peer.member.id + 1;
    note_slot(s, 1);
    check(other.poses.push(at, at.time_us) && other.appearance.push(outfit), "Second player rejected");
    frame(20110);
    auto &second = actors.slots[1];
    check(peer.visible && other.visible && second.board, "Missing second skater");
    ++tick_frame.entity; // the local skater changed without a map change
    frame(20120);
    check(peer.visible && !other.visible && !second.skater && !second.board, "More than one replacement in a frame");
    frame(20130);
    check(other.visible && second.board, "The next frame did not admit the second replacement");
    move(20200, 100.f);
    check(other.distance_remove_at && second.board, "No hidden second actor");
    reset_peer(s, 1);
    check(!second.skater && !second.board && !other.distance_remove_at, "A departing player left hidden actors");
    check(peer.distance_remove_at && actor.skater, "No actor to remove on a map change");
    clear_world(s, start + 20300000);
    check(!peer.distance_remove_at && !actor.skater && !actor.board && actor.reason == "peer reset",
          "The map change kept an out-of-range actor");
    tick_frame.pose.root.position[0] = 0.f;
    s.player_distance = distance;
    check(!peer_player_id, "Player ID leaked out of the render pass");
    stop(s, "Skater checks complete");
    tick_frame = {};
    std::cout << "Skater loading, distance, replacement and teardown checks passed.\n";
}
// A skater the game would not make comes back, a few tries further and further apart; and a shown
// one with nothing to draw is said.
void skater_retry_checks() {
    auto &s = session();
    tick_frame = {};
    tick_frame.ready = true;
    tick_frame.pose.skater.resize(395);
    tick_frame.pose.board.resize(17);
    command("echo", {}, {});
    tick(0, 0, true, "Levels/Root/Root|Levels/Beach/Beach", nullptr);
    check(s.mode == Mode::echo, "Local Echo did not start for the retry checks");
    const auto start = now_us();
    auto &peer = s.peers[0];
    auto &actor = actors.slots[0];
    actor = {};
    auto at = packet(s, PacketKind::pose, start);
    at.pose = tick_frame.pose;
    auto outfit = packet(s, PacketKind::cosmetics, start);
    outfit.appearance = {{skater_recipe_key, 2, {}, {{1, "Outfit", {}}}},
                         {board_recipe_key, 1, {}, {{2, "Deck", {}}}}};
    check(peer.appearance.push(outfit), "The refused player's outfit was rejected");
    const auto frame = [&](std::uint64_t ms) {
        peer.poses.clear();
        ++at.sequence;
        at.time_us = start + ms * 1000;
        check(peer.poses.push(at, at.time_us), "The refused player's pose was rejected");
        render(s, 0, tick_frame, at.time_us);
    };
    actor.refused = true;
    frame(10);
    check(!peer.visible && !peer.render_failed && actor.refusals == 1, "One failure gave a player up");
    frame(3009);
    check(actor.refusals == 1, "A refused skater was tried again too soon");
    actor.refused = false;
    frame(3010);
    check(peer.visible && actor.spawns == 1, "A refused skater did not come back");
    // It fails while shown, and the tries get further apart until there are no more.
    actor.refused = true;
    frame(4000);
    check(!peer.visible && !actor.skater && actor.reason == "render failed" && peer.render_failures == 2,
          "A shown skater that failed was left behind, or a short return started the count again");
    std::uint64_t ms = 4000, wait = 6000;
    for (unsigned failures = 3; failures <= 5; ++failures, wait *= 2) {
        const auto before = actor.refusals;
        frame(ms + wait - 1);
        check(actor.refusals == before, "A try came before its wait was over");
        ms += wait;
        frame(ms);
        check(actor.refusals == before + 1 && peer.render_failures == failures, "A try did not come after its wait");
    }
    check(peer.render_failed, "A skater the game never makes is tried for ever");
    actor.refused = false;
    frame(ms + 600000);
    check(!peer.visible && actor.spawns == 1, "A player given up was tried again");
    command("retry", {}, {});
    ms += 600100;
    frame(ms);
    check(peer.visible && actor.spawns == 2 && !peer.render_failures, "Retry did not bring a given up player back");
    // Shown for long enough, the next failure is a first one again.
    peer.render_failures = 3;
    frame(ms + 29999);
    check(peer.render_failures == 3, "The failures were forgotten too soon");
    frame(ms + 30000);
    check(!peer.render_failures && peer.visible, "The failures were never forgotten");
    // Nothing to draw: said once, after five seconds of looks, and once more when it has come.
    ms += 40000;
    frame(ms);
    actor.models.loaded = 0;
    actor.looks = actor.said = 0;
    for (unsigned i = 1; i <= 10; ++i) frame(ms + i * 500);
    check(actor.looks == 10 && !actor.said, "Missing models were said too soon, or looked for every frame");
    frame(ms + 5500);
    check(actor.said == 1, "Missing models were not said");
    frame(ms + 5501);
    check(actor.looks == 11, "The models were looked at again within half a second");
    for (unsigned i = 12; i <= 30; ++i) frame(ms + i * 500);
    check(actor.said == 1 && peer.visible && actor.spawns == 2, "Missing models were said twice, or cost the player their skater");
    actor.models.loaded = 14;
    frame(ms + 15500);
    check(actor.said == 2, "Models that came late were not said");
    // Time out of range or hidden is not time in view: 4 s without models, 1.5 s away, and the five
    // seconds start again.
    for (const bool hide : {false, true}) {
        ms += 20000;
        actor.models.loaded = 14;
        frame(ms);
        actor.models.loaded = 0;
        actor.said = 0;
        for (unsigned t = 100; t < 4000; t += 100) frame(ms + t);
        const auto away = [&](bool gone) {
            if (hide) {
                if (gone) plugin_feed::hide("test", peer.member.id, true);
                else plugin_feed::release_hidden("test");
            } else {
                tick_frame.pose.root.position[0] = gone ? 1e6f : 0.f;
                s.next_shown_rank = 0;
            }
        };
        away(true);
        for (unsigned t = 4000; t < 5500; t += 100) frame(ms + t);
        check(hide ? peer.render_hidden : !peer.visible, "The player without models did not go away");
        away(false);
        for (unsigned t = 5500; t <= 10000; t += 100) frame(ms + t);
        check(peer.visible && !peer.render_hidden && !actor.said, "Time away was counted as waiting for models");
        for (unsigned t = 10100; t <= 11000; t += 100) frame(ms + t);
        check(actor.said == 1, "Models still missing after a return were not said");
        // Said already: away and back again, it is only said that they came.
        away(true);
        frame(ms + 11100);
        away(false);
        for (unsigned t = 11200; t <= 18000; t += 100) frame(ms + t);
        check(actor.said == 1, "Missing models were said again after a return");
        actor.models.loaded = 14;
        for (unsigned t = 18100; t <= 19000; t += 100) frame(ms + t);
        check(actor.said == 2, "Models that came after a return were not said");
    }
    // Time hidden is not time shown: the failures from before it still count.
    const auto hide = [&](bool hidden) {
        if (hidden) plugin_feed::hide("test", peer.member.id, true);
        else plugin_feed::release_hidden("test");
    };
    ms += 20000;
    peer.render_failures = 3;
    hide(true);
    for (unsigned t = 0; t <= 30500; t += 100) frame(ms + t);
    check(peer.render_hidden && peer.render_failures == 3, "Time hidden was counted as time shown");
    actor.refused = true;
    ms += 30600;
    frame(ms);
    check(peer.render_failures == 4 && peer.next_spawn == start + (ms + 24000) * 1000,
          "A failure after a time hidden was a first one again");
    actor.refused = false;
    hide(false);
    ms += 24000;
    frame(ms);
    check(peer.visible && !peer.render_hidden && peer.render_failures == 4, "A skater did not come back after its fourth wait");
    // Nor is time shown before and after it added up: the 30 seconds start again.
    frame(ms + 15000);
    hide(true);
    frame(ms + 15100);
    hide(false);
    frame(ms + 15200);
    frame(ms + 45199);
    check(peer.render_failures == 4, "Time shown before being hidden was counted after it");
    frame(ms + 45200);
    check(!peer.render_failures && peer.visible, "The failures were never forgotten after a time hidden");
    // Models that cannot be read are said as that: once, after five seconds of tries, until they are read
    // or the player goes.
    ms += 50000;
    frame(ms);
    const auto unread = [&, line = logging::latest_sequence()] {
        const auto lines = logging::snapshot_after(line);
        return std::ranges::count_if(lines, [](const ConsoleLogLine &said) {
            return said.text.find("cannot be read") != std::string::npos && said.text.find("Unreadable by the test.") != std::string::npos;
        });
    };
    const auto look = [&](unsigned from, unsigned to) {
        for (auto t = from; t <= to; t += 100) frame(ms + t);
    };
    actor.unreadable = true;
    look(100, 5000);
    check(!unread(), "Models that could not be read were said too soon");
    look(5100, 20000);
    check(unread() == 1 && peer.visible, "Models that could not be read were not said once");
    actor.unreadable = false;
    look(20100, 21000);
    actor.unreadable = true;
    look(21100, 29000);
    check(unread() == 2, "Models that could not be read again were not said again");
    hide(true);
    frame(ms + 29100);
    hide(false);
    look(29200, 33000);
    check(unread() == 2, "Time away was counted as failing to read the models");
    look(33100, 36000);
    check(unread() == 3, "Models that could not be read after a return were not said");
    stop(s, "Retry checks complete");
    actor = {};
    tick_frame = {};
    std::cout << "Skater retry and missing model checks passed.\n";
}
// Two players: whose turn it is to have something made, one that the game keeps taking away, boards
// made on their own, and coming back just before a kept skater goes.
void skater_turn_checks() {
    auto &s = session();
    tick_frame = {};
    tick_frame.ready = true;
    tick_frame.pose.skater.resize(395);
    tick_frame.pose.board.resize(17);
    command("echo", {}, {});
    tick(0, 0, true, "Levels/Root/Root|Levels/Beach/Beach", nullptr);
    check(s.mode == Mode::echo, "Local Echo did not start for the turn checks");
    constexpr std::uint64_t second = 1'000'000;
    const auto start = now_us();
    auto &one = s.peers[0], &two = s.peers[1];
    auto &first = actors.slots[0], &other = actors.slots[1];
    first = other = {};
    two.member.id = one.member.id + 1;
    note_slot(s, 1);
    auto at = packet(s, PacketKind::pose, start);
    at.pose = tick_frame.pose;
    auto outfit = packet(s, PacketKind::cosmetics, start);
    outfit.appearance = {{skater_recipe_key, 2, {}, {{1, "Outfit", {}}}},
                         {board_recipe_key, 1, {}, {{2, "Deck", {}}}}};
    check(one.appearance.push(outfit) && two.appearance.push(outfit), "An outfit was rejected");
    // (A board that fails was a creation too.)
    const auto made = [&] { return first.spawns + first.board_tries + other.spawns + other.board_tries; };
    // A frame with fresh poses of both players: at most one creation begun, whatever happens.
    const auto frame = [&](std::uint64_t t) {
        ++at.sequence;
        at.time_us = start + t;
        for (auto *p : {&one, &two}) {
            p->poses.clear();
            check(p->poses.push(at, at.time_us), "A pose was rejected");
        }
        const auto before = made();
        render(s, 0, tick_frame, at.time_us);
        check(made() - before <= 1, "More than one creation in a frame");
    };
    constexpr std::uint64_t step = second / 60;

    // The game takes the first skater away after every frame. The second is made in the next one.
    std::uint64_t t = 0;
    std::vector<std::uint64_t> replaced;
    for (unsigned i = 0; t < 40 * second; ++i, t += step) {
        const auto before = first.spawns;
        frame(t);
        if (first.spawns != before) replaced.push_back(t);
        if (i == 1) check(two.visible, "A skater the game keeps taking away kept the next player waiting");
        first.skater = false;
    }
    check(two.visible && other.spawns == 1, "The second player's skater did not stay");
    check(replaced.size() == 5 && replaced[1] - replaced[0] <= 2 * step, "The first loss did not recover at once");
    for (std::uint64_t i = 2, wait = 3 * second; i < replaced.size(); ++i, wait *= 2)
        check(replaced[i] - replaced[i - 1] >= wait && replaced[i] - replaced[i - 1] <= wait + 3 * step,
              "Repeated losses were not made up for further and further apart");
    const auto distance = s.player_distance;
    s.player_distance = 75.f;
    auto &metres = tick_frame.pose.root.position[0];
    const auto settle = [&] {
        metres = 0.f;
        for (const auto until = t + second; t < until; t += step) frame(t);
        check(one.visible && two.visible, "The players did not come back");
    };
    const auto leave = [&] {
        metres = 200.f;
        while (!one.distance_remove_at || !two.distance_remove_at) frame(t += step);
    };
    // Left alone it comes back after its wait and stays. After that long its losses are forgotten, for
    // the skater made after a time out of range as well.
    for (const auto until = t + 60 * second; t < until; t += step) frame(t);
    check(one.visible && first.spawns == 6, "A skater left alone did not come back and stay");
    leave();
    while (one.distance_remove_at || two.distance_remove_at) frame(t += step);
    check(!first.skater && !other.skater, "A skater out of range for five seconds was kept");
    settle();
    check(first.spawns == 7 && other.spawns == 2, "The players were not made once each after their time out of range");
    first.skater = false;
    frame(t += step);
    check(one.visible && first.spawns == 8, "A loss after a time out of range brought back an old wait");
    // And a loss of the very skater that was up that long is a first one again.
    for (const auto until = t + 40 * second; t < until; t += step) frame(t);
    first.skater = false;
    frame(t += step);
    check(one.visible && first.spawns == 9, "A loss after a long while had to wait");
    // Another local skater ends the wait: it says nothing of how the next one will do.
    first.skater = false;
    frame(t += step);
    frame(t += step);
    check(!one.visible && one.next_spawn > start + t, "A second loss in a row had no wait");
    ++tick_frame.entity;
    frame(t += step);
    frame(t += step);
    check(one.visible && two.visible && first.spawns == 10 && other.spawns == 3, "A new local skater waited for the old one's losses");

    // Out of range and back at 10 m/s, inside again 4.8 s after going, with the distance looked at
    // every half second as in the game. Whatever the frame rate, nothing is taken down.
    for (const unsigned rate : {45u, 60u, 75u, 165u}) {
        settle();
        const auto spawns = made();
        leave();
        const auto gone = one.distance_remove_at - 5 * second - start, back = gone + second * 24 / 5;
        while (t < gone + second * 21 / 4) {
            t += second / rate;
            metres = 75.f - (static_cast<float>(t) - static_cast<float>(back)) / 1e5f;
            frame(t);
            check(first.skater && other.skater, "A player back in range lost their skater");
        }
        check(one.visible && two.visible && made() == spawns, "A return just before the limit was not shown");
    }
    // The same for one a plugin starts to draw nearby.
    settle();
    leave();
    const auto deadline = one.distance_remove_at;
    s.next_shown_rank = deadline + second;
    plugin_feed::place("test", one.member.id, plugin_feed::Placement{});
    const auto kept = made();
    frame(t = deadline - start);
    check(one.visible && first.skater && !two.visible && !other.skater && made() == kept, "A player placed by a plugin lost their skater");
    plugin_feed::release_placements("test");
    s.next_shown_rank = 0;

    // Two come back without their boards: the skaters at once, the boards one a frame, and none
    // behind the black screen.
    settle();
    leave();
    first.board = other.board = false;
    const auto boards = first.boards + other.boards, skaters = first.spawns + other.spawns;
    new_skaters_wait = true;
    metres = 0.f;
    s.next_shown_rank = 0;
    frame(t += step);
    frame(t += step);
    check(one.visible && two.visible && first.spawns + other.spawns == skaters, "A kept skater waited for its board");
    check(first.boards + other.boards == boards, "A board was made behind a black screen");
    new_skaters_wait = false;
    frame(t += step);
    check(first.boards + other.boards == boards + 1, "Not one board in the frame after the black screen");
    frame(t += step);
    check(first.board && other.board && first.boards + other.boards == boards + 2, "The second board was not made in the next frame");

    // Boards the game fails to make take their turns too, and neither costs a player their skater. They are
    // tried again further and further apart, five times in all.
    const auto run = [&](std::uint64_t time) {
        for (const auto until = t + time; t < until;) frame(t += step);
    };
    first.board = other.board = false;
    one.board_losses = two.board_losses = 0; // (Taken again so soon they would wait.)
    first.board_refused = other.board_refused = true;
    const auto tries = first.board_tries, others = other.board_tries;
    const auto said_of_first = [&, since = logging::latest_sequence()](std::string_view what) {
        const auto of_first = std::format("the skateboard of player={}, slot=0 could not be shown", one.member.id);
        return std::ranges::count_if(logging::snapshot_after(since), [&](const ConsoleLogLine &said) {
            return said.text.find(of_first) != std::string::npos && said.text.find(what) != std::string::npos;
        });
    };
    frame(t += step);
    check(first.board_tries + other.board_tries == tries + others + 1, "A board that failed did not take the frame's turn");
    check(one.visible && two.visible, "A board that failed cost a player their skater");
    frame(t += step);
    check(first.board_tries == tries + 1 && other.board_tries == others + 1, "The second board was not tried in the next frame");
    check(said_of_first("next try in 3 s: Refused by the test.") == 1, "A board that failed was not logged with its reason");
    auto last = t;
    for (const std::uint64_t wait : {3U, 6U, 12U, 24U}) {
        const auto before = first.board_tries;
        while (first.board_tries == before && t < last + 30 * second) frame(t += step);
        check(t - last + step >= wait * second && t - last <= wait * second + 3 * step,
              "A board that failed was not tried again further and further apart");
        last = t;
    }
    run(30 * second);
    first.board_refused = other.board_refused = false;
    run(30 * second);
    check(first.board_tries == tries + 5 && other.board_tries == others + 5 && !first.board && !other.board,
          "A board that failed five times was tried again");
    check(said_of_first("") == 5 && said_of_first("and is not tried again") == 1, "The tries of a board were not logged once each");
    check(one.visible && two.visible && first.spawns + other.spawns == skaters, "Boards that failed had a skater made again");
    // Given up for that skater only: the next one has its board.
    leave();
    while (one.distance_remove_at || two.distance_remove_at) frame(t += step);
    settle();
    check(first.board && other.board && !one.board_failures, "A new skater went without a board for the last one's failures");
    // One failure is made up for, and forgotten once the board has been up, in sight, for long.
    first.board = false;
    first.board_refused = true;
    frame(t += step);
    first.board_refused = false;
    run(2 * second);
    check(!first.board && one.board_failures == 1, "A board that failed was tried again at once");
    run(2 * second);
    check(first.board && one.board_failures == 1, "A board that failed once did not come back");
    plugin_feed::hide("test", one.member.id, true);
    run(40 * second);
    check(first.board && one.board_failures == 1, "Time hidden was counted as time a board was shown");
    plugin_feed::release_hidden("test");
    run(25 * second);
    check(one.board_failures == 1, "A board's failure was forgotten too soon");
    run(10 * second);
    check(first.board && !one.board_failures, "A board's failure was never forgotten");

    // The game takes the first skater away while its player is out of range, every time: as with one in
    // sight, the first comes back at once and the next ones further and further apart.
    settle();
    constexpr std::uint64_t tenth = second / 10;
    const auto come_back = [&] {
        metres = 0.f;
        s.next_shown_rank = 0;
        frame(t += tenth);
    };
    one.losses = 0;
    for (const std::uint64_t wait : {0U, 3U, 6U, 12U, 24U, 24U}) {
        leave();
        const auto before = first.spawns;
        first.skater = false;
        frame(t += tenth);
        const auto lost = t;
        check(!first.board && !one.distance_remove_at, "A skater lost out of range left its board or its timer");
        while (first.spawns == before) come_back();
        check(one.visible && t - lost >= wait * second && t - lost <= wait * second + 3 * tenth,
              "Skaters lost out of range did not come back further and further apart");
    }
    // One that goes because its time out of range is over was not lost, nor one of another local skater.
    const auto losses = one.losses;
    leave();
    while (one.distance_remove_at || two.distance_remove_at) frame(t += tenth);
    check(!first.skater && first.reason == "too far" && one.losses == losses && one.next_spawn <= start + t,
          "The end of the time out of range was counted as a loss");
    come_back();
    come_back();
    check(one.visible && two.visible, "Players had to wait after an ordinary time out of range");
    leave();
    ++tick_frame.entity;
    frame(t += tenth);
    check(!first.skater && first.reason == "local skater changed" && !one.losses && one.next_spawn <= start + t,
          "Another local skater was counted as a loss out of range");

    // The game takes the first skater's board alone, after every frame. The skater stays, and the boards
    // come further and further apart.
    settle();
    const auto same = first.spawns;
    replaced.clear();
    for (const auto until = t + 40 * second; t < until; t += step) {
        const auto before = first.boards;
        first.board = false;
        frame(t);
        if (first.boards != before) replaced.push_back(t);
    }
    check(one.visible && first.spawns == same, "A board the game keeps taking away cost the player their skater");
    check(replaced.size() == 4, "A board the game keeps taking away was made again and again");
    for (std::uint64_t i = 1, wait = 3 * second; i < replaced.size(); ++i, wait *= 2)
        check(replaced[i] - replaced[i - 1] >= wait && replaced[i] - replaced[i - 1] <= wait + 3 * step,
              "Boards taken away again and again did not come back further and further apart");
    // The other player's is a first loss, and so is one of a board that was there for long.
    other.board = false;
    frame(t += step);
    check(!first.board && other.board, "A lost board had to wait for another player's");
    for (const auto until = t + 60 * second; t < until; t += step) frame(t);
    check(first.board && first.spawns == same, "A board left alone did not come back and stay");
    first.board = false;
    frame(t += step);
    check(first.board, "A board lost after a long while had to wait");
    // One that goes because the player has none was not lost.
    const auto taken = one.board_losses;
    for (unsigned i = 0; i < 4; ++i) {
        at.pose.board.clear();
        frame(t += step);
        check(one.visible && two.visible && !first.board && !other.board, "A player without a board kept it");
        at.pose.board = tick_frame.pose.board;
        frame(t += step);
        frame(t += step);
        check(first.board && other.board && one.board_losses == taken, "A board put away was counted as lost");
    }

    // The colours an item had are kept with the kept skater, and go with it.
    settle();
    hoodie_colours_forgotten = board_colours_forgotten = 0;
    leave();
    frame(t += second);
    metres = 0.f;
    s.next_shown_rank = 0;
    frame(t += step);
    check(one.visible && !hoodie_colours_forgotten && !board_colours_forgotten, "A quick return lost the items' own colours");
    leave();
    frame(t += 5 * second);
    frame(t += step); // (They go one a frame.)
    check(!first.skater && hoodie_colours_forgotten && board_colours_forgotten, "A removed skater kept its items' colours");

    // Why a skater could not be hidden is logged before the status says that they are too far away.
    settle();
    const auto line = logging::latest_sequence();
    other.refused = true;
    metres = 200.f;
    s.next_shown_rank = 0;
    frame(t += step);
    check(!other.skater && other.reason == "could not hide skater", "A skater that could not be hidden was left");
    const auto lines = logging::snapshot_after(line);
    const auto who = std::format("player={}, slot=1 ", two.member.id);
    check(std::ranges::any_of(lines, [&](const ConsoleLogLine &said) {
              return said.text.find(who) != std::string::npos && said.text.find("Refused by the test.") != std::string::npos;
          }), "The reason a skater could not be hidden was not logged");
    metres = 0.f;
    s.player_distance = distance;
    stop(s, "Turn checks complete");
    first = other = {};
    tick_frame = {};
    std::cout << "Skater turns, repeated losses of skaters and boards, late returns and colours passed.\n";
}
// Twenty-five players dressed for every reason there is: new actors, a new board, an outfit changed or
// rejected, the local board back, plugins changing what is worn; and their skaters taken down when they
// go out of range or fall silent, all at once. One player has native work in a frame,
// whatever comes together, and nobody's is forgotten. Their effects are asked for again when something
// went on, and only then.
void outfit_turn_checks() {
    auto &s = session();
    tick_frame = {};
    tick_frame.ready = true;
    tick_frame.pose.skater.resize(395);
    tick_frame.pose.board.resize(17);
    command("echo", {}, {});
    tick(0, 0, true, "Levels/Root/Root|Levels/Beach/Beach", nullptr);
    check(s.mode == Mode::echo, "Local Echo did not start for the outfit checks");
    tick_frame.board_entity = 1;
    constexpr std::size_t count = 25;
    constexpr std::uint64_t second = 1'000'000, step = second / 60;
    const auto start = now_us();
    for (std::size_t i = 0; i < count; ++i) {
        actors.slots[i] = {};
        s.peers[i].member.id = s.peers[0].member.id + i;
    }
    note_slot(s, count - 1);
    auto at = packet(s, PacketKind::pose, start);
    at.pose = tick_frame.pose;
    auto outfit = packet(s, PacketKind::cosmetics, start);
    // A player's new outfit comes in.
    const auto wear = [&](std::size_t i, const char *top, const char *deck) {
        ++outfit.sequence;
        outfit.appearance = {{skater_recipe_key, 2, {}, {{1, top, {}}}}, {board_recipe_key, 1, {}, {{2, deck, {}}}}};
        check(s.peers[i].appearance.push(outfit), "An outfit was rejected");
        ++s.peers[i].cosmetic_revision;
    };
    // Looked at in the next frame, rather than when their half second is over.
    const auto due = [&](std::size_t i) { s.peers[i].last_cosmetic_apply = 0; };
    const auto all_due = [&] {
        for (std::size_t i = 0; i < count; ++i) due(i);
    };
    const auto work = [&](std::size_t i) {
        const auto &actor = actors.slots[i];
        return actor.spawns + actor.board_tries + actor.skater_recipes + actor.board_recipes;
    };
    // The next frame, with fresh poses of everyone unless they are silent. Returns how many players had
    // native work in it.
    std::uint64_t t = 0;
    bool silent{};
    const auto frame = [&] {
        t += step;
        ++at.sequence;
        at.time_us = start + t;
        outfit_clock_ms = at.time_us / 1000;
        std::array<unsigned, count> before{}, put_on{}, refreshes{};
        std::array<bool, count> had{};
        for (std::size_t i = 0; i < count; ++i) {
            before[i] = work(i);
            had[i] = actors.slots[i].skater;
            put_on[i] = actors.slots[i].put_on;
            refreshes[i] = actors.slots[i].refreshes;
            if (silent) continue;
            s.peers[i].poses.clear();
            check(s.peers[i].poses.push(at, at.time_us), "A pose was rejected");
        }
        render(s, 0, tick_frame, at.time_us);
        unsigned busy{};
        for (std::size_t i = 0; i < count; ++i) {
            const auto &actor = actors.slots[i];
            busy += work(i) != before[i] || (had[i] && !actor.skater) ? 1U : 0U;
            check(actor.refreshes - refreshes[i] == (actor.put_on != put_on[i] ? 1U : 0U),
                  "The effects were not asked for again as an outfit went on, or without one");
        }
        check(busy <= 1, "More than one player had heavy native work in a frame");
        return busy;
    };
    const auto run = [&](std::uint64_t time) {
        for (const auto until = t + time; t < until;) frame();
    };
    const auto recount = [&] {
        for (std::size_t i = 0; i < count; ++i)
            actors.slots[i].skater_recipes = actors.slots[i].board_recipes = actors.slots[i].refreshes = 0;
    };
    // Whether everyone had this many recipes of each put on, or tried, since the last recount.
    const auto each_had = [&](unsigned skater, unsigned board) {
        return std::all_of(actors.slots.begin(), actors.slots.begin() + count, [&](const SimulatedActors &actor) {
            return actor.skater_recipes == skater && actor.board_recipes == board;
        });
    };

    // New players come dressed, one a frame.
    for (std::size_t i = 0; i < count; ++i) wear(i, "Outfit", "Deck");
    for (std::size_t i = 0; i < count; ++i) check(frame() == 1, "A frame made nobody while players waited");
    check(each_had(1, 1), "A new skater or its board was not dressed as it was made");
    run(second);
    check(each_had(1, 1), "An outfit that was on was put on again");

    // The local board goes, which they need to have theirs dressed, and comes back. What was on stays on: only
    // the decks that came in meanwhile are put on then.
    recount();
    constexpr std::size_t waiting = 5;
    tick_frame.board_entity = 0;
    for (std::size_t i = 0; i < waiting; ++i) wear(i, "Outfit", "Late deck");
    all_due();
    run(second);
    check(each_had(0, 0), "Boards were dressed without the local one");
    all_due();
    tick_frame.board_entity = 1;
    for (std::size_t i = 0; i < waiting; ++i) check(frame() == 1, "A frame dressed nobody while boards waited");
    for (std::size_t i = 0; i < count; ++i)
        check(actors.slots[i].board_recipes == (i < waiting ? 1U : 0U) && !actors.slots[i].skater_recipes,
              "The local board's return dressed another board than those with a new deck");
    run(second);
    recount();
    check(!frame() && each_had(0, 0), "A board was dressed again after the local one came back");
    for (std::size_t i = 0; i < waiting; ++i) wear(i, "Outfit", "Deck");
    run(second);

    // One player's board is made again as another's outfit comes in, whoever is asked first. The board is
    // dressed as it is made, however lately that player was looked at.
    auto &first = actors.slots[0], &other = actors.slots[1];
    // (A first loss each time: skater_turn_checks sits the waits of repeated ones out.)
    const auto take_board = [&] {
        first.board = false;
        s.peers[0].board_losses = 0;
    };
    for (const std::size_t turn : {std::size_t{0}, std::size_t{1}}) {
        recount();
        s.next_turn = turn;
        take_board();
        s.peers[0].last_cosmetic_apply = start + t;
        wear(1, turn ? "Second outfit" : "Third outfit", "Deck");
        due(1);
        check(frame() == 1 && first.board_recipes + other.skater_recipes == 1, "Neither the new board nor the outfit was put on");
        check(frame() == 1 && first.board && first.board_recipes == 1 && other.skater_recipes == 1,
              "The new board or the outfit was forgotten");
        check(first.refreshes == 1 && other.refreshes == 1, "A new board in the same outfit did not get its effects");
        check(!frame(), "Something was put on again");
    }

    // Outfits the game rejects take their turns too: again at the next look, then every five seconds.
    recount();
    for (std::size_t i = 0; i < count; ++i) {
        actors.slots[i].outfit_refused = true;
        wear(i, "Rejected outfit", "Deck");
    }
    all_due();
    run(4 * second);
    check(each_had(2, 0), "Rejected outfits were not tried twice and then left for five seconds");
    check(!first.refreshes, "The effects were asked for again for an outfit that was rejected");
    for (std::size_t i = 0; i < count; ++i) actors.slots[i].outfit_refused = false;
    run(3 * second);
    check(each_had(3, 0), "Rejected outfits were not tried again after five seconds");
    check(first.refreshes == 1, "An outfit that went on at a later try did not get its effects");
    // A board's outfit as well, with nothing wrong with the skater's.
    recount();
    first.board_outfit_refused = true;
    wear(0, "Fourth outfit", "Rejected deck");
    due(0);
    run(4 * second);
    check(first.skater_recipes == 1 && first.board_recipes == 2, "A rejected board was not tried twice and then left for five seconds");
    check(first.refreshes == 1, "The skater's half of an outfit did not get its effects when the board's was rejected");
    first.board_outfit_refused = false;
    run(3 * second);
    check(first.skater_recipes == 1 && first.board_recipes == 3, "A rejected board was not tried again after five seconds");
    check(first.refreshes == 2, "The board's half of an outfit did not get its effects when it went on");

    // What was rejected on one board says nothing of the next: that one is dressed as it is made.
    recount();
    first.board_outfit_refused = true;
    wear(0, "Fourth outfit", "Second rejected deck");
    due(0);
    run(second);
    check(!first.skater_recipes && first.board_recipes == 2, "The rejected board was not left alone after two tries");
    first.board_outfit_refused = false;
    take_board();
    check(frame() == 1 && first.board && first.board_recipes == 3 && first.refreshes == 1,
          "A new board waited for what was rejected on the last one");
    // A rejected skater's outfit does not keep a board from its own, one that was there or a new one.
    recount();
    first.outfit_refused = true;
    wear(0, "Second rejected outfit", "Fourth deck");
    due(0);
    check(frame() == 1 && first.skater_recipes == 1 && first.board_recipes == 1 && first.refreshes == 1,
          "A rejected skater's outfit kept the board from its own");
    run(second);
    take_board();
    check(frame() == 1 && first.skater_recipes == 2 && first.board_recipes == 2 && first.refreshes == 2,
          "A new board waited for what was rejected on the skater");
    first.outfit_refused = false;
    run(6 * second);
    check(first.skater_recipes == 3 && first.board_recipes == 2 && first.refreshes == 3,
          "The skater's rejected outfit was forgotten, or its board dressed again");
    // Nor does a rejected board's keep the skater from what a plugin hides.
    recount();
    first.board_outfit_refused = true;
    wear(0, "Second rejected outfit", "Third rejected deck");
    due(0);
    run(second);
    check(!first.skater_recipes && first.board_recipes == 2, "The board's outfit was not rejected twice");
    plugin_feed::hide_items("test", plugin_feed::HiddenItems{{"shoes"}, {}});
    due(0);
    s.next_turn = 0;
    check(frame() == 1 && first.skater_recipes == 1 && first.board_recipes == 2 && first.refreshes == 1,
          "What a plugin hides on a skater waited for a rejected board");
    first.board_outfit_refused = false;
    run(6 * second);
    check(first.skater_recipes == 1 && first.board_recipes == 3 && first.refreshes == 2, "The rejected board was forgotten");

    // Plugins change what stands in for missing items, then what is hidden: everyone is dressed again, ten
    // a second at most, and somebody's new outfit does not wait for that.
    for (const bool hidden : {false, true}) {
        recount();
        all_due();
        if (hidden) plugin_feed::hide_items("test", plugin_feed::HiddenItems{{"hat"}, {}});
        else ++simulated_stand_ins;
        check(frame() == 1 && !frame() && !frame(), "A plugin's change was not spread out");
        std::size_t late = 0;
        while (actors.slots[late].skater_recipes) ++late;
        wear(late, hidden ? "Fifth outfit" : "Sixth outfit", "Deck");
        due(late);
        check(frame() == 1 && actors.slots[late].skater_recipes == 1, "A new outfit waited for a plugin's change");
        run(4 * second);
        check(each_had(1, 1), "A plugin's change did not dress everyone once");
    }
    plugin_feed::release_hidden_items("test");

    // Everyone is out of range at once. Five seconds later their skaters go, one a frame, and whoever is
    // back before their turn keeps theirs.
    run(4 * second);
    const auto distance = s.player_distance;
    s.player_distance = 75.f;
    const auto there = [&] {
        return static_cast<std::size_t>(
            std::count_if(actors.slots.begin(), actors.slots.begin() + count, [](const SimulatedActors &actor) { return actor.skater; }));
    };
    const auto spawns = [&] {
        unsigned all{};
        for (std::size_t i = 0; i < count; ++i) all += actors.slots[i].spawns;
        return all;
    };
    const auto move = [&](float metres) {
        tick_frame.pose.root.position[0] = metres;
        s.next_shown_rank = 0;
    };
    const auto left_at = t;
    move(200.f);
    while (there() == count && t < left_at + 6 * second) frame();
    check(there() == count - 1 && t >= left_at + 5 * second, "The first skater out of range did not go after five seconds");
    for (std::size_t left = count - 1; left > 5; --left)
        check(frame() == 1 && there() == left - 1, "Skaters out of range did not go one a frame");
    const auto made = spawns();
    move(0.f);
    check(frame() == 1 && there() == 6, "A skater was taken down though its player was back");
    run(second);
    check(there() == count && spawns() == made + count - 5, "The players who came back were not made once each");
    // The server falls silent for them all. Eight seconds later they go one a frame too, and come back.
    const auto silent_at = t;
    silent = true;
    while (there() == count && t < silent_at + 9 * second) frame();
    check(there() == count - 1 && t >= silent_at + 8 * second, "The first silent player's skater did not go after eight seconds");
    for (std::size_t left = count - 1; left; --left)
        check(frame() == 1 && there() == left - 1, "Silent players' skaters did not go one a frame");
    check(first.reason == "no pose data" && other.reason == "no pose data", "Silent players' skaters went for another reason");
    silent = false;
    run(5 * second);
    check(there() == count, "Players who were silent did not come back");
    s.player_distance = distance;
    stop(s, "Outfit checks complete");
    for (std::size_t i = 0; i < count; ++i) actors.slots[i] = {};
    outfit_clock_ms = 0;
    tick_frame = {};
    std::cout << "Outfits, boards, rejections, plugins' changes and leaving of 25 players took turns.\n";
}
// Slow frames are logged once a second at most, with what was left out.
void slow_frame_checks() {
    constexpr std::uint64_t second = 1'000'000, start = 5 * second;
    SlowFrames slow;
    check(!slow.frame(slow_render_us, start), "An ordinary frame was logged as a slow one");
    auto line = slow.frame(60'000, start);
    check(line && line->slow && !line->skipped, "The first slow frame was not logged at once");
    check(!slow.frame(70'000, start + 1) && !slow.frame(900'000, start + 2) && !slow.frame(1'000, start + second - 1),
          "There was more than a line a second for slow frames");
    line = slow.frame(1'000, start + second);
    check(line && !line->slow && line->skipped == 2 && line->slowest == 900'000, "Slow frames left out were not said");
    check(!slow.frame(80'000, start + second + 1) && !slow.frame(1'000, start + 2 * second - 1), "Two lines came within a second");
    line = slow.frame(90'000, start + 2 * second);
    check(line && line->slow && line->skipped == 1 && line->slowest == 80'000, "A slow frame did not say what was left out before it");
    check(!slow.frame(1'000, start + 9 * second), "Slow frames were said twice");

    // The same in a session. (Other frames can be slow on a busy computer, so only what holds anyway is asked.)
    auto &s = session();
    tick_frame = {};
    tick_frame.ready = true;
    tick_frame.pose.skater.resize(395);
    tick_frame.pose.board.resize(17);
    command("echo", {}, {});
    tick(0, 0, true, "Levels/Root/Root|Levels/Beach/Beach", nullptr);
    check(s.mode == Mode::echo, "Local Echo did not start for the slow frame checks");
    s.slow_frames = {};
    actors.slots[0] = {};
    const auto now = now_us();
    auto at = packet(s, PacketKind::pose, now);
    at.pose = tick_frame.pose;
    auto outfit = packet(s, PacketKind::cosmetics, now);
    outfit.appearance = {{skater_recipe_key, 2, {}, {{1, "Outfit", {}}}}, {board_recipe_key, 1, {}, {{2, "Deck", {}}}}};
    s.peers[0].poses.clear();
    check(s.peers[0].poses.push(at, now) && s.peers[0].appearance.push(outfit), "The slow player's pose or outfit was rejected");
    const auto lines = [since = logging::latest_sequence()](std::string_view what) {
        return std::ranges::count_if(logging::snapshot_after(since),
                                     [&](const ConsoleLogLine &said) { return said.text.find(what) != std::string::npos; });
    };
    simulated_work_ms = 90;
    for (unsigned i = 0; i < 4; ++i) render(s, 0, tick_frame, now + i * 100'000);
    simulated_work_ms = 0;
    check(lines("Multiplayer render: total=") == 1, "Four slow frames within a second did not have one line");
    render(s, 0, tick_frame, now + 3 * second / 2);
    check(lines("left out since the last of these lines: 3,") == 1, "The slow frames without a line were not counted in the next");
    stop(s, "Slow frame checks complete");
    actors.slots[0] = {};
    tick_frame = {};
    std::cout << "Slow frame log checks passed.\n";
}
void client_tick_checks() {
    auto &s = session();
    const std::string map = "Levels/Root/Root|Levels/Beach/Beach";
    tick_frame = {};
    tick_frame.ready = true;
    tick_frame.pose.skater.resize(395);
    tick_frame.pose.board.resize(17);
    command("echo", {}, {});
    tick(0, 0, true, map, nullptr);
    auto &peer = s.peers[0];
    peer.poses.clear();
    const auto base = now_us();
    auto pose = packet(s, PacketKind::pose, base - 200000);
    pose.pose = tick_frame.pose;
    check(peer.poses.push(pose, base - 200000), "Client timing reference rejected");
    ++pose.sequence; pose.time_us = base; pose.pose.root.position[0] = 2;
    check(peer.poses.push(pose, base), "Client timing latest pose rejected");
    auto outfit = packet(s, PacketKind::cosmetics, base);
    outfit.appearance = {{skater_recipe_key, 2, {}, {{1, "Outfit", {}}}},
                         {board_recipe_key, 1, {}, {{2, "Deck", {}}}}};
    check(peer.appearance.push(outfit), "Client timing appearance rejected");
    s.next_send = base + 1000000;
    capture_delay_ms = 40;
    shown_at = 0;
    tick(0, 0, true, map, nullptr);
    capture_delay_ms = 0;
    check(!captured_full_pose, "Client captured a complete skeleton before the send deadline");
    const auto expected = 1.f + static_cast<float>(shown_at - base) / 100000.f;
    check(shown_at >= base && shown_root > 1.35f && std::abs(shown_root - std::min(expected, 2.f)) < .05f,
          "Client capture work left playback on the old frame timestamp");
    const auto timing = s.client_timing.snapshot(now_us());
    check(timing.peak_ms[ClientTiming::capture] >= 35 && timing.work_max_ms >= 35,
          "Actual client capture stall was absent from diagnostics");
    stop(s, "Client timing checks complete");
    tick_frame = {};
    std::cout << "Client tick: injected capture stall measured; playback uses fresh wall time while Local Echo remains buffered.\n";
}
struct Simulation {
    std::vector<std::unique_ptr<Session>> nodes;
    std::uint64_t now = 10000000;
    NativeFrame local;
    std::vector<float> positions;
    unsigned capacity, tps;
    std::size_t held = static_cast<std::size_t>(-1); // a node that is not run: held up, reading nothing
    bool stamp{};                                     // messages carry when they arrived
    explicit Simulation(unsigned limit = max_players, unsigned rate = 20) : capacity(limit), tps(rate) {
        local.ready = true;
        local.pose.skater.resize(395);
        local.pose.board.resize(17);
    }
    Session &add(bool correct_password = true) {
        auto s = std::make_unique<Session>();
        s->capacity = capacity;
        s->secret = 73;
        s->epoch = nodes.size() + 100;
        s->map = 42;
        s->started_map = true;
        s->password = password_key(correct_password ? "test room" : "wrong password", s->secret);
        if (nodes.empty()) {
            s->tps = tps;
            s->mode = Mode::host;
            s->transport.host(capacity);
            s->host_id = s->transport.status().local_id;
        } else {
            s->mode = Mode::join;
            s->host_id = nodes.front()->host_id;
            s->transport.join(s->host_id);
        }
        auto cosmetics = packet(*s, PacketKind::cosmetics, now);
        cosmetics.appearance = {
            {skater_recipe_key, 2, {}, {{1, "Outfit" + std::to_string(nodes.size()), {}}}},
            {board_recipe_key, 1, {}, {{2, "Deck", {}}}}};
        s->cosmetic_packet = encode_wire(cosmetics);
        nodes.push_back(std::move(s));
        return *nodes.back();
    }
    void run(unsigned frames) {
        for (unsigned i = 0; i < frames; ++i) {
            now += network_tick_us;
            SimulatedNetwork::clock = stamp ? now : 0;
            for (std::size_t n = 0; n < nodes.size(); ++n) {
                auto &s = *nodes[n];
                if (s.mode == Mode::off || n == held)
                    continue;
                local.pose.root.position[0] = static_cast<float>(now - 10000000) / 1000000;
                local.pose.root.position[2] = n < positions.size() ? positions[n] : static_cast<float>(n);
                refresh_host_choices(s, now);
                simulated_park_receiver = s.transport.status().local_id;
                networking(s, local, now);
                if (s.mode != Mode::off) {
                    sync_objects(s, local, now);
                    send_local(s, local, now);
                    auto sound = packet(s, PacketKind::audio, now);
                    sound.audio = {AudioSample{}};
                    sound.audio[0].state.values[1] = static_cast<float>(n) + .5f;
                    broadcast(s, sound, true, true, now);
                }
            }
        }
    }
    void fresh(unsigned count) {
        for (unsigned i = 0; i < count; ++i)
            for (unsigned j = 0; j < count; ++j)
                if (i != j) {
                    auto *p = find_peer(*nodes[i], nodes[j]->transport.status().local_id);
                    if (!p || !p->handshaken) {
                        std::cerr << "Missing source " << j << " at node " << i << " count=" << count
                                  << " time=" << now << " status=" << nodes[i]->status << "\n";
                        for (std::size_t k = 0; k < nodes.size(); ++k)
                            std::cerr << k << ": " << nodes[k]->status << "\n";
                        throw std::runtime_error("Admitted player missing from roster");
                    }
                    check(p->appearance.value().has_value(),
                          "Player cosmetic recipe missing after route transition");
                    const auto sound = p->audio.sample(now);
                    check(sound && sound->values[1] == static_cast<float>(j) + .5f,
                          "Player sound missing or attributed to wrong source");
                    const auto pose = p->poses.sample(now);
                    const auto lag = pose ? local.pose.root.position[0] - pose->root.position[0] : 999.f;
                    const auto bound = .25f + 3.f * static_cast<float>(p->received_pose_interval) / 1000000.f;
                    if (lag >= bound) std::cerr << "Lag: receiver=" << i << " sender=" << j << " seconds=" << lag
                        << " cadence=" << p->received_pose_interval << " arrival_age=" << (now - p->pose_arrival) << "\n";
                    check(pose && lag < bound, "Remote pose fell behind sender time");
                }
    }
};
// Linked throwdowns travel through the host like chat: each message reaches every
// other player exactly once, never its sender, and never another world.
void throwdown_routing_checks() {
    Simulation sim;
    for (unsigned i = 0; i < 3; ++i) sim.add();
    sim.run(60); sim.fresh(3);
    auto &host = *sim.nodes[0], &first = *sim.nodes[1], &second = *sim.nodes[2];
    const auto received = [](const Session &s, std::uint64_t from, const std::vector<std::uint8_t> &message) {
        return std::count_if(s.throwdown_inbox.begin(), s.throwdown_inbox.end(),
                             [&](const auto &entry) { return entry.first == from && entry.second == message; });
    };
    const auto clear = [&] { for (auto &node : sim.nodes) node->throwdown_inbox.clear(); };
    clear();
    const std::vector<std::uint8_t> from_guest{3, 1, 2, 3}, from_host{5, 9, 9};
    send_throwdown(first, from_guest);
    sim.run(10);
    const auto guest_id = first.transport.status().local_id;
    check(received(host, guest_id, from_guest) == 1 && received(second, guest_id, from_guest) == 1 &&
              first.throwdown_inbox.empty(),
          "A guest's throwdown message did not reach every other player exactly once");
    clear();
    send_throwdown(host, from_host);
    sim.run(10);
    const auto host_id = host.transport.status().local_id;
    check(received(first, host_id, from_host) == 1 && received(second, host_id, from_host) == 1 && host.throwdown_inbox.empty(),
          "The host's throwdown message did not reach every guest exactly once");
    clear();
    auto stale = packet(first, PacketKind::throwdown, sim.now);
    stale.throwdown = from_guest;
    stale.world = first.world + 1;
    check(first.transport.send(first.host_id, encode_wire(stale), true), "Could not queue a wrong-world throwdown fixture");
    sim.run(10);
    check(host.throwdown_inbox.empty() && second.throwdown_inbox.empty(), "A throwdown message from another world was relayed");
}
// A lobby's parties are the ones its players form, kept by the host the way a dedicated
// server keeps them: nobody is in a party for being in the lobby.
void party_checks() {
    Simulation sim;
    for (unsigned i = 0; i < 4; ++i) sim.add();
    sim.run(60); sim.fresh(4);
    auto &host = *sim.nodes[0], &first = *sim.nodes[1], &second = *sim.nodes[2], &third = *sim.nodes[3];
    const auto id = [](const Session &s) { return s.transport.status().local_id; };
    for (const auto &node : sim.nodes)
        check(!node->local_party && node->party_invites.empty(), "A lobby put a player in a party nobody formed");

    check(send_party_request(first, PartyAction::invite, id(second)).empty(), "A guest's party invite was not sent");
    sim.run(20);
    check(second.party_invites.size() == 1 && second.party_invites.front().from == id(first),
          "The host did not pass a guest's invite on to the invited guest");
    check(!first.local_party && !second.local_party, "An unanswered invite made a party");
    check(send_party_request(second, PartyAction::accept, id(first)).empty(), "Accepting an invite was not sent");
    sim.run(40);
    check(first.local_party && first.local_party == second.local_party && first.local_party_leader && !second.local_party_leader,
          "An accepted invite did not put both guests in one party led by the inviter");
    check(party_member(first, id(second)) && party_member(second, id(first)), "Party members do not see each other as members");
    check(!host.local_party && !third.local_party && !party_member(third, id(first)) && party_of(third, id(first)) == first.local_party,
          "Players outside a party were put in it, or cannot see who is in it");

    // The host's own requests are answered on the spot, and make a second party.
    check(send_party_request(host, PartyAction::invite, id(third)).empty(), "The host's own party invite was refused");
    sim.run(20);
    check(third.party_invites.size() == 1 && third.party_invites.front().from == id(host), "The host's invite did not reach the guest");
    check(send_party_request(third, PartyAction::accept, id(host)).empty(), "Accepting the host's invite was not sent");
    sim.run(40);
    check(host.local_party && host.local_party == third.local_party && host.local_party_leader && host.local_party != first.local_party,
          "The host and its guest are not in a party of their own");
    check(party_of(first, id(third)) == host.local_party && !party_member(first, id(third)), "A guest does not see the other party");

    // Party chat reaches the party and nobody else.
    const auto heard = [](const Session &s, std::string_view words) {
        return std::any_of(s.chat.begin(), s.chat.end(), [&](const auto &line) { return line.text.find(words) != std::string::npos; });
    };
    check(send_party_chat(first, "meet at the bowl").empty(), "A guest's party chat was refused");
    sim.run(20);
    check(heard(first, "meet at the bowl") && heard(second, "meet at the bowl"), "Party chat did not reach the party");
    check(!heard(host, "meet at the bowl") && !heard(third, "meet at the bowl"), "Party chat reached players outside the party");
    check(send_party_chat(host, "host party only").empty(), "The host's party chat was refused");
    sim.run(20);
    check(heard(third, "host party only") && !heard(first, "host party only") && !heard(second, "host party only"),
          "The host's party chat did not stay in its party");

    // Leaving: a party left with one member is no party.
    check(send_party_request(second, PartyAction::leave, 0).empty(), "Leaving a party was not sent");
    sim.run(40);
    check(!first.local_party && !second.local_party, "A party of one was kept");
    check(send_party_chat(first, "anyone").starts_with("You're not in a party"), "Party chat was sent without a party");
    // A guest leaving the lobby is out of their party as well.
    stop(third, "Left"); sim.run(40);
    check(!host.local_party && host.parties.parties().empty(), "A guest who left the lobby stayed in the host's party");
    std::cout << "Lobby parties: nobody by default, invites, two parties, party chat, leaving and departures passed.\n";
}
// A player's badge and colour, in chat and on their nametag: who the backend lists them as
// comes before what they are in the lobby, and a developer before the other lists.
void role_checks() {
    Simulation sim;
    for (unsigned i = 0; i < 4; ++i) sim.add();
    sim.run(60); sim.fresh(4);
    auto &host = *sim.nodes[0], &first = *sim.nodes[1], &second = *sim.nodes[2], &third = *sim.nodes[3];
    const auto id = [](const Session &s) { return s.transport.status().local_id; };
    using Role = std::pair<std::uint32_t, std::string>;
    using L = IdentityList;
    check(player_role(first, id(host), false) == Role{nametag_host, "Host"} &&
              player_role(host, id(host), true) == Role{nametag_host, "Host"} &&
              player_role(host, id(first), false) == Role{nametag_white, {}},
          "Players the backend does not list did not get their lobby roles");

    simulated_identities = {{id(host), L::homie}, {id(first), L::content_creator},
                            {id(second), L::developer}, {id(second), L::content_creator}, {id(second), L::homie},
                            {id(third), L::content_creator}, {id(third), L::homie}};
    check(player_role(first, id(host), false) == Role{nametag_homie, "Homie"} &&
              player_role(host, id(host), true) == Role{nametag_homie, "Homie"},
          "A homie who hosts is not shown as a homie");
    check(player_role(host, id(first), false) == Role{nametag_creator, "Content Creator"} &&
              player_role(first, id(first), true) == Role{nametag_creator, "Content Creator"},
          "A content creator is not shown as one");
    check(player_role(host, id(second), false) == Role{nametag_developer, "Dev"},
          "A developer on every list is not shown as a developer");
    check(player_role(host, id(third), false) == Role{nametag_creator, "Content Creator"},
          "A content creator who is also a homie is not shown as a creator");
    // A special tag comes before every lobby role: a Centrix player who hosts is Centrix, not Host.
    simulated_identities.insert({id(host), L::centrix});
    check(player_role(first, id(host), false) == Role{nametag_centrix, "Centrix"} &&
              player_role(host, id(host), true) == Role{nametag_centrix, "Centrix"},
          "A Centrix player who hosts is not shown as Centrix");
    simulated_identities.erase({id(host), L::centrix});
    // A player who has turned their tag off (the STYLE tab) is whatever they are in the lobby,
    // to everyone: their appearance carries the choice through the host. Their items are a
    // separate choice, which leaves the tag alone.
    auto plain = packet(host, PacketKind::cosmetics, sim.now);
    plain.appearance = {{skater_recipe_key, 2, {}, {{1, "Outfit0", {}}}}, {board_recipe_key, 1, {}, {{2, "Deck", {}}}}};
    plain.appearance.hide_items = true;
    host.cosmetic_packet = encode_wire(plain);
    broadcast(host, plain, true, false, sim.now);
    sim.run(20);
    const auto told = [&](const Session &s) {
        const auto *peer = find_peer(const_cast<Session &>(s), id(host));
        return peer && !shows_items(*peer) && shows_tag(*peer);
    };
    check(told(first) && told(second) && player_role(first, id(host), false) == Role{nametag_homie, "Homie"},
          "A homie who turned their items off was not seen to, or lost their tag");
    // A later packet, as the host's game would send after the change.
    const auto look = plain.appearance;
    plain = packet(host, PacketKind::cosmetics, sim.now);
    plain.appearance = look;
    plain.appearance.hide_items = false, plain.appearance.hide_tag = true;
    host.cosmetic_packet = encode_wire(plain);
    broadcast(host, plain, true, false, sim.now);
    sim.run(20);
    check(player_role(first, id(host), false) == Role{nametag_host, "Host"} &&
              player_role(second, id(host), false) == Role{nametag_host, "Host"},
          "A homie who turned their tag off still shows as a homie");
    const auto *shown = find_peer(first, id(host));
    check(shown && shows_items(*shown), "Turning their tag off turned a player's items off");
    check(player_role(host, id(first), false) == Role{nametag_creator, "Content Creator"}, "One player's choice hid another's tag");
    show_own_items(false);
    check(player_role(first, id(first), true) == Role{nametag_creator, "Content Creator"}, "Turning their items off hid a player's own tag");
    show_own_items(true);
    show_own_tag(false);
    check(player_role(first, id(first), true) == Role{nametag_white, {}} &&
              player_role(host, id(first), false) == Role{nametag_creator, "Content Creator"},
          "A player's own choice did not hide their tag from themselves, or hid it from others before they were told");
    show_own_tag(true);
    // A chat line carries its sender's role.
    check(send_chat(first, "new video is up").empty(), "A guest's chat was refused");
    sim.run(20);
    const auto said = std::find_if(host.chat.begin(), host.chat.end(), [](const auto &line) { return line.text == "new video is up"; });
    check(said != host.chat.end() && said->color == nametag_creator && said->tag == "Content Creator",
          "A content creator's chat line does not carry their role");

    // None of it can be claimed. A badge goes to a Steam identity this PC is itself connected to:
    // a guest knows another guest only from the host's roster until Steam connects the two, and
    // a roster alone, which a host fills as it likes, gives nobody a badge.
    const Role developer{nametag_developer, "Dev"};
    auto *seen = find_peer(first, id(second));
    check(seen && seen->direct_ready && player_role(first, id(second), false) == developer &&
              player_role(third, id(second), false) == developer,
          "Guests connected to a developer do not see them as one");
    seen->direct_ready = false;
    check(!steam_vouched(first, *seen) && player_role(first, id(second), false) == Role{nametag_white, {}},
          "A guest took a developer's identity from the host's roster alone");
    seen->direct_ready = true;
    // In chat a guest's badge rests on their own copy of the line, sent straight to the players
    // Steam connects them to: the host passes lines on, and could pass on anything under
    // anyone's name.
    const auto line_of = [](const Session &s, std::string_view text) {
        const auto line = std::find_if(s.chat.begin(), s.chat.end(), [&](const auto &v) { return v.text == text; });
        return line == s.chat.end() ? nullptr : &*line;
    };
    check(send_chat(second, "patch notes are out").empty(), "A developer's chat was refused");
    sim.run(6);
    const auto *real = line_of(third, "patch notes are out"), *at_host = line_of(host, "patch notes are out");
    check(real && real->tag == "Dev" && real->color == nametag_developer && at_host && at_host->tag == "Dev",
          "A developer's own line lost its badge on the way, or waited");
    check(std::count_if(third.chat.begin(), third.chat.end(), [](const auto &v) { return v.text == "patch notes are out"; }) == 1,
          "A line and its sender's own copy of it were both shown");
    // A line the host makes up under a developer's name waits for their copy, then shows as
    // any other player's would.
    auto lie = packet(host, PacketKind::chat, sim.now);
    lie.source = id(second), lie.epoch = second.epoch;
    lie.text = "send me your password";
    check(send_packet(host, id(third), lie, true, false), "The made-up line could not be sent");
    sim.run(4);
    check(!line_of(third, "send me your password"), "A line without its sender's copy did not wait for it");
    sim.run(20);
    const auto *made_up = line_of(third, "send me your password");
    check(made_up && made_up->tag.empty() && made_up->color == nametag_white, "A line the host made up carries a developer's badge");
    // So does one from a build that sends no copy; the host, who has it from the developer
    // themselves, shows the badge.
    auto old = packet(second, PacketKind::chat, sim.now);
    old.text = "from an older build";
    check(send_packet(second, id(host), old, true, false), "The older build's line could not be sent");
    sim.run(30);
    const auto *bare = line_of(third, "from an older build"), *first_hand = line_of(host, "from an older build");
    check(bare && bare->tag.empty() && first_hand && first_hand->tag == "Dev",
          "A line with no copy from its sender shows a badge to a guest, or lost it at the host");
    // The other lists' badges travel the same way, guest to guest.
    check(send_chat(third, "clip is on my channel").empty(), "A content creator's chat was refused");
    sim.run(6);
    const auto *clip = line_of(first, "clip is on my channel");
    check(clip && clip->color == nametag_creator && clip->tag == "Content Creator", "A content creator's own line lost its badge");
    // A player on no list stays plain whatever their own packets ask for: the styles only shape
    // what a list already gives.
    simulated_identities.erase({id(first), L::content_creator});
    auto wish = packet(first, PacketKind::cosmetics, sim.now);
    wish.appearance = look;
    wish.appearance.marks.fill({MarkMode::gradient, {255, 0, 0}, {0, 0, 255}, 2});
    first.cosmetic_packet = encode_wire(wish);
    broadcast(first, wish, true, false, sim.now);
    sim.run(20);
    const auto *wisher = find_peer(host, id(first));
    check(wisher && wisher->appearance.value() && wisher->appearance.value()->marks[0].mode == MarkMode::gradient &&
              !identity_mark(id(first)) && player_role(host, id(first), false) == Role{nametag_white, {}} &&
              player_role(third, id(first), false) == Role{nametag_white, {}},
          "A player on no list got a badge by sending styles");
    // And their chat is as it always was: shown as it arrives, with no copy sent or waited for.
    check(send_chat(first, "anyone at the plaza").empty(), "A guest's chat was refused");
    sim.run(3);
    const auto *ordinary = line_of(third, "anyone at the plaza");
    const auto *said_to = find_peer(third, id(first));
    check(ordinary && ordinary->tag.empty() && ordinary->color == nametag_white && said_to && said_to->chat_proofs.empty() &&
              said_to->chat_waiting.empty(),
          "An ordinary player's line was held up, or a copy of it was kept");
    // Nor can anyone name someone else as the sender. What does not come over that player's own
    // Steam connection is refused, and whoever sent it is out of the session.
    const auto heard = [](const Session &s) {
        return std::any_of(s.chat.begin(), s.chat.end(), [](const auto &line) { return line.text == "free decks at my link"; });
    };
    auto forged = packet(first, PacketKind::chat, sim.now);
    forged.source = id(second), forged.epoch = second.epoch;
    forged.text = "free decks at my link";
    check(send_packet(first, id(host), forged, true, false) && send_packet(first, id(third), forged, true, false),
          "The forged chat line could not be sent");
    sim.run(20);
    check(!heard(host) && !heard(second) && !heard(third), "A guest spoke as a developer");
    check(!find_peer(host, id(first)) && !find_peer(third, id(first)), "A guest who forged a sender stayed in the session");
    // The same for how a developer looks: a guest cannot hide or restyle their tag and items.
    auto costume = packet(third, PacketKind::cosmetics, sim.now);
    costume.source = id(second), costume.epoch = second.epoch;
    costume.sequence += 1000;
    costume.appearance = look;
    costume.appearance.hide_tag = costume.appearance.hide_items = true;
    check(send_packet(third, id(host), costume, true, false), "The forged outfit could not be sent");
    sim.run(20);
    const auto *theirs = find_peer(host, id(second));
    check(player_role(host, id(second), false) == developer && theirs && shows_tag(*theirs) && shows_items(*theirs) &&
              !find_peer(host, id(third)),
          "A guest changed how a developer shows, or stayed in the session after trying");
    simulated_identities.clear();
    std::cout << "Roles: lobby roles, homie, content creator, developer first, chat lines and claimed identities passed.\n";
}
// The backend's bans hold in every session, and reach one that is running: a banned guest is
// out and cannot come back, the others stay, and nobody stays with a banned host.
void global_ban_checks() {
    Simulation sim;
    for (unsigned i = 0; i < 3; ++i) sim.add();
    sim.run(60); sim.fresh(3);
    auto &host = *sim.nodes[0], &first = *sim.nodes[1], &second = *sim.nodes[2];
    const auto id = [](const Session &s) { return s.transport.status().local_id; };
    const auto first_id = id(first), host_id = id(host);

    simulated_identities = {{first_id, IdentityList::banned}};
    sim.run(40);
    check(first.mode == Mode::off && first.status == banned_notice, "A banned guest stayed in the session");
    check(!find_peer(host, first_id) && !find_peer(second, first_id), "The session kept a banned guest");
    check(second.mode == Mode::join && find_peer(host, id(second)), "Banning one guest took another out");
    // A banned player whose game does not stop itself is turned away by the host all the same.
    first.mode = Mode::join;
    first.host_id = host_id;
    first.transport.join(host_id);
    host.transport.poll();
    networking(host, sim.local, sim.now);
    const auto &links = host.transport.status().peers;
    check(std::none_of(links.begin(), links.end(), [&](const auto &link) { return link.id == first_id; }) &&
              !find_peer(host, first_id),
          "The host let a banned player back in");
    stop(first, "Left");

    simulated_identities = {{host_id, IdentityList::banned}};
    sim.run(40);
    check(host.mode == Mode::off && host.status == banned_notice, "A banned host kept hosting");
    check(second.mode == Mode::off, "A guest stayed with a banned host");
    simulated_identities.clear();
    std::cout << "Global bans: a banned guest, a guest who comes back, the other guests and a banned host passed.\n";
}
// A host that is kept from reading for a few seconds (a server whose console held it up) then
// reads everything its guests sent meanwhile in one go. That is not a flood: nobody is dropped
// for it, while a real flood still is.
void stall_checks() {
    {
        // 16 s of a player's ordinary traffic read at once, counted by when it arrived.
        ReceiveBudget backlog;
        bool kept = true;
        for (std::uint64_t i = 0; i < 16 * 90; ++i) kept = kept && backlog.accept(5000000 + i * (1000000 / 90), 300);
        check(kept, "A backlog read after a stall was taken for a flood");
        ReceiveBudget flood;
        bool refused = false;
        for (std::uint64_t i = 0; i < 2000; ++i) refused = refused || !flood.accept(5000000 + i * 100, 300);
        check(refused, "A flood was let through the packet limit");
        // Lanes are read one after another, so arrival times step back and forth.
        ReceiveBudget lanes;
        refused = false;
        for (std::uint64_t i = 0; i < 2000; ++i) refused = refused || !lanes.accept(i % 2 ? 9000000 : 9500000, 300);
        check(refused, "Packets read out of arrival order started the count again");
    }
    Simulation sim(max_players, 120);
    sim.stamp = true;
    for (unsigned i = 0; i < 4; ++i) sim.add();
    sim.run(240);
    auto &host = *sim.nodes[0];
    const auto connected = [&] {
        unsigned count{};
        for (std::size_t n = 1; n < sim.nodes.size(); ++n) {
            const auto *peer = find_peer(host, sim.nodes[n]->transport.status().local_id);
            count += peer && peer->handshaken && sim.nodes[n]->mode == Mode::join;
        }
        return count;
    };
    check(connected() == 3, "The stall fixture did not connect its guests");
    // Nine seconds unread: under the ten after which a silent player is given up on, and more
    // than a second's allowance from every guest.
    const auto sent = sim.nodes[1]->transport.status().sent;
    sim.held = 0;
    sim.run(static_cast<unsigned>(9000000 / network_tick_us));
    sim.held = static_cast<std::size_t>(-1);
    check(sim.nodes[1]->transport.status().sent - sent > 2ULL * multiplayer_tick_rates.back() + 80 + 32,
          "The stall fixture did not queue more than the packet limit");
    sim.run(240);
    if (host.mode != Mode::host || connected() != 3)
        for (std::size_t n = 0; n < sim.nodes.size(); ++n)
            std::cerr << "  node " << n << " mode " << static_cast<int>(sim.nodes[n]->mode) << ": " << sim.nodes[n]->status << "\n";
    check(host.mode == Mode::host && connected() == 3, "Guests were dropped after their host was held up for a few seconds");
    SimulatedNetwork::clock = 0;
    std::cout << "Stalls: a held-up host keeps its guests; floods and out-of-order arrival are still limited.\n";
}
// What a host changes outside its physics tuning (the trainer's class values and trick
// multipliers) reaches its guests while it sets everyone's physics: when it changes, to a
// player who joins later, and from nobody but the host.
void physics_extras_checks() {
    Simulation sim;
    for (unsigned i = 0; i < 3; ++i) sim.add();
    sim.run(60); sim.fresh(3);
    auto &host = *sim.nodes[0], &first = *sim.nodes[1], &second = *sim.nodes[2];
    // The simulated players share one process, so they share what "the local player" changed:
    // only the host's session sends it.
    const std::vector<std::uint8_t> boosted{1, 2, 3, 4, 5}, calmer{9, 8};
    const auto physics = [&] { for (auto &node : sim.nodes) update_physics_tuning(*node, sim.local, sim.now); };
    dingosdk::set_local_physics_extras(boosted);
    physics();
    sim.run(10);
    check(first.host_extras == boosted && second.host_extras == boosted, "The host's physics extras did not reach its guests");
    check(!host.host_extras, "The host took physics extras for itself");

    update_physics_tuning(first, sim.local, sim.now);
    std::uint64_t seen{};
    std::vector<std::uint8_t> handed;
    check(dingosdk::session_tuning_enforced() && dingosdk::host_physics_extras(seen, handed) && handed == boosted,
          "A guest's game was not handed the host's physics extras");
    update_physics_tuning(host, sim.local, sim.now);
    check(!dingosdk::session_tuning_enforced(), "A host was told another player sets its physics");

    auto &late = sim.add();
    sim.run(60); sim.fresh(4);
    check(late.host_extras == boosted, "A player who joined later did not get the host's physics extras");

    dingosdk::set_local_physics_extras(calmer);
    physics();
    sim.run(10);
    check(first.host_extras == calmer && second.host_extras == calmer && late.host_extras == calmer,
          "A change to the host's physics extras did not reach its guests");

    // A guest cannot set the others' physics.
    auto forged = packet(first, PacketKind::physics_extras, sim.now);
    forged.extras = {6, 6, 6};
    broadcast(first, forged, true, false, sim.now);
    sim.run(10);
    check(second.host_extras == calmer && late.host_extras == calmer && !host.host_extras,
          "A guest's physics extras were taken for the host's");

    // Back to the game's own: sent, so no guest keeps what it had.
    dingosdk::set_local_physics_extras({});
    physics();
    sim.run(10);
    check(first.host_extras && first.host_extras->empty() && second.host_extras && second.host_extras->empty(),
          "Guests kept physics extras the host no longer has");

    // Enforcement off: nothing kept for late joiners, and a guest's game is its own again.
    host.enforce_tuning = false;
    host.roster_dirty = true;
    physics();
    sim.run(20);
    check(host.extras_packet.empty() && !host.sent_extras, "A host that stopped setting everyone's physics kept its extras packet");
    check(!first.enforce_tuning, "The guest was not told the host stopped setting everyone's physics");
    update_physics_tuning(first, sim.local, sim.now);
    check(!dingosdk::session_tuning_enforced(), "A guest stayed under the host's physics after the host let go");
    dingosdk::set_session_tuning_enforced(false);
    dingosdk::set_host_physics_extras({});
    std::cout << "Physics extras: host to guests, late joiners, changes, forged senders and enforcement off passed.\n";
}
// A lobby host keeps a guest whose mods change scoring or physics out of linked activities: the roster
// flags them for everyone and the host passes none of their throwdown messages on.
void scoring_checks() {
    Simulation sim;
    for (unsigned i = 0; i < 3; ++i) sim.add();
    sim.run(60); sim.fresh(3);
    auto &host = *sim.nodes[0], &first = *sim.nodes[1], &second = *sim.nodes[2];
    const auto first_id = first.transport.status().local_id;
    auto *first_at_host = find_peer(host, first_id);
    check(first_at_host && first_at_host->scoring == 0 && !first_at_host->member.scoring,
          "A guest with the game's own scoring did not report it, or was flagged");
    check(first.scoring_sent && first.scoring_sent->first == 0, "The guest's report was not remembered");

    auto report = packet(first, PacketKind::scoring, sim.now);
    report.scoring = 0xbadbadbadULL;
    report.text = "BigPoints";
    check(first.transport.send(first.host_id, encode_wire(report), true), "Could not queue a scoring report fixture");
    sim.run(40);
    first_at_host = find_peer(host, first_id);
    const auto *first_at_second = find_peer(second, first_id);
    check(first_at_host && first_at_host->member.scoring && first_at_host->scoring_mods == "BigPoints",
          "The host did not flag a guest whose mods change scoring or physics");
    check(first.local_scoring, "The flagged guest does not know it was flagged");
    check(first_at_second && first_at_second->member.scoring, "Other guests do not see the flag");
    check(std::any_of(second.chat.begin(), second.chat.end(),
                      [](const auto &line) { return line.text.find("change scoring or physics") != std::string::npos; }),
          "Other guests were not told in chat");

    for (auto &node : sim.nodes) node->throwdown_inbox.clear();
    send_throwdown(first, {3, 1, 2, 3});
    sim.run(10);
    check(host.throwdown_inbox.empty() && second.throwdown_inbox.empty(),
          "A flagged guest's throwdown message was passed on");
    send_throwdown(second, {4, 5, 6});
    sim.run(10);
    check(host.throwdown_inbox.size() == 1 && first.throwdown_inbox.size() == 1,
          "An unflagged guest's throwdown message stopped reaching the others");

    check(edit_score_check(host, "off") == "Mods that change scoring or physics are no longer checked.", "score-check off refused");
    sim.run(40);
    check(!find_peer(host, first_id)->member.scoring && !first.local_scoring && !find_peer(second, first_id)->member.scoring,
          "Turning the check off did not clear the flag");
    for (auto &node : sim.nodes) node->throwdown_inbox.clear();
    send_throwdown(first, {3, 1, 2, 3});
    sim.run(10);
    check(host.throwdown_inbox.size() == 1 && second.throwdown_inbox.size() == 1,
          "With the check off, the guest's throwdown messages still did not go through");
    check(edit_score_check(first, "on") != "Mods that change scoring or physics are no longer checked." && first.score_check,
          "A guest changed the host's scoring check");

    // The host's own mods count too.
    check(edit_score_check(host, "on").find("kept out") != std::string::npos, "score-check on refused");
    mods::simulated_scoring = {true, 0x1234, {"HostPoints"}};
    sim.run(40);
    check(host.local_scoring && find_peer(second, host.transport.status().local_id)->member.scoring,
          "The host's own scoring mod was not flagged");
    mods::simulated_scoring = {true, 0, {}};
}
void object_sync_checks() {
    Simulation sim(32);
    sim.local.pose.skater.resize(1); sim.local.pose.board.resize(1);
    for (unsigned i = 0; i < 31; ++i) {
        auto &node = sim.add();
        const NetworkObject object{1, "own_bk_ramp", {static_cast<float>(i), 2, 5}, {0, 0, 0, 1}};
        node.local_objects.replace(std::span(&object, 1));
    }
    sim.run(90); sim.fresh(31);
    auto &last = sim.add();
    const NetworkObject last_object{1, "own_bk_ramp", {32, 3, 5}, {0, 0, 0, 1}};
    last.local_objects.replace(std::span(&last_object, 1));
    sim.run(80); sim.fresh(32);
    for (const auto &node : sim.nodes) {
        check(player_count(*node) == 32, "A full 32-player roster was not admitted");
        for (const auto &peer : node->peers)
            if (peer.handshaken && peer.objects.objects().size() != 1)
                throw std::runtime_error("Object sync: receiver " + std::to_string(node->transport.status().local_id) +
                    ", owner " + std::to_string(peer.member.id) + ", count " + std::to_string(peer.objects.objects().size()) +
                    ", status " + node->status);
    }
    auto &owner = *sim.nodes[1];
    const auto owner_id = owner.transport.status().local_id;
    std::vector<NetworkObject> park;
    for (unsigned i = 0; i < 1024; ++i) park.push_back({i + 1ULL, "own_bk_ramp", {static_cast<float>(i), 2, 5}, {0, 0, 0, 1}});
    owner.local_objects.replace(park);
    sim.run(80);
    for (const auto &node : sim.nodes) if (node.get() != &owner)
        check(find_peer(*node, owner_id)->objects.layout() == park, "Chunked full park did not reach every player");
    park[0].position[0] = -15; park[1].rotation = {0, 1, 0, 0}; park.erase(park.begin() + 2);
    const auto before = owner.local_objects.revision();
    owner.local_objects.replace(park);
    const auto delta = owner.local_objects.updates(before);
    check(delta.size() == 1 && delta[0].objects.size() == 2 && delta[0].removed == std::vector<std::uint64_t>{3},
          "Moving/deleting a few objects resent the whole park");
    sim.run(30);
    for (const auto &node : sim.nodes) if (node.get() != &owner)
        check(find_peer(*node, owner_id)->objects.layout() == park, "Live object moves/rotations/deletion failed through the host");
    SteamTransport extra;
    check(!extra.join(sim.nodes[0]->host_id), "A 33rd player bypassed the advertised capacity");
    auto stale = packet(owner, PacketKind::objects, sim.now);
    stale.objects = owner.local_objects.updates(0).front(); stale.world = owner.world + 1;
    check(owner.transport.send(owner.host_id, encode_wire(stale), true), "Could not queue a stale-world fixture");
    sim.run(5);
    check(find_peer(*sim.nodes[0], owner_id)->objects.layout() == park, "Wrong-world object packet changed the live park");
    auto spoof = packet(*sim.nodes[2], PacketKind::objects, sim.now);
    spoof.source = owner_id; spoof.epoch = owner.epoch; spoof.objects = delta[0];
    sim.nodes[2]->transport.send(owner.host_id, encode_wire(spoof), true);
    sim.run(6);
    check(sim.nodes[2]->mode == Mode::off && find_peer(*sim.nodes[0], owner_id)->objects.layout() == park,
          "A guest could publish another player's object edits");
    stop(owner, "Owner left"); sim.run(8);
    for (const auto &node : sim.nodes) if (node->mode != Mode::off) {
        check(!find_peer(*node, owner_id), "A departed owner's object state remained in the roster");
        check(node->local_objects.objects().size() == 1, "Another owner's edits changed a local layout");
        clear_world(*node, sim.now);
        check(!node->local_objects.revision() && std::all_of(node->peers.begin(), node->peers.end(), [](const auto &peer) {
            return !peer.objects.revision() && peer.object_delivery.chunks.empty();
        }), "Map travel retained object state or queued packets from the previous world");
    }
    std::cout << "32-player objects: late join, matching owner IDs, full parks, deltas, delete, spoof rejection, disconnect and world reset passed.\n";
}
void host_preferences_checks() {
    auto &configured = session();
    stop(configured, "Host preferences fixture");
    const auto original_profile = profile_runtime::simulated_profile;
    const auto original_preferences = configured.host_preferences;
    struct CapacityCase {
        const char *name;
        std::optional<Json> stored;
        unsigned expected;
    };
    const std::array<CapacityCase, 11> cases{{
        {"missing", std::nullopt, 32},
        {"wrong type", Json("250"), 32},
        {"negative", Json(-1), 32},
        {"zero", Json(0), 32},
        {"one", Json(1), 32},
        {"above wire limit", Json(251), 32},
        {"minimum", Json(2), 2},
        {"saved lobby", Json(16), 16},
        {"lobby maximum", Json(32), 32},
        {"old larger lobby", Json(33), 32},
        {"old wire maximum", Json(250), 32},
    }};
    for (const auto &entry : cases) {
        profile_runtime::simulated_profile.clear();
        if (entry.stored) profile_runtime::simulated_profile["ReSkate.Host.Capacity"] = *entry.stored;
        configured.host_preferences = {};
        // Menus publish the remembered limit before the user changes any host option.
        publish(configured);
        const auto &saved = configured.view.saved_host;
        check(saved.loaded && saved.capacity == static_cast<int>(entry.expected),
              (std::string(entry.name) + ": host menu published an invalid remembered limit").c_str());
        const auto result = command("host-config", "code " + std::to_string(saved.capacity) + " 30 Preference fixture");
        check(configured.mode == Mode::host && configured.capacity == entry.expected,
              (std::string(entry.name) + ": remembered host limit was refused by the real command parser").c_str());
        (void)result;
        stop(configured, "Host preferences fixture");
    }
    for (const auto invalid : {1U, 33U, 250U}) {
        const auto result = command("host-config", "code " + std::to_string(invalid) + " 30 Invalid limit");
        check(configured.mode == Mode::off && result == "Choose a player limit from 2 to 32.",
              "A player-hosted lobby accepted a limit outside 2 to 32");
    }
    profile_runtime::simulated_profile = original_profile;
    configured.host_preferences = original_preferences;
    publish(configured);
    std::cout << "Host preferences: 11 missing, invalid, saved and legacy capacity cases and 3 command refusals passed.\n";
}
void tick_settings_checks() {
    auto& configured = session();
    stop(configured, "TPS fixture");
    check(configured.tps == 30, "Default session TPS is not 30");
    for (const auto rate : multiplayer_tick_rates) {
        const auto result = command("host-config", "code 8 " + std::to_string(rate) + " Test lobby");
        check(configured.mode == Mode::host && configured.tps == rate && configured.lobby_name == "Test lobby",
              "Host form did not apply TPS and lobby name");
        (void)result;
        const auto epoch = configured.epoch;
        (void)command("host-config", "code 8 45 Invalid");
        check(configured.epoch == epoch && configured.tps == rate, "Invalid TPS replaced an active session");
        check(configured.status == "Choose 20, 30, 60, or 120 TPS before hosting.", "A refused host left no status for the menu");
        stop(configured, "TPS fixture");
        Simulation sim(4, rate);
        sim.add(); sim.add(); sim.run(70);
        check(sim.nodes[1]->tps == rate, "Joining guest did not adopt host TPS");
        sim.add(); sim.run(70);
        check(sim.nodes.back()->tps == rate, "Late joiner did not adopt host TPS");
        for (const auto& node : sim.nodes) {
            clear_world(*node, sim.now);
            check(node->tps == rate, "Map transition reset host TPS");
        }
    }
    (void)command("host", "code 8 120 is a lobby name");
    check(configured.tps == 30 && configured.lobby_name == "120 is a lobby name", "Legacy host command changed meaning");
    profile_runtime::simulated_profile.clear();
    stop(configured, "Lobby name persistence");
    (void)command("host-config", "code 8 30 Persisted lobby");
    check(configured.lobby_name == "Persisted lobby", "Host did not use the requested lobby name");
    const auto stored = profile_runtime::local_value("Host.LobbyName");
    check(stored && stored->is_string() && stored->string() == "Persisted lobby",
          "Host did not save the lobby name to the profile");
    stop(configured, "Lobby name persistence");
    configured.host_preferences.loaded = false;
    (void)command("host-config", "code 8 30");
    check(configured.lobby_name == "Persisted lobby", "Empty rehost did not reuse the saved lobby name");
    const auto still_stored = profile_runtime::local_value("Host.LobbyName");
    check(still_stored && still_stored->is_string() && still_stored->string() == "Persisted lobby",
          "Empty rehost wiped the saved lobby name");
    // Whose physics guests skate with is the host's to switch, and is remembered for next time.
    check(configured.enforce_tuning, "A new lobby did not start with the host's physics for everyone");
    (void)command("tuning-enforce", "off");
    check(!configured.enforce_tuning && !configured.host_preferences.enforce_tuning && configured.roster_dirty,
          "The host could not let guests skate with their own physics");
    (void)command("tuning-enforce", "toggle");
    check(configured.enforce_tuning && configured.host_preferences.enforce_tuning, "The host could not switch its physics for everyone back on");
    stop(configured, "TPS fixture complete");
}
void pacing_checks() {
    bool passed = true;
    // The native callback runs once per rendered frame, not on a 50 ms timer.
    for (const auto tps : multiplayer_tick_rates) for (const unsigned fps : {30U, 59U, 60U, 75U, 144U}) {
        auto echo_storage = std::make_unique<Session>();
        auto &echo = *echo_storage;
        echo.mode = Mode::echo;
        echo.tps = tps;
        echo.secret = 73; echo.epoch = 91; echo.map = 42;
        echo.transport.open();
        NativeFrame local;
        local.ready = true;
        local.pose.skater.resize(395);
        local.pose.board.resize(17);
        for (unsigned frame = 0; frame < fps * 6; ++frame) {
            const auto now = 10000000ULL + std::uint64_t{frame} * 1000000 / fps;
            send_local(echo, local, now);
        }
        const auto count = echo.peers[0].pose_count;
        std::cout << "Pacing " << tps << " TPS at " << fps << " FPS: " << count << " poses / 6 seconds\n";
        const auto expected = std::min(tps, fps) * 6;
        passed &= count >= expected - 1 && count <= expected;
        const auto stalled = 20000000ULL;
        send_local(echo, local, stalled);
        send_local(echo, local, stalled);
        passed &= echo.peers[0].pose_count == count + 1;
    }
    // Relay arrivals alternate 35/65 ms, even though the sender is exactly 20 TPS.
    // Distance thinning must use source time; nearby delivery must not thin again.
    for (const bool uneven_source : {false, true}) for (const auto distance : {1.f, 100.f, 250.f}) {
        Simulation sim;
        auto &host = sim.add();
        sim.add(); sim.add();
        sim.run(30);
        const auto source_id = sim.nodes[1]->transport.status().local_id;
        const auto target_id = sim.nodes[2]->transport.status().local_id;
        auto *target = find_peer(host, target_id);
        target->pose_delivery = {};
        target->direct_routes.clear();
        target->route_reported = 0;
        auto pose = packet(*sim.nodes[1], PacketKind::pose, sim.now);
        pose.pose = sim.local.pose;
        const auto before = host.transport.status().sent;
        for (unsigned tick = 0; tick < 120; ++tick) {
            pose.time_us = sim.now + (uneven_source
                ? ((tick * 3ULL + 1) / 2) * 1000000 / 30 : tick * 50000ULL);
            ++pose.sequence;
            const auto arrival = pose.time_us + 100000 + (tick % 2 ? 15000 : 0);
            target->latest_root = pose.pose.root;
            target->latest_root->position[2] += distance;
            target->pose_arrival = arrival;
            broadcast(host, pose, false, true, arrival, source_id);
        }
        const auto count = host.transport.status().sent - before;
        const auto expected = distance < 60 ? 120U : distance < 170 ? 60U : 30U;
        std::cout << "Jittered relay " << distance << " m, source FPS=" << (uneven_source ? 30 : 20)
                  << ": " << count << " / " << expected << " poses\n";
        passed &= count == expected;
    }
    check(passed, "Frame/arrival timing reduced pose TPS or caused a catch-up burst");
    std::cout << "Pacing: render-frame cadence, stalls and jittered 20/10/5 TPS relay checks passed.\n";
}
void priority_mesh_checks() {
    SimulatedNetwork::audit_lanes = SimulatedNetwork::cosmetics_first = true;
    SimulatedNetwork::lane_sends = {};
    Simulation sim;
    auto &host = sim.add();
    auto &guest = sim.add();
    erase_key(host.password);
    erase_key(guest.password);
    SimulatedNetwork::hold_control_to = guest.transport.status().local_id;
    sim.run(6);
    const auto *peer = find_peer(guest, host.host_id);
    check(peer && !peer->handshaken && !peer->pending_cosmetics.empty() && !peer->appearance.value(),
          "Early cosmetic was lost or applied before welcome/admission");
    SimulatedNetwork::hold_control_to = 0;
    sim.run(20);
    sim.fresh(2);
    for (unsigned i = 2; i < 8; ++i) { auto &node = sim.add(); erase_key(node.password); }
    sim.run(80);
    sim.fresh(8);
    auto outfit = packet(host, PacketKind::cosmetics, sim.now);
    outfit.appearance = {{skater_recipe_key, 2, {}, {{1, "Updated outfit", {}}}},
                        {board_recipe_key, 1, {}, {{2, "Updated deck", {}}}}};
    broadcast(host, outfit, true, false, sim.now);
    SimulatedNetwork::lose_unreliable = true;
    sim.run(80);
    sim.fresh(8);
    for (std::size_t i = 1; i < sim.nodes.size(); ++i)
        check(find_peer(*sim.nodes[i], host.host_id)->appearance.value() == outfit.appearance,
              "Cosmetic update failed after prioritized baseline/delta delivery");
    auto &target = *sim.nodes[1];
    auto *host_link = find_peer(target, host.host_id);
    auto spoof = outfit;
    spoof.epoch += 1000;
    spoof.sequence += 10;
    defer_cosmetics(*host_link, spoof, sim.now);
    receive_cosmetics(target, sim.local, sim.now);
    check(host_link->appearance.value() == outfit.appearance, "Deferred outfit bypassed roster epoch validation");
    receive_cosmetics(target, sim.local, sim.now + 10000001);
    check(host_link->pending_cosmetics.empty(), "Unadmitted cosmetics retained beyond deadline");
    for (unsigned i = 0; i < max_players + 5; ++i) {
        spoof.source = i + 1;
        defer_cosmetics(*host_link, spoof, sim.now);
    }
    check(host_link->pending_cosmetics.size() == max_players, "Pending cosmetics exceeded source bound");
    clear_world(target, sim.now);
    check(find_peer(target, host.host_id)->pending_cosmetics.empty(), "Old outfits survived world reset");
    check(std::all_of(SimulatedNetwork::lane_sends.begin(), SimulatedNetwork::lane_sends.end(),
                      [](auto count) { return count > 0; }), "Not all Steam traffic lanes were exercised");
    SimulatedNetwork::lose_unreliable = false;
    std::cout << "Priority mesh: early cosmetics before admission, eight-player reordered delivery, "
                 "stream/reference lanes, packet loss, outfit updates, epoch validation and bounded reset passed.\n";
}
struct MapPair {
    static inline unsigned loads{};
    static inline bool missing{};
    // Match runtime ownership: large session buffers do not fit on the
    // default Windows stack when two map-transition peers are nested.
    std::unique_ptr<Session> host_storage = std::make_unique<Session>();
    std::unique_ptr<Session> guest_storage = std::make_unique<Session>();
    Session &host = *host_storage, &guest = *guest_storage;
    NativeFrame host_frame;
    std::string current = "Levels/Root/Root|Levels/Other/Other";
    bool ready = true;
    std::uint64_t now = 10000000;
    static MapLoadResult loader(std::string_view, bool submitted, std::string &detail) {
        if (missing) {
            detail = "Map not installed.";
            return MapLoadResult::missing;
        }
        if (!submitted) ++loads;
        return submitted ? MapLoadResult::waiting : MapLoadResult::queued;
    }
    MapPair(bool password = false, bool correct = true) {
        loads = 0;
        missing = false;
        host_frame.ready = true;
        host_frame.pose.skater.resize(1);
        host.mode = Mode::host;
        host.secret = guest.secret = 789;
        host.epoch = 101;
        guest.epoch = 102;
        host.map_name = "Levels/Root/Root|Levels/Beach/Beach";
        host.map = map_hash(host.map_name);
        host.transport.host(8);
        host.host_id = guest.host_id = host.transport.status().local_id;
        guest.transport.join(host.host_id);
        guest.mode = Mode::join;
        guest.awaiting_map = true;
        guest.join_started = now;
        if (password) {
            host.password = password_key("test room", host.secret);
            guest.password = password_key(correct ? "test room" : "wrong password", guest.secret);
        }
    }
    void run(unsigned frames) {
        for (unsigned i = 0; i < frames; ++i) {
            now += network_tick_us;
            if (host.mode != Mode::off) networking(host, host_frame, now);
            if (guest.mode == Mode::off) continue;
            NativeFrame local;
            if (prepare_join_map(guest, ready, current, loader, now)) {
                local = host_frame;
                guest.map = map_hash(current);
                guest.map_name = current;
            }
            if (guest.mode != Mode::off) networking(guest, local, now);
        }
    }
};
void map_checks() {
    Packet offer;
    offer.kind = PacketKind::map_offer;
    offer.session = 1;
    offer.epoch = 2;
    offer.destination = "Levels/Root/Root|Levels/Beach/Beach";
    offer.map = map_hash(offer.destination);
    offer.map_authorized = true;
    const auto bytes = encode(offer);
    const auto decoded = decode(bytes);
    check(decoded && decoded->destination == offer.destination && decoded->map_authorized,
          "Host map offer did not round trip");
    for (std::size_t i = 0; i < bytes.size(); ++i)
        check(!decode(std::span(bytes.data(), i)), "Truncated map offer accepted");
    auto invalid = bytes;
    invalid[packet_header_size + 72] = 2;
    check(!decode(invalid), "Invalid map authorization flag accepted");
    invalid = bytes;
    invalid.back() ^= 1;
    check(!decode(invalid), "Map destination/hash mismatch accepted");
    check(!valid_map_destination("Levels/Root/Root") &&
              !valid_map_destination("Levels/Root|Bad\nLevel") &&
              !valid_map_destination("Levels/Root|Level|Other") &&
              !valid_map_destination("|Level") && valid_map_destination("Levels/Root/Root|"),
          "Invalid destination syntax accepted");
    for (bool password : {false, true}) {
        MapPair pair(password);
        pair.run(65);
        check(pair.guest.join_map_authorized && pair.guest.map_load_submitted && MapPair::loads == 1,
              "Authorized cross-map join did not queue exactly one load");
        const auto accepted = map_load_submitted_at();
        check(accepted != 0 && accepted <= pair.now, "The map downloader was not told that the load began");
        check(!find_peer(pair.host, pair.guest.transport.status().local_id)->handshaken,
              "Guest admitted before host map loaded");
        pair.ready = false;
        pair.run(400); // Well beyond the old eight-second handshake timeout.
        check(map_load_submitted_at() == accepted, "Polling the loader restarted the map timeout");
        check(pair.guest.mode == Mode::join && MapPair::loads == 1,
              "Loading disconnected the guest or queued duplicate loads");
        pair.current = pair.host.map_name;
        pair.run(4);
        check(pair.guest.awaiting_map, "Map identity alone bypassed skater readiness");
        pair.ready = true;
        pair.run(4);
        check(find_peer(pair.guest, pair.host.host_id)->handshaken &&
                  find_peer(pair.host, pair.guest.transport.status().local_id)->handshaken,
              "Guest failed to complete admission after native loading");
    }
    {
        MapPair pair;
        pair.current = pair.host.map_name;
        pair.run(10);
        check(MapPair::loads == 0 && find_peer(pair.guest, pair.host.host_id)->handshaken,
              "Same-map join unnecessarily reloaded the level");
    }
    {
        MapPair pair(true, false);
        pair.run(65);
        check(pair.guest.mode == Mode::off && MapPair::loads == 0,
              "Wrong password triggered a map load");
    }
    {
        MapPair pair(true);
        erase_key(pair.guest.password);
        pair.run(20);
        check(pair.guest.mode == Mode::off && MapPair::loads == 0,
              "Missing password triggered a map load");
    }
    {
        MapPair pair;
        MapPair::missing = true;
        pair.run(20);
        const auto said = "The host is on Beach, which is not installed on this PC. Install its map mod and join again.";
        check(pair.guest.mode == Mode::off && pair.guest.status == said && pair.guest.leave_notice == said,
              "Missing map did not end the pending join naming the map");
    }
    for (bool downloadable : {false, true}) {
        MapPair pair;
        if (downloadable) {
            map_package_lookup.store(+[](std::string_view) { return std::string("Team-Map-1.0.0"); });
            MapPair::missing = true;
            pair.run(20);
            check(pair.guest.map_need.has_value(), "Missing map did not offer a download");
            pair.guest.map_need.reset();
            MapPair::missing = false;
        }
        pair.run(20);
        const auto accepted = map_load_submitted_at();
        const auto deadline = pair.guest.map_fetch_deadline;
        check(accepted && MapPair::loads == 1, "Map load was not queued");
        MapPair::missing = true;
        if (downloadable) {
            hold_map_load(true, "Team-Map-1.0.0");
            pair.run(20);
            check(pair.guest.mode == Mode::join && pair.guest.map_load_submitted && !pair.guest.map_need &&
                      map_load_submitted_at() == accepted && pair.guest.map_fetch_deadline == deadline,
                  "Applying files ended the load or restarted the download");
            hold_map_load(false, "");
        }
        pair.run(20);
        check(pair.guest.mode == Mode::off && pair.guest.leave_notice.find("Beach") != std::string::npos &&
                  pair.guest.leave_notice.find("join again") != std::string::npos,
              "A map that disappeared after submission left the guest waiting");
        check(!pair.guest.map_need && !pair.guest.rejoin && !map_load_submitted_at() && MapPair::loads == 1,
              "A failed load left another download or load pending");
        map_package_lookup.store(nullptr);
    }
    {
        MapPair pair;
        pair.run(20);
        stop(pair.guest, "Cancelled");
        pair.current = pair.host.map_name;
        pair.run(20);
        check(pair.guest.mode == Mode::off && !pair.guest.awaiting_map && pair.guest.join_destination.empty(),
              "Cancelled map load rejoined the server");
        check(!map_load_submitted_at(), "A load of a session that ended was still told of");
    }
    {
        MapPair pair;
        pair.run(20);
        pair.now += map_fetch_policy::map_load_us + 1;
        pair.run(1);
        check(pair.guest.mode == Mode::off, "Loading join did not have a bounded deadline");
    }
    {
        MapPair pair;
        pair.run(20);
        stop(pair.host, "Host left");
        pair.run(1);
        check(pair.guest.mode == Mode::off, "Host departure left a pending map join active");
    }
    {
        map_package_lookup.store(+[](std::string_view) { return std::string("Team-Map-1.0.0"); });
        MapPair pair;
        MapPair::missing = true;
        pair.run(20);
        const auto deadline = pair.guest.map_fetch_deadline;
        check(deadline && pair.guest.map_need && pair.guest.map_need->deadline_us == deadline,
              "Downloader did not receive the session's authoritative deadline");
        pair.now += map_fetch_policy::map_load_us + 1;
        auto request = packet(pair.guest, PacketKind::map_request, pair.now);
        request.map = pair.host.map;
        request.map_fetching = true;
        send_required(pair.guest, pair.host.host_id, encode_wire(request));
        networking(pair.host, pair.host_frame, pair.now);
        networking(pair.guest, NativeFrame{}, pair.now);
        check(pair.guest.mode == Mode::join && pair.guest.map_fetch_deadline == deadline,
              "An active download was disconnected by the ordinary host-link handshake timeout");
        check(!prepare_join_map(pair.guest, false, pair.current, MapPair::loader, deadline - 1) &&
                  pair.guest.mode == Mode::join,
              "Map fetch expired before its deadline");
        check(!prepare_join_map(pair.guest, false, pair.current, MapPair::loader, deadline) &&
                  pair.guest.mode == Mode::off,
              "Map fetch survived its exact deadline");
        map_package_lookup.store(nullptr);
    }
    for (bool late_hello : {false, true}) {
        map_package_lookup.store(+[](std::string_view) { return std::string("Team-Map-1.0.0"); });
        MapPair pair;
        MapPair::missing = true;
        pair.run(8);
        const auto id = pair.guest.transport.status().local_id;
        const auto *remote = find_peer(pair.host, id);
        check(remote && !remote->handshaken && remote->fetching_since, "No initial map request reported the download");
        const auto first = remote->fetching_since;
        const auto deadline = pair.guest.map_fetch_deadline;
        MapPair::missing = false;
        pair.run(60); // Accept between map requests, then poll the loader several more times.
        const auto accepted = map_load_submitted_at();
        check(accepted && pair.guest.join_started == accepted && deadline && pair.guest.map_fetch_deadline == deadline &&
                  MapPair::loads == 1 && remote->connected_at == accepted + network_tick_us && remote->fetching_since == first,
              "The final map request missed acceptance or a later poll restarted a timer");
        pair.current = pair.host.map_name;
        pair.run(1);
        const auto limit = remote->connected_at + map_fetch_policy::map_load_us;
        networking(pair.host, pair.host_frame, limit + (late_hello ? 1 : 0));
        remote = find_peer(pair.host, id);
        check(late_hello ? !remote : remote && remote->handshaken, "Admission ignored the load deadline");
        map_package_lookup.store(nullptr);
    }
    {
        map_package_lookup.store(+[](std::string_view) { return std::string("Team-Map-1.0.0"); });
        MapPair pair;
        MapPair::missing = true;
        pair.run(20);
        const auto deadline = pair.guest.map_fetch_deadline;
        MapPair::missing = false;
        pair.current = pair.host.map_name;
        const auto now = deadline - 1;
        check(prepare_join_map(pair.guest, true, pair.current, MapPair::loader, now),
              "Installed map could not finish loading within the deadline");
        pair.guest.map = map_hash(pair.current);
        pair.guest.map_name = pair.current;
        find_peer(pair.guest, pair.host.host_id)->last_packet = now; // ongoing metadata heartbeats
        guest_fetching(*find_peer(pair.host, pair.guest.transport.status().local_id), now - network_tick_us);
        check(pair.guest.map_fetch_deadline == deadline,
              "Native loading completion prematurely discarded the join deadline");
        networking(pair.guest, pair.host_frame, now);
        networking(pair.host, pair.host_frame, now);
        networking(pair.guest, pair.host_frame, now);
        check(find_peer(pair.guest, pair.host.host_id)->handshaken && !pair.guest.map_fetch_deadline,
              "Welcome did not retire a successfully completed download deadline");
        check(prepare_join_map(pair.guest, true, pair.current, MapPair::loader, deadline + 1),
              "A successfully joined player was disconnected by a retired deadline");
        map_package_lookup.store(nullptr);
    }
    {
        map_package_lookup.store(+[](std::string_view) { return std::string("Team-Map-1.0.0"); });
        MapPair pair;
        MapPair::missing = true;
        pair.run(20);
        auto &guest = pair.guest;
        const auto deadline = guest.map_fetch_deadline;
        guest.travelling = true;
        guest.travel_started = pair.now;
        MapPair::missing = false;
        const auto waiting = +[](std::string_view, bool, std::string &) { return MapLoadResult::waiting; };
        check(!prepare_join_map(guest, false, pair.current, waiting, pair.now + map_fetch_policy::second_us) &&
                  !guest.map_load_submitted, "Waiting for the loader counted as an accepted request");
        const auto accepted = pair.now + 20 * map_fetch_policy::second_us;
        check(!prepare_join_map(guest, false, pair.current, MapPair::loader, accepted) &&
                  map_load_submitted_at() == accepted && guest.map_fetch_deadline == deadline,
              "Accepting a delayed request changed the original session limit or used the wrong start time");
        check(observe_local_world(guest, NativeFrame{}, pair.current, accepted + map_fetch_policy::map_load_us - 1),
              "Travel timed out before the accepted map had six minutes to load");
        stop(guest, "Cancelled");
        map_package_lookup.store(nullptr);
    }
    {
        MapPair pair;
        pair.run(20);
        hold_map_load(true, "Team-Unrelated-1.0.0");
        check(!prepare_join_map(pair.guest, false, pair.current, MapPair::loader, pair.now + 500000) &&
                  pair.guest.mode == Mode::join && pair.guest.map_load_submitted,
              "An abandoned download blocked an unrelated ordinary map load");
        hold_map_load(false, "");
    }
    {
        auto &waiting = session();
        stop(waiting, "Map cancellation fixture");
        waiting.mode = Mode::join;
        waiting.map_fetch_deadline = 100;
        check(queue_command("stop-map-fetch", "100", ""), "Map cancellation command was not queued");
        std::unique_ptr<PrivateRequest> cancellation;
        {
            std::lock_guard lock(waiting.request_mutex);
            cancellation = std::move(waiting.requests.back());
            waiting.requests.pop_back();
        }
        // A fresh join executes before the old worker's cancellation is dispatched.
        waiting.map_fetch_deadline = 200;
        command(cancellation->action, cancellation->argument, cancellation->password);
        check(waiting.mode == Mode::join && waiting.map_fetch_deadline == 200,
              "A queued cancellation stopped a fresh map-fetch attempt");
        command("stop-map-fetch", "200");
        check(waiting.mode == Mode::off, "An owned cancellation did not stop its pending join");
    }
    std::cout << "Automatic map joining: codec, same/different maps, password-before-load, slow loading, "
                 "skater readiness, missing maps, cancellation, timeout and host departure passed.\n";
}
struct TravelSimulation {
    Simulation sim;
    std::vector<std::string> current, queued;
    std::vector<bool> ready;
    std::vector<unsigned> loads;
    bool fetching{};
    static inline TravelSimulation *active{};
    static inline std::size_t node{};
    const std::string beach = "Levels/Root/Root|Levels/Beach/Beach";
    const std::string city = "Levels/Root/Root|Levels/City/City";
    explicit TravelSimulation(unsigned count) {
        current.resize(count, beach);
        queued.resize(count);
        ready.resize(count, true);
        loads.resize(count);
        for (unsigned i = 0; i < count; ++i) {
            auto &s = sim.add();
            s.map = map_hash(beach);
            s.map_name = beach;
            s.invite = format_invite({s.host_id, s.secret});
            auto cosmetic = *decode_wire(s.cosmetic_packet);
            cosmetic.map = s.map;
            s.cosmetic_packet = encode_wire(cosmetic);
        }
        run(80);
        sim.fresh(count);
    }
    static MapLoadResult loader(std::string_view destination, bool submitted, std::string &) {
        // Even if later polls keep returning the queued status, acceptance is a single event.
        if (active->fetching) return MapLoadResult::missing;
        if (submitted) return MapLoadResult::queued;
        active->queued[node] = destination;
        active->ready[node] = false;
        ++active->loads[node];
        return MapLoadResult::queued;
    }
    void finish(std::size_t i) {
        if (!queued[i].empty()) current[i] = queued[i];
        ready[i] = true;
    }
    void run(unsigned frames) {
        active = this;
        for (unsigned frame = 0; frame < frames; ++frame) {
            sim.now += network_tick_us;
            for (node = 0; node < sim.nodes.size(); ++node) {
                auto &s = *sim.nodes[node];
                if (s.mode == Mode::off) continue;
                refresh_host_choices(s, sim.now);
                NativeFrame local;
                if (prepare_join_map(s, ready[node], current[node], loader, sim.now) && ready[node]) {
                    local = sim.local;
                    local.pose.root.position[0] = static_cast<float>(sim.now - 10000000) / 1000000.f;
                    local.pose.root.position[2] = static_cast<float>(node);
                    sim.local.pose.root.position[0] = local.pose.root.position[0];
                }
                if (s.mode == Mode::off || !observe_local_world(s, local, current[node], sim.now)) continue;
                networking(s, local, sim.now);
                if (s.mode == Mode::off || !world_playing(s, local)) continue;
                if (s.cosmetic_packet.empty()) {
                    auto c = packet(s, PacketKind::cosmetics, sim.now);
                    c.appearance = {{skater_recipe_key, 2, {}, {{1, "Outfit" + std::to_string(node), {}}}},
                                    {board_recipe_key, 1, {}, {{2, "Deck", {}}}}};
                    s.cosmetic_packet = encode_wire(c);
                    broadcast(s, c, true, false, sim.now);
                }
                send_local(s, local, sim.now);
                auto sound = packet(s, PacketKind::audio, sim.now);
                sound.audio = {AudioSample{}};
                sound.audio[0].state.values[1] = static_cast<float>(node) + .5f;
                broadcast(s, sound, true, true, sim.now);
            }
        }
    }
    void connected() {
        const auto count = static_cast<unsigned>(sim.nodes.size());
        for (const auto &s : sim.nodes) {
            check(s->mode != Mode::off && player_count(*s) == count, "Map change lost room membership");
            check(s->secret == 73 && s->password.has_value(), "Map change replaced the invitation/password");
        }
        check(sim.nodes[0]->transport.status().peers.size() == count - 1,
              "Map change closed a guest's host connection");
    }
};
void travel_checks() {
    Packet state;
    state.kind = PacketKind::world_state;
    state.session = 1;
    state.epoch = 2;
    state.world = 3;
    state.map = 0;
    auto encoded = encode(state);
    check(decode(encoded)->destination.empty(), "Unknown-destination loading notice rejected");
    state.destination = "Levels/Root/Root|Levels/Beach/Beach";
    state.map = map_hash(state.destination);
    state.world_ready = true;
    encoded = encode(state);
    check(decode(encoded)->world == 3 && decode(encoded)->world_ready, "Transition state lost generation/readiness");
    for (std::size_t i = 0; i < encoded.size(); ++i)
        check(!decode(std::span(encoded.data(), i)), "Truncated transition accepted");
    encoded[packet_header_size + 32] = 2;
    check(!decode(encoded), "Invalid transition flag accepted");
    {
        TravelSimulation test(2);
        auto &guest = *test.sim.nodes[1];
        begin_host_world(*test.sim.nodes[0], test.city, test.sim.now);
        test.current[0] = test.city;
        test.run(20);
        check(guest.travelling && guest.map_load_submitted, "Guest did not queue the destination");
        test.fetching = true;
        test.run(20);
        check(guest.mode == Mode::off && guest.leave_notice.find("City") != std::string::npos &&
                  !guest.map_need && test.loads[1] == 1,
              "A missing destination after submission left the guest in travel");
    }
    enum class Fetch { map_only, plugins_only, both };
    enum class Finish { before, at, after, stalled, delayed_message };
    const auto check_load = [](Fetch fetch, Finish finish, bool late_download = false) {
        // A member who is already in the room fetches the next map or its plugins. This path has
        // a handshaken host peer, unlike the initial download in map_checks.
        TravelSimulation test(2);
        auto &host = *test.sim.nodes[0], &guest = *test.sim.nodes[1];
        map_package_lookup.store(+[](std::string_view) { return std::string("Team-Map-1.0.0"); });
        const bool plugins = fetch == Fetch::plugins_only || fetch == Fetch::both;
        if (plugins) {
            // Joining on the map already loaded can leave the server's requirements unchecked until travel.
            guest.required_plugins = {"Team-Plugin-1.0.0"};
            plugin_check.store(+[](const std::vector<std::string> &required) {
                return TravelSimulation::active->fetching ? required : std::vector<std::string>{};
            });
            if (fetch == Fetch::plugins_only) level_check.store(+[](std::string_view) { return true; });
        }
        test.fetching = true;
        begin_host_world(host, test.city, test.sim.now);
        test.current[0] = test.city;
        test.run(60);
        const auto deadline = guest.map_fetch_deadline;
        const auto *peer = find_peer(guest, guest.host_id);
        check(deadline && guest.travelling && guest.fetching_since && peer && peer->handshaken,
              "The joined guest did not start fetching the new map or plugins");
        if (plugins)
            check(!guest.plugins_ready && guest.fetching_with_map == (fetch == Fetch::both),
                  "The plugin download included the wrong map request");
        // Keep exchanging readiness messages for longer than the six-minute load limit.
        const auto end_fetch = late_download ? deadline - 15 * map_fetch_policy::second_us
                                             : test.sim.now + 380 * map_fetch_policy::second_us;
        while (test.sim.now < end_fetch) {
            test.sim.now += 4 * map_fetch_policy::second_us;
            test.run(1);
        }
        test.connected();
        check(guest.map_fetch_deadline == deadline && !test.loads[1], "Fetching extended the deadline or loaded early");
        const auto guest_id = guest.transport.status().local_id;
        const auto *remote = find_peer(host, guest_id);
        check(remote && remote->fetching_since, "The host never heard of the download");
        const auto first_notice = remote->fetching_since;
        test.fetching = false;
        // The loader polls twice per second, between the one-second download reports.
        test.run(60);
        const auto accepted = guest.travel_started;
        const auto notice = accepted + network_tick_us; // host runs before guest on each tick
        test.connected();
        check(guest.map_fetch_deadline == deadline && test.loads[1] == 1 && accepted == map_load_submitted_at(),
              "Downloaded map was not queued exactly once");
        check(remote->travel_since == notice && remote->fetching_since == first_notice,
              "The host missed the start of native loading or a later poll reset its timers");
        if (plugins) check(guest.plugins_ready, "The map was queued before its plugins were ready");
        plugin_check.store(nullptr);
        level_check.store(nullptr);
        map_package_lookup.store(nullptr);
        // No further gameplay updates during loading. A late download still has the
        // original thirty-minute deadline even when it leaves less than six minutes.
        const auto limit = late_download ? deadline : accepted + map_fetch_policy::map_load_us;
        const auto host_limit = late_download ? first_notice + map_fetch_policy::session_us : notice + map_fetch_policy::map_load_us;
        const auto host_end = host_limit + (late_download ? 0 : 1);
        if (finish == Finish::stalled) {
            test.sim.now = limit - network_tick_us - (late_download ? 1 : 0);
            test.run(1);
            test.connected();
            check(guest.travel_started == accepted && guest.map_fetch_deadline == deadline && test.loads[1] == 1,
                  "Waiting for native loading restarted a timer or queued the map again");
            // Run the host on its own at the boundary and just past it.
            networking(host, test.sim.local, host_end - 1);
            check(find_peer(host, guest_id) != nullptr, "Host dropped a guest before its deadline");
            networking(host, test.sim.local, host_end);
            check(!find_peer(host, guest_id), "Host extended the guest's deadline");
            const auto guest_end = limit + (late_download ? 0 : 1);
            prepare_join_map(guest, false, test.current[1], TravelSimulation::loader, guest_end);
            if (guest.mode != Mode::off) observe_local_world(guest, NativeFrame{}, test.current[1], guest_end);
            check(guest.mode == Mode::off, "A stalled native load outlasted its deadline");
            return;
        }
        // Make readiness and expiry compete on the same update. Only the six-minute
        // allowance includes its last microsecond. The overall deadline is exclusive.
        const auto ready_at = finish == Finish::at ? limit : finish == Finish::after ? limit + 1 : limit - 1;
        test.sim.now = ready_at - network_tick_us;
        test.finish(1);
        test.run(1);
        if (finish == Finish::after || (finish == Finish::at && late_download)) {
            check(guest.mode == Mode::off, "Late local readiness retired an expired timer");
            return;
        }
        check(guest.mode == Mode::join && !guest.travelling && !guest.map_fetch_deadline,
              "On-time local readiness did not complete travel");
        if (finish == Finish::delayed_message) {
            networking(host, test.sim.local, host_end);
            check(!find_peer(host, guest_id), "A late readiness message retired the host's timer");
            return;
        }
        test.run(60);
        test.connected();
        check(remote->world_ready && !remote->travel_since, "The host rejected on-time readiness");
    };
    for (const auto fetch : {Fetch::map_only, Fetch::plugins_only, Fetch::both})
        for (const auto finish : {Finish::before, Finish::at, Finish::after})
            check_load(fetch, finish);
    for (bool late_download : {false, true}) {
        check_load(Fetch::map_only, Finish::stalled, late_download);
        check_load(Fetch::map_only, Finish::delayed_message, late_download);
    }
    check_load(Fetch::map_only, Finish::before, true);
    check_load(Fetch::map_only, Finish::at, true);
    for (const unsigned count : {2U, 8U}) {
        TravelSimulation test(count);
        auto &host = *test.sim.nodes[0];
        const auto invite = host.invite;
        const auto old_pose = packet(host, PacketKind::pose, test.sim.now);
        auto stale = old_pose;
        stale.pose = test.sim.local.pose;
        stale.pose.root.position[0] = 9999;
        const auto stale_wire = encode_wire(stale);
        begin_host_world(host, test.city, test.sim.now);
        test.ready[0] = false;
        test.run(240);
        test.connected();
        for (const auto &node : test.sim.nodes)
            check(node->players_before_travel == count, "Map change lost the previous player count while loading");
        for (unsigned i = 1; i < count; ++i)
            check(test.loads[i] == 1 && test.queued[i] == test.city, "Guest did not queue the host map exactly once");
        test.current[0] = test.city;
        test.ready[0] = true;
        for (unsigned i = 1; i + 1 < count; ++i) test.finish(i);
        test.run(240); // One guest still loading, others can skate.
        test.connected();
        check(!host.travelling && !test.sim.nodes.back()->started_map,
              "Slow guest blocked the host or used an unloaded world");
        test.finish(count - 1);
        test.run(100);
        test.connected();
        test.sim.fresh(count);
        for (const auto &node : test.sim.nodes)
            check(!node->players_before_travel, "Previous player count survived arrival on the new map");
        check(host.invite == invite, "Host map switch changed the share code");
        // Same-map reload must preserve admission without an unnecessary guest load.
        const auto previous_loads = test.loads;
        begin_host_world(host, test.city, test.sim.now);
        test.ready[0] = false;
        test.run(240);
        test.connected();
        check(test.loads == previous_loads, "Same-map host reload reloaded guests unnecessarily");
        test.ready[0] = true;
        test.run(100);
        test.sim.fresh(count);
        // Returning to A cannot revive packets from the first A world.
        begin_host_world(host, test.beach, test.sim.now);
        test.ready[0] = false;
        test.run(30);
        test.current[0] = test.beach;
        test.ready[0] = true;
        for (unsigned i = 1; i < count; ++i) test.finish(i);
        test.run(100);
        test.connected();
        test.sim.fresh(count);
        for (unsigned i = 1; i < count; ++i)
            host.transport.send(test.sim.nodes[i]->transport.status().local_id, stale_wire, false, false, TrafficLane::gameplay);
        test.run(2);
        test.sim.fresh(count);
        check(host.world == 4, "World generation did not advance on every host load");
    }
    {
        TravelSimulation test(2);
        auto &host = *test.sim.nodes[0];
        begin_host_world(host, {}, test.sim.now); // Native load outside the menu.
        test.ready[0] = false;
        test.run(240);
        test.connected();
        check(test.loads[1] == 0, "Unknown host destination queued an invalid native load");
        test.current[0] = test.city;
        test.ready[0] = true;
        test.run(30);
        test.finish(1);
        test.run(100);
        test.sim.fresh(2);
    }
    {
        TravelSimulation test(2);
        auto &host = *test.sim.nodes[0];
        begin_host_world(host, test.city, test.sim.now);
        test.ready[0] = false;
        test.run(30);
        // The native host load failed and returned to its old map.
        test.ready[0] = true;
        test.run(10);
        check(host.world == 3 && host.map == map_hash(test.beach), "Failed host load did not publish a rollback");
        test.current[1] = test.city; // Finish the superseded guest request first.
        test.ready[1] = true;
        test.run(20);
        check(test.queued[1] == test.beach && test.loads[1] == 2,
              "New destination failed to replace a guest's in-flight load");
        test.finish(1);
        test.run(100);
        test.connected();
        test.sim.fresh(2);
    }
    {
        TravelSimulation test(3);
        auto &host = *test.sim.nodes[0];
        begin_host_world(host, test.city, test.sim.now);
        test.ready[0] = false;
        test.run(30);
        stop(*test.sim.nodes[2], "Cancelled during loading");
        test.current[0] = test.city;
        test.ready[0] = true;
        test.finish(1);
        test.run(100);
        check(player_count(host) == 2 && player_count(*test.sim.nodes[1]) == 2 &&
                  test.sim.nodes[2]->mode == Mode::off, "One cancelled guest disrupted the remaining room");
        test.sim.fresh(2);
        auto spoof = packet(*test.sim.nodes[1], PacketKind::world_state, test.sim.now);
        spoof.world = host.world + 1;
        spoof.destination = test.beach;
        spoof.map = map_hash(test.beach);
        test.sim.nodes[1]->transport.send(host.host_id, encode_wire(spoof), true, false);
        test.run(2);
        check(host.mode == Mode::host && host.world == 2 && host.map == map_hash(test.city),
              "Guest was able to redirect the host to another map");
    }
    std::cout << "Host travel: 2/8 players, retained membership/password/code, staggered loading, "
                 "same-map reload, A-B-A stale packets, poses/board/audio/cosmetics, native-load fallback, "
                 "failed-load rollback, superseded loads, cancellation and host-only authority passed.\n";
}
void session_controls_checks() {
    Simulation sim;
    for (unsigned i = 0; i < 4; ++i) sim.add();
    sim.run(80);
    auto &host = *sim.nodes[0];
    auto &guest = *sim.nodes[1];
    const auto roster = [&] {
        auto p = packet(host, PacketKind::roster, sim.now);
        p.capacity = host.capacity;
        p.object_placement = host.object_placement;
        p.members.push_back({p.source, host.epoch, "Host"});
        for (const auto &peer : host.peers) if (peer.handshaken) p.members.push_back(peer.member);
        // Everyone in one party led by the host, as a roster may list them.
        for (auto &m : p.members) {
            m.party = p.members.size() > 1 ? lobby_party : 0;
            m.party_leader = m.party && m.id == p.source;
        }
        return p;
    };
    const auto stale = roster();
    constexpr auto everyone = ObjectPlacement::everyone, host_only = ObjectPlacement::host_only;
    check(edit_object_placement(guest, "off").starts_with("Only the session host") &&
              guest.object_placement == everyone, "Guest changed object placement");
    (void)edit_object_placement(host, "off");
    sim.run(4);
    for (const auto &s : sim.nodes) check(s->object_placement == host_only, "Live placement lock was not delivered");
    check(object_placement_allowed(host.object_placement, true) &&
              !object_placement_allowed(guest.object_placement, false),
          "Host-only placement did not exempt the host alone");
    (void)edit_object_placement(host, "invalid");
    check(host.object_placement == host_only, "Invalid permission changed the policy");
    send_required(host, guest.transport.status().local_id, encode_wire(stale));
    sim.run(4);
    check(guest.object_placement == host_only, "Stale roster reenabled placement");
    sim.add(); sim.run(70);
    check(sim.nodes.back()->object_placement == host_only, "Late joiner missed the placement policy");
    auto bytes = encode(roster());
    check(decode(bytes) && decode(bytes)->object_placement == host_only, "Placement policy did not round trip");
    // Roster tail: tps, placement, forced layers, layer count (2 bytes), layer
    // modes, voice policy (5 bytes), voice range (2 bytes).
    const auto placement_at = bytes.size() - 2 - 5 - world_layers().size() - 2 - 2;
    check(!decode(std::span(bytes).first(placement_at)), "Missing permission byte accepted");
    bytes[placement_at] = 3;
    check(!decode(bytes), "Invalid permission byte accepted");
    auto forged = roster();
    forged.source = sim.nodes[2]->transport.status().local_id;
    forged.epoch = sim.nodes[2]->epoch;
    forged.object_placement = everyone;
    check(send_packet(*sim.nodes[2], guest.transport.status().local_id, forged, true, false),
          "Permission spoof fixture could not send");
    sim.run(3);
    check(guest.object_placement == host_only, "Guest spoof replaced host placement policy");
    (void)edit_object_placement(host, "on"); sim.run(4);
    for (const auto &s : sim.nodes) check(s->object_placement == everyone, "Placement enable was not delivered");
    check(edit_object_placement(guest, "next").starts_with("Only the session host") &&
              guest.object_placement == everyone, "Guest cycled object placement");
    for (const auto policy : {host_only, ObjectPlacement::nobody, everyone, host_only}) {
        (void)edit_object_placement(host, "next"); sim.run(4);
        for (const auto &s : sim.nodes)
            check(s->object_placement == policy, "Repeated placement cycle reused a stale value");
    }
    (void)edit_object_placement(host, "next");
    (void)edit_object_placement(host, "next");
    (void)edit_object_placement(host, "next");
    check(host.object_placement == host_only, "Back-to-back placement cycles did not use live state");
    (void)edit_object_placement(host, "on");
    const auto victim = sim.nodes.back()->transport.status().local_id;
    const auto epoch = sim.nodes.back()->epoch;
    const auto target = std::to_string(victim) + " " + std::to_string(epoch);
    check(kick_player(guest, target).starts_with("Only the session host"), "Guest could kick a player");
    (void)kick_player(host, std::to_string(host.host_id) + " " + std::to_string(host.epoch));
    check(host.mode == Mode::host, "Host kicked itself");
    (void)kick_player(host, std::to_string(victim) + " " + std::to_string(epoch + 1));
    check(find_peer(host, victim), "Stale kick removed a player with a different epoch");
    (void)edit_object_placement(host, "off"); sim.run(3);
    removed_object_owners.clear();
    check(kick_player(host, target).find("was kicked") != std::string::npos, "Host kick failed");
    sim.run(10);
    check(std::count(removed_object_owners.begin(), removed_object_owners.end(), std::pair{victim, epoch}) >= 4,
          "Kick did not clean the departing owner's objects on every remaining peer");
    check(sim.nodes.back()->mode == Mode::off && sim.nodes.back()->object_placement == everyone,
          "Kicked guest did not disconnect and restore offline placement");
    for (std::size_t i = 0; i + 1 < sim.nodes.size(); ++i) {
        const auto &s = *sim.nodes[i];
        check(!find_peer(*sim.nodes[i], victim), "Kicked player survived in the roster");
        check(std::none_of(s.transport.status().peers.begin(), s.transport.status().peers.end(),
                           [&](const auto &p) { return p.id == victim; }), "Kick retained a direct transport");
        check(s.mode != Mode::off && s.object_placement == host_only, "Kick changed another player's session");
    }
    publish(host);
    check(host.view.host_id == host.host_id && !host.view.local_name.empty() &&
              host.view.roster.front().epoch != 0, "Session view omitted player identity");
    std::cout << "Session controls: live policy, late join, malformed/stale/spoof rejection, host-only kick, epoch checks and peer cleanup passed.\n";
}
void guest_building_checks() {
    Simulation sim;
    for (unsigned i = 0; i < 3; ++i) sim.add();
    sim.run(80);
    auto &host = *sim.nodes[0];
    auto &builder = *sim.nodes[1];
    auto &viewer = *sim.nodes[2];
    const auto builder_id = builder.transport.status().local_id;
    const auto host_id = host.host_id;
    const auto seen = [&](Session &node, std::uint64_t owner) {
        return find_peer(node, owner)->objects.objects().size();
    };
    const auto place = [](Session &node, unsigned count) {
        std::vector<NetworkObject> layout;
        for (unsigned i = 0; i < count; ++i)
            layout.push_back({i + 1ULL, "own_bk_ramp", {static_cast<float>(i), 2, 5}, {0, 0, 0, 1}});
        node.local_objects.replace(layout);
    };
    place(builder, 1); sim.run(10);
    check(seen(viewer, builder_id) == 1, "Guest objects did not reach other guests while building was allowed");
    (void)edit_object_placement(host, "host"); sim.run(4);
    // A modified guest ignores its own placement lock and keeps publishing.
    place(builder, 3); sim.run(10);
    check(find_peer(host, builder_id)->objects.objects().size() == 3,
          "Host lost the guest's upload, so its revisions would desync on re-enable");
    check(seen(viewer, builder_id) == 1 && find_peer(host, builder_id)->shared.objects().size() == 1,
          "A guest bypassed disabled building and published objects");
    place(host, 2); sim.run(10);
    check(seen(viewer, host_id) == 2 && seen(builder, host_id) == 2, "Disabling guest building blocked the host");
    auto &late = sim.add(); sim.run(70);
    check(seen(late, builder_id) == 1, "A late joiner received objects placed while building was disabled");
    (void)edit_object_placement(host, "nobody"); sim.run(4);
    check(!simulated_placement_allowed, "Session-wide lock did not lock the host's own tools");
    place(builder, 5); sim.run(10);
    check(seen(viewer, builder_id) == 1, "A guest bypassed a session-wide placement lock");
    (void)edit_object_placement(host, "everyone"); sim.run(10);
    for (auto *node : {&viewer, &late})
        check(seen(*node, builder_id) == 5, "Re-enabling guest building did not publish the current layout");
    place(builder, 6); sim.run(10);
    check(seen(viewer, builder_id) == 6, "Guest edits stopped syncing after building was re-enabled");

    place(viewer, 2); sim.run(10);
    check(clear_guest_objects(viewer, {}).starts_with("Only the session host") && seen(builder, viewer.transport.status().local_id) == 2,
          "A guest deleted other players' objects");
    simulated_guest_wipes = 0;
    check(clear_guest_objects(host, {}) == "Deleted 8 guest objects.", "Host delete reported the wrong object count");
    sim.run(10);
    check(seen(viewer, builder_id) == 0 && seen(builder, viewer.transport.status().local_id) == 0 &&
              seen(late, builder_id) == 0, "Deleting guest objects did not remove them for everyone");
    check(seen(viewer, host_id) == 2, "Deleting guest objects removed the host's own objects");
    check(simulated_guest_wipes >= 3 && !builder.clear_pending && !viewer.clear_pending,
          "Guests were not told to delete their own session objects");
    // A modified guest ignores the wipe and re-sends (and edits) its old objects.
    std::vector<NetworkObject> stale;
    for (unsigned i = 0; i < 6; ++i) stale.push_back({i + 1ULL, "own_bk_ramp", {static_cast<float>(i), 9, 5}, {0, 0, 0, 1}});
    builder.local_objects.replace(stale); sim.run(10);
    check(seen(viewer, builder_id) == 0, "A guest restored objects the host deleted");
    stale.push_back({100, "own_bk_ramp", {40, 2, 5}, {0, 0, 0, 1}});
    builder.local_objects.replace(stale); sim.run(10);
    check(seen(viewer, builder_id) == 1, "New guest objects stopped syncing after a delete");
    const auto wipes = simulated_guest_wipes;
    auto &after = sim.add(); sim.run(70);
    check(simulated_guest_wipes == wipes && !after.clear_pending && after.object_clears == host.object_clears,
          "A player joining after a delete wiped their own objects");

    const auto late_id = late.transport.status().local_id;
    (void)kick_player(host, std::to_string(late_id) + " " + std::to_string(late.epoch));
    sim.run(6);
    check(late.mode == Mode::off, "Kicked guest stayed connected");
    // Rejoin with the same Steam identity and a fresh session epoch.
    late.mode = Mode::join;
    late.epoch += 1000;
    late.started_map = true;
    late.map = 42;
    late.host_id = host_id;
    late.password = password_key("test room", late.secret);
    late.transport.join(host_id);
    sim.run(60);
    check(late.mode == Mode::off && (!find_peer(host, late_id) || !find_peer(host, late_id)->handshaken),
          "A kicked player rejoined the session");
    check(player_count(host) == 4, "Rejecting a kicked player disturbed the other guests");
    stop(host, "Host restarted");
    check(host.banned.empty(), "Kick bans outlived the session");
    std::cout << "Guest building: host-enforced freeze, patched-guest rejection, host exemption, late join, re-enable, guest object deletion and "
                 "kick bans passed.\n";
}
void world_layer_sync_checks() {
    WorldLayersModel model;
    model.choices.front() = "on";
    const auto own = model.choices;
    auto host_choices = default_world_layers();
    host_choices.front() = "off";
    host_choices.back() = "on";
    WorldLayerOverride override;
    check(override.apply(model, true, host_choices) && model.controlled_by_host &&
              model.choices == host_choices, "Host layer override did not apply");
    host_choices.front() = "default";
    check(override.apply(model, true, host_choices) && override.local == own,
          "Repeated host snapshot replaced local layer preferences");
    auto invalid = host_choices;
    invalid.back() = "invalid";
    check(!override.apply(model, true, invalid) && model.choices == host_choices,
          "Invalid layer override partially changed the world");
    model.map = WorldMap::none; model.ready = false;
    check(override.apply(model, false, {}) && !model.controlled_by_host && model.choices == own &&
              !override.local, "Disabling sync during travel did not restore local choices");
    check(unpack_world_layers(pack_world_layers(host_choices)) == host_choices,
          "World layer modes did not round trip");
    Simulation sim;
    for (unsigned i = 0; i < 3; ++i) sim.add();
    sim.run(80);
    auto &host = *sim.nodes[0]; auto &guest = *sim.nodes[1];
    const auto roster = [&] {
        auto p = packet(host, PacketKind::roster, sim.now);
        p.capacity = host.capacity; p.force_world_layers = host.force_world_layers;
        p.layers = pack_world_layers(host.layers);
        p.members.push_back({p.source, host.epoch, "Host"});
        for (const auto &peer : host.peers) if (peer.handshaken) p.members.push_back(peer.member);
        // Everyone in one party led by the host, as a roster may list them.
        for (auto &m : p.members) {
            m.party = p.members.size() > 1 ? lobby_party : 0;
            m.party_leader = m.party && m.id == p.source;
        }
        return p;
    };
    const auto stale = roster();
    simulated_host_layers.choices = host_choices;
    check(edit_world_layer_sync(guest, "on").starts_with("Only the session host") && !guest.force_world_layers,
          "Guest could force world layer sync");
    (void)edit_world_layer_sync(host, "on"); sim.run(5);
    check(guest.force_world_layers && guest.layers == host_choices, "Host layers did not synchronize");
    (void)edit_world_layer_sync(host, "invalid");
    check(host.force_world_layers, "Invalid toggle changed world layer policy");
    send_required(host, guest.transport.status().local_id, encode_wire(stale)); sim.run(4);
    check(guest.force_world_layers && guest.layers == host_choices, "Stale roster changed layer policy");
    simulated_host_layers.choices.front() = "off";
    sim.run(4);
    check(guest.layers == simulated_host_layers.choices, "Live layer changes did not propagate");
    sim.add(); sim.run(70);
    check(sim.nodes.back()->force_world_layers && sim.nodes.back()->layers == host.layers,
          "Late joiner missed forced world layers");
    auto bytes = encode(roster());
    check(decode(bytes) && decode(bytes)->force_world_layers &&
              unpack_world_layers(decode(bytes)->layers) == host.layers, "Roster lost world layer settings");
    // The voice policy (allowed byte, 4-byte revision), voice range (2 bytes) and the guest
    // noclip / No Bail byte follow the layer modes, then what a dedicated server adds, here
    // none: polls (1 byte), custom votes (1) and an announcement (4).
    const auto layers_end = bytes.size() - 5 - 2 - 1 - 6;
    for (std::size_t n = layers_end - world_layers().size() - 1; n < bytes.size(); ++n)
        check(!decode(std::span(bytes).first(n)), "Truncated world layer settings accepted");
    auto malformed = bytes; malformed[layers_end - 1] = 3;
    check(!decode(malformed), "Invalid layer mode accepted");
    malformed = bytes; malformed[layers_end - world_layers().size() - 1] = 2;
    check(!decode(malformed), "Invalid force-sync flag accepted");
    auto forged = roster();
    forged.source = sim.nodes[2]->transport.status().local_id; forged.epoch = sim.nodes[2]->epoch;
    forged.force_world_layers = false;
    check(send_packet(*sim.nodes[2], guest.transport.status().local_id, forged, true, false),
          "World layer spoof fixture failed to send");
    sim.run(4);
    check(guest.force_world_layers, "Guest disabled host's forced world layers");
    (void)edit_world_layer_sync(host, "off"); sim.run(5);
    for (const auto &s : sim.nodes) check(!s->force_world_layers, "World layer unlock did not propagate");
    check(edit_world_layer_sync(guest, "toggle").starts_with("Only the session host") &&
              !guest.force_world_layers, "Guest toggled world layer sync");
    for (const bool forced : {true, false, true, false}) {
        (void)edit_world_layer_sync(host, "toggle"); sim.run(5);
        for (const auto &s : sim.nodes)
            check(s->force_world_layers == forced, "Repeated world-layer toggle reused a stale value");
    }
    (void)edit_world_layer_sync(host, "toggle");
    (void)edit_world_layer_sync(host, "toggle");
    check(!host.force_world_layers, "Back-to-back world-layer toggles did not use live state");
    (void)edit_world_layer_sync(host, "on"); sim.run(4);
    stop(guest, "Leave layer session");
    check(!guest.force_world_layers, "Disconnected guest kept layer lock");
    TravelSimulation travel(2);
    auto &travelling_host = *travel.sim.nodes[0];
    (void)edit_object_placement(travelling_host, "off");
    (void)edit_world_layer_sync(travelling_host, "on"); travel.run(4);
    begin_host_world(travelling_host, travel.city, travel.sim.now);
    travel.ready[0] = false; travel.run(5);
    simulated_host_layers.choices.back() = "off";
    travel.current[0] = travel.city; travel.ready[0] = true; travel.run(8);
    travel.finish(1); travel.run(12);
    travel.connected();
    check(travel.sim.nodes[1]->object_placement == ObjectPlacement::host_only && travel.sim.nodes[1]->force_world_layers &&
              travel.sim.nodes[1]->layers == simulated_host_layers.choices,
          "Map travel lost host controls or world layer changes");
    simulated_host_layers = {};
    std::cout << "World layers: live host sync, local preference restoration, late joins, stale/spoof rejection and bounded modes passed.\n";
}
void distance_settings_checks() {
    Simulation sim;
    sim.positions = {0, 25, 100, 250, 500, 750, 1000, 1250};
    for (unsigned i = 0; i < 7; ++i) sim.add();
    sim.run(80);
    auto &host = *sim.nodes[0];
    const auto host_roster = [&] {
        auto p = packet(host, PacketKind::roster, sim.now);
        p.distances = host.distances; p.capacity = host.capacity;
        p.members.push_back({p.source, host.epoch, "Host"});
        for (const auto &peer : host.peers) if (peer.handshaken) p.members.push_back(peer.member);
        // Everyone in one party led by the host, as a roster may list them.
        for (auto &m : p.members) {
            m.party = p.members.size() > 1 ? lobby_party : 0;
            m.party_leader = m.party && m.id == p.source;
        }
        return p;
    };
    auto stale = host_roster();
    const auto message = edit_distances(host, "15 20 70 80");
    const MultiplayerDistances custom{15, 20, 70, 80};
    check(message.starts_with("TPS distances applied") && host.distances == custom, "Host edit did not apply");
    sim.run(4);
    for (const auto &s : sim.nodes) check(s->distances == custom, "Host edit did not synchronize to a guest");
    auto *medium = find_peer(*sim.nodes[1], host.host_id);
    auto *distant = find_peer(*sim.nodes[2], host.host_id);
    const auto before_medium = medium->pose_count, before_distant = distant->pose_count;
    sim.run(40);
    check(medium->pose_count - before_medium >= 19 && medium->pose_count - before_medium <= 21 &&
          distant->pose_count - before_distant >= 9 && distant->pose_count - before_distant <= 11,
          "New policy did not change actual host delivery rates");
    const auto nearby_id = sim.nodes[2]->transport.status().local_id;
    auto *guest_stream = find_peer(*sim.nodes[1], nearby_id);
    check(guest_stream->received_pose_interval == 100000, "New policy did not change guest-to-guest delivery");
    for (const auto *invalid : {"", "10 20 30", "10 20 30 40 extra", "-1 20 30 40", "20 20 30 40",
                               "10 40 30 50", "10 20 40 40", "10 20 30 10001", "0 2147483648 30 40", "1.5 20 30 40"}) {
        (void)edit_distances(host, invalid);
        check(host.distances == custom, "Invalid host edit changed the policy");
    }
    check(edit_distances(*sim.nodes[1], "1 2 3 4").starts_with("Only the lobby host") &&
          sim.nodes[1]->distances == custom, "Guest could edit its lobby policy");
    send_required(host, sim.nodes[1]->transport.status().local_id, encode_wire(stale));
    sim.run(4);
    check(sim.nodes[1]->distances == custom, "Old reliable roster rolled back the policy");
    sim.add(); sim.run(70);
    check(sim.nodes.back()->distances == custom, "Late joiner missed host policy");
    const auto fresh = host_roster();
    const auto bytes = encode(fresh);
    const auto decoded = decode(bytes);
    check(decoded && decoded->distances == custom, "Distance policy lost values in the codec");
    for (std::size_t n = bytes.size() - 8; n < bytes.size(); ++n)
        check(!decode(std::span(bytes).first(n)), "Truncated roster policy accepted");
    // The tick rate sits before placement, the forced flag, the layers and the voice policy.
    auto malformed = bytes; malformed[bytes.size() - 5 - world_layers().size() - 3] = 255;
    check(!decode(malformed), "Out-of-range wire policy accepted");
    auto invalid_roster = fresh; invalid_roster.distances = {20, 10, 30, 40};
    bool rejected{}; try { (void)encode(invalid_roster); } catch (...) { rejected = true; }
    check(rejected, "Encoder accepted invalid distance order");
    // An admitted direct peer still cannot publish the host's policy.
    auto forged = fresh;
    forged.source = sim.nodes[2]->transport.status().local_id; forged.epoch = sim.nodes[2]->epoch;
    forged.distances = {1, 2, 3, 4};
    check(send_packet(*sim.nodes[2], sim.nodes[1]->transport.status().local_id, forged, true, false),
          "Spoof fixture did not reach a direct path");
    sim.run(3);
    check(sim.nodes[1]->mode == Mode::join && sim.nodes[1]->distances == custom,
          "A direct guest replaced host distance settings");
    // Increasing the radii must immediately clear previous low-rate hysteresis.
    (void)edit_distances(host, "2000 2100 3000 3100"); sim.run(6);
    for (const auto &s : sim.nodes) check(s->distances == host.distances, "Larger distances did not propagate");
    check(find_peer(*sim.nodes[1], host.host_id)->received_pose_interval == 50000,
          "Increased distances retained the previous slow band");
    (void)edit_distances(host, "50 60 150 170"); sim.run(5);
    check(host.distances == MultiplayerDistances{} && sim.nodes.back()->distances == MultiplayerDistances{},
          "Default values did not restore across the lobby");
    // Settings remain part of the room across native map teardown and late loads.
    TravelSimulation travel(2);
    auto &owner = *travel.sim.nodes[0];
    (void)edit_distances(owner, "15 20 70 80"); travel.run(4);
    begin_host_world(owner, travel.city, travel.sim.now);
    travel.ready[0] = false; travel.run(5);
    (void)edit_distances(owner, "30 40 90 110"); // Applied when gameplay is ready again.
    travel.current[0] = travel.city; travel.ready[0] = true; travel.run(8);
    travel.finish(1); travel.run(12);
    travel.connected();
    check(owner.distances == MultiplayerDistances{30, 40, 90, 110} &&
          travel.sim.nodes[1]->distances == owner.distances, "Map travel lost updated host settings");
    stop(*travel.sim.nodes[1], "Disconnect settings check");
    check(travel.sim.nodes[1]->distances == MultiplayerDistances{}, "Disconnected guest retained the old lobby policy");
    std::cout << "Host distance settings: eight-player sync, live host/direct rates, late joins, reset, stale/spoof rejection, invalid inputs, and map travel passed.\n";
}
void distance_mesh_checks() {
    Simulation sim;
    sim.positions = {0, 250, 251, 500, 750, 1000, 1250, 1500};
    for (unsigned i = 0; i < 8; ++i) sim.add();
    sim.run(90);
    sim.fresh(8);
    const auto measure = [&] {
        std::array<std::array<std::uint64_t, 8>, 8> counts{};
        for (unsigned i = 0; i < 8; ++i)
            for (unsigned j = 0; j < 8; ++j)
                if (i != j) counts[i][j] = find_peer(*sim.nodes[i], sim.nodes[j]->transport.status().local_id)->pose_count;
        sim.run(80);
        for (unsigned i = 0; i < 8; ++i)
            for (unsigned j = 0; j < 8; ++j) {
                if (i == j) continue;
                auto *peer = find_peer(*sim.nodes[i], sim.nodes[j]->transport.status().local_id);
                const bool nearby = i == 0 || std::abs(sim.positions[i] - sim.positions[j]) < 50;
                const auto received = peer->pose_count - counts[i][j];
                check(received >= (nearby ? 78U : 18U) && received <= (nearby ? 82U : 22U),
                      "Distance policy rate differs on direct/forwarded/upstream path");
            }
        sim.fresh(8);
    };
    measure();
    const auto a = sim.nodes[1]->transport.status().local_id, b = sim.nodes[2]->transport.status().local_id;
    SimulatedNetwork::blocked.insert(SimulatedNetwork::pair(a, b));
    sim.nodes[1]->transport.disconnect(b, "Force nearby relay with distant host");
    sim.run(80);
    measure();
    SimulatedNetwork::blocked.clear();
    sim.positions[2] = 350; // The nearby pair moves to the 10 TPS band.
    sim.run(90);
    auto *peer = find_peer(*sim.nodes[1], b); const auto before = peer->pose_count;
    sim.run(80);
    check(peer->pose_count - before >= 38 && peer->pose_count - before <= 42, "Middle band is not 10 TPS");
    sim.positions[2] = 251;
    sim.run(90);
    measure();
    SimulatedNetwork::lose_unreliable = true;
    sim.run(80);
    sim.fresh(8);
    SimulatedNetwork::lose_unreliable = false;
    std::cout << "Eight-player distance delivery: 20/10/5 TPS, full upstream, nearby relay through a distant host, approach recovery and loss passed.\n";
}
void mesh_checks() {
    Packet report;
    report.kind = PacketKind::routes;
    report.session = 1;
    report.epoch = 2;
    report.map = 42;
    report.members = {{76561198000000321ULL, 9, {}}};
    const auto encoded = encode(report);
    check(decode(encoded)->members == report.members, "Route report codec changed membership");
    for (std::size_t n = 0; n < encoded.size(); ++n)
        check(!decode(std::span(encoded.data(), n)), "Truncated route report accepted");
    auto duplicate = report;
    duplicate.members.push_back(report.members.front());
    check(!valid_routes(duplicate.members), "Duplicate route identity accepted");
    Simulation sim;
    for (unsigned i = 0; i < 5; ++i) {
        sim.add();
        sim.run(70);
        sim.fresh(i + 1);
    }
    auto &host = *sim.nodes.front();
    auto bytes = host.transport.status().sent_bytes;
    sim.run(40);
    sim.fresh(5);
    const auto direct_bytes = host.transport.status().sent_bytes - bytes;
    for (std::size_t i = 1; i < 5; ++i)
        for (std::size_t j = 1; j < 5; ++j)
            if (i != j)
                check(find_peer(*sim.nodes[i], sim.nodes[j]->transport.status().local_id)->direct_ready,
                      "Guest pair failed to establish direct Steam route");
    // Expiring reports must restore every relay stream even while physical links remain up.
    SimulatedNetwork::lose_reports = true;
    sim.run(40);
    bytes = host.transport.status().sent_bytes;
    sim.run(40);
    const auto relay_bytes = host.transport.status().sent_bytes - bytes;
    sim.fresh(5);
    check(direct_bytes * 2 < relay_bytes, "Host upload did not fall substantially with direct routes");
    SimulatedNetwork::lose_reports = false;
    std::cout << "Five players: host bytes over two seconds, direct=" << direct_bytes
              << ", forced relay=" << relay_bytes << "\n";
    const auto a = sim.nodes[1]->transport.status().local_id, b = sim.nodes[2]->transport.status().local_id;
    SimulatedNetwork::blocked.insert(SimulatedNetwork::pair(a, b));
    sim.nodes[1]->transport.disconnect(b, "Simulated route loss");
    sim.run(50);
    sim.fresh(5);
    check(!find_peer(*sim.nodes[1], b)->direct_ready, "Broken direct route still active");
    const auto *destination = find_peer(host, a);
    const auto *source = find_peer(host, b);
    check(needs_relay(destination->direct_routes, destination->route_reported, source->member, sim.now),
          "Lost route did not restore host forwarding");
    SimulatedNetwork::blocked.clear();
    sim.run(90);
    sim.fresh(5);
    check(find_peer(*sim.nodes[1], b)->direct_ready, "Direct path did not recover");
    SimulatedNetwork::lose_unreliable = true;
    sim.run(100);
    sim.fresh(5);
    SimulatedNetwork::lose_unreliable = false;
    // Late joins up to the supported maximum.
    for (unsigned i = 5; i < 8; ++i) {
        sim.add();
        sim.run(70);
        sim.fresh(i + 1);
    }
    // A direct guest cannot impersonate the host or another roster member.
    auto forged = packet(*sim.nodes[2], PacketKind::pose, sim.now);
    forged.source = host.host_id;
    send_packet(*sim.nodes[2], sim.nodes[1]->transport.status().local_id, forged, false, false);
    sim.run(70);
    sim.fresh(8);
    check(sim.nodes[1]->mode == Mode::join, "Invalid direct packet ended the host session");
    // A limited-upload guest reduces optional fan-out; receivers restore relay.
    const auto limited_id = sim.nodes[1]->transport.status().local_id;
    SimulatedNetwork::queues[limited_id] = 90000;
    sim.run(180);
    sim.fresh(8);
    check(sim.nodes[1]->direct_upload.limit == 0, "Congested guest did not reduce direct uploads");
    const auto *limited = find_peer(host, limited_id);
    for (unsigned i = 2; i < 8; ++i) {
        const auto *target = find_peer(host, sim.nodes[i]->transport.status().local_id);
        check(needs_relay(target->direct_routes, target->route_reported, limited->member, sim.now),
              "Paused direct uploads did not restore relay");
    }
    SimulatedNetwork::queues.clear();
    sim.run(900);
    sim.fresh(8);
    check(sim.nodes[1]->direct_upload.limit >= 6 && sim.nodes[1]->direct_upload.limit < max_remote_players - 1,
          "Direct uploads did not recover gradually");
    // A guest reconnect uses a new epoch; old direct routes cannot suppress its data.
    auto &guest = *sim.nodes[3];
    const auto id = guest.transport.status().local_id;
    stop(guest, "Test departure");
    sim.run(10);
    check(!find_peer(host, id), "Departed player retained by host");
    guest.mode = Mode::join;
    guest.started_map = true; // The simulation reconnects while its local map remains loaded.
    guest.secret = 73;
    guest.epoch = 900;
    guest.map = 42;
    guest.host_id = host.host_id;
    guest.password = password_key("test room", 73);
    guest.transport.join(host.host_id);
    auto cosmetics = packet(guest, PacketKind::cosmetics, sim.now);
    cosmetics.appearance = {{skater_recipe_key, 2, {}, {{1, "Rejoined outfit", {}}}},
                            {board_recipe_key, 1, {}, {{2, "Deck", {}}}}};
    guest.cosmetic_packet = encode_wire(cosmetics);
    sim.run(100);
    sim.fresh(8);
    // Password admission is still exclusively controlled by the host.
    stop(*sim.nodes.back(), "Make room");
    sim.run(10);
    auto &wrong = sim.add(false);
    sim.run(30);
    check(wrong.mode == Mode::off, "Wrong password entered mesh");
    SteamTransport outsider;
    outsider.open();
    const Member victim{sim.nodes[1]->transport.status().local_id, 101, {}};
    outsider.allow_peers(std::span(&victim, 1));
    check(!outsider.connect_peer(victim.id), "Unknown identity connected to an admitted guest");
    stop(host, "Host departure");
    sim.run(5);
    for (const auto &s : sim.nodes)
        check(s->mode == Mode::off, "Guest remained after host departure");
}
void random_park_sync_checks() {
    std::mt19937 generator{7821};
    std::vector<std::pair<std::uint64_t, ParkChoices>> received;
    simulated_park_receives = &received;
    simulated_parks.choices = random_park_choices(generator);
    Simulation sim;
    for (unsigned i = 0; i < 3; ++i) sim.add();
    sim.run(60); sim.fresh(3);
    const auto all_received = [&] {
        return !received.empty() && std::all_of(received.begin(), received.end(), [](const auto& entry) {
            return entry.second == simulated_parks.choices;
        });
    };
    const auto received_by = [&](const Session& node) {
        return std::any_of(received.begin(), received.end(), [&](const auto& entry) {
            return entry.first == node.transport.status().local_id && entry.second == simulated_parks.choices;
        });
    };
    check(received_by(*sim.nodes[1]) && received_by(*sim.nodes[2]) && all_received(),
          "Guests did not receive the host's initial random park choices");
    received.clear();
    simulated_parks.choices = random_park_choices(generator);
    sim.run(12); sim.fresh(3);
    check(received_by(*sim.nodes[1]) && received_by(*sim.nodes[2]) && all_received(),
          "A new host roll did not reach existing guests intact");
    received.clear();
    sim.add(); sim.run(30); sim.fresh(4);
    check(received_by(*sim.nodes.back()) && all_received(),
          "A late joiner did not receive the host's current random parks");

    auto& host = *sim.nodes[0];
    auto& sender = *sim.nodes[2];
    auto forged = packet(host, PacketKind::roster, sim.now);
    forged.parks = random_park_choices(generator);
    check(forged.parks != simulated_parks.choices, "Spoof fixture must use different park choices");
    forged.source = sender.transport.status().local_id;
    forged.epoch = sender.epoch;
    for (const auto& node : sim.nodes)
        forged.members.push_back({node->transport.status().local_id, node->epoch, "Player"});
    received.clear();
    check(send_packet(sender, sim.nodes[1]->transport.status().local_id, forged, true, false), "Guest park spoof fixture failed to send");
    sim.run(2); sim.fresh(4);
    check(std::all_of(received.begin(), received.end(), [&](const auto& entry) { return entry.second == simulated_parks.choices; }) &&
          host.parks == simulated_parks.choices, "A guest's forged roster replaced the host's park choices");
    simulated_park_receives = nullptr;
    simulated_parks = {};
    std::cout << "Random parks: host rolls, current guests, late join and guest spoof rejection passed.\n";
}
// Typing dots: the host relays an on notice, an off notice clears it, and a missed off expires.
void typing_checks() {
    Simulation sim;
    for (unsigned i = 0; i < 3; ++i) sim.add();
    sim.run(60); sim.fresh(3);
    auto &host = *sim.nodes[0], &first = *sim.nodes[1], &second = *sim.nodes[2];
    const auto id = [](const Session &s) { return s.transport.status().local_id; };
    const auto until = [](Session &s, std::uint64_t who) {
        const auto *peer = find_peer(s, who);
        return peer ? peer->typing_until : 0;
    };
    send_typing(first, true);
    sim.run(4);
    check(until(host, id(first)) > sim.now && until(second, id(first)) > sim.now && first.local_typing_until != 0,
          "A guest's typing notice did not reach the host and the other guest");
    check(until(first, id(host)) == 0 && second.local_typing_until == 0, "A typing notice was applied to the wrong player");
    check(std::none_of(host.chat.begin(), host.chat.end(), [](const auto &line) { return line.text == "." || line.text == "..."; }) &&
              std::none_of(second.chat.begin(), second.chat.end(), [](const auto &line) { return line.text == "." || line.text == "..."; }),
          "A typing notice was written into chat");
    send_typing(first, false);
    sim.run(4);
    check(until(host, id(first)) == 0 && until(second, id(first)) == 0 && first.local_typing_until == 0,
          "Stopping typing left the dots up");
    // A stop with no dots up is not passed on: the other guest would lose this marker if it were.
    find_peer(second, id(first))->typing_until = sim.now + typing_hold_us;
    send_typing(first, false);
    sim.run(4);
    check(until(second, id(first)) != 0, "A stop notice with no dots up was relayed");
    find_peer(second, id(first))->typing_until = 0;
    send_typing(host, true);
    sim.run(4);
    check(until(first, id(host)) > sim.now && until(second, id(host)) > sim.now && host.local_typing_until != 0,
          "The host's typing notice did not reach both guests");
    send_typing(host, false);
    sim.run(2);
    check(until(first, id(host)) == 0 && until(second, id(host)) == 0 && host.local_typing_until == 0,
          "The host stopping left the dots up");
    send_typing(first, true);
    sim.run(4);
    const auto held = until(second, id(first));
    check(held > sim.now, "Typing did not start again");
    sim.run(static_cast<unsigned>(typing_hold_us / network_tick_us) + 8);
    check(until(second, id(first)) < sim.now && until(host, id(first)) < sim.now && until(second, id(first)) != 0,
          "A missed stop notice left the dots up, or cleared the deadline");
    std::cout << "Typing notices: relay, stop and expiry passed.\n";
}

// A plugin's "/" command (reskate.chat.command): offered in the "/" list, kept on this PC when
// typed, and never one of the session's own.
void plugin_chat_command_checks() {
    Simulation sim;
    for (unsigned i = 0; i < 2; ++i) sim.add();
    sim.run(60); sim.fresh(2);
    auto &first = *sim.nodes[1];
    set_plugin_chat_commands({{"posebox", "emote", "<name|off>", "Play an emote"}, {"rogue", "party", "", "Not the chat's"}});
    const auto list = chat_commands(first);
    check(std::any_of(list.begin(), list.end(), [](const auto &c) {
              return c.name == "/emote" && c.usage == "/emote <name|off>" && c.description == "Play an emote (posebox)";
          }),
          "A plugin's command is not in the \"/\" list");
    check(queue_plugin_chat_command(first, "emote", "  floss now  "), "A plugin's command was not kept");
    check(!queue_plugin_chat_command(first, "party", "list"), "A plugin took the chat's own /party");
    check(!queue_plugin_chat_command(first, "dance", ""), "A command no plugin has was kept");
    const auto calls = take_plugin_chat_commands();
    check(calls.size() == 1 && calls[0].name == "emote" && calls[0].arguments == "floss now", "The typed command did not come through trimmed");
    check(take_plugin_chat_commands().empty(), "A typed command came through twice");
    for (int i = 0; i < 40; ++i) (void)queue_plugin_chat_command(first, "emote", "x");
    check(take_plugin_chat_commands().size() == 32, "Typed commands piled up past 32");
    set_plugin_chat_commands({});
    check(!queue_plugin_chat_command(first, "emote", ""), "A command was kept after its plugin let it go");
    std::cout << "Plugin chat commands: listed, kept here and refused for the chat's own passed.\n";
}

// Ignoring a player (/ignore): their chat lines and typing dots stop on the PC that ignores them
// only, their voice is muted there, they show as ignored in its roster, and /unignore by a name
// start brings them back.
void ignore_checks() {
    Simulation sim;
    for (unsigned i = 0; i < 3; ++i) sim.add();
    sim.run(60); sim.fresh(3);
    auto &host = *sim.nodes[0], &first = *sim.nodes[1], &second = *sim.nodes[2];
    const auto id = [](const Session &s) { return s.transport.status().local_id; };
    const auto heard = [](const Session &s, std::string_view text) {
        return std::any_of(s.chat.begin(), s.chat.end(), [&](const auto &line) { return line.text == text; });
    };
    const auto name = peer_name(second, *find_peer(second, id(first)));
    check(ignore_command(second, "ignore", "") == "/ignore <player>", "/ignore without a player did not say how");
    const auto said = ignore_command(second, "ignore", std::to_string(id(first)));
    check(ignored(second, id(first)) && said.starts_with("You ignore " + name), "/ignore by SteamID64 did not ignore the player");
    check(ignore_command(second, "ignore", name).find("already") != std::string::npos, "Ignoring twice was not noticed");
    check(!ignored(host, id(first)), "Ignoring a player changed another PC");
    check(send_chat(first, "can you see this").empty(), "The ignored player's chat was refused");
    sim.run(20);
    check(heard(host, "can you see this") && !heard(second, "can you see this"), "An ignored player's chat line showed, or was lost for others");
    send_typing(first, true);
    sim.run(4);
    check(find_peer(host, id(first))->typing_until > sim.now && find_peer(second, id(first))->typing_until == 0,
          "An ignored player's typing dots showed, or stopped for others");
    send_typing(first, false);
    publish(second);
    const auto roster = second.view.roster;
    const auto row = std::find_if(roster.begin(), roster.end(), [&](const auto &p) { return p.id == id(first); });
    check(row != roster.end() && row->ignored, "The roster does not show the player as ignored");
    check(second.view.ignored.size() == 1 && second.view.ignored[0].id == id(first) && second.view.ignored[0].name == name,
          "The menus' ignored list does not have the player and their name");
    check(ignore_command(second, "ignored", "").find(name) != std::string::npos, "/ignored does not list the player");
    check(ignore_command(second, "unignore", "zz-nobody").starts_with("You don't ignore"), "/unignore matched nobody's name");
    check(ignore_command(second, "unignore", name).starts_with("You no longer ignore") && !ignored(second, id(first)),
          "/unignore by name did not stop ignoring");
    check(send_chat(first, "and now").empty(), "The player's chat was refused");
    sim.run(20);
    check(heard(second, "and now"), "A player no longer ignored is still not heard");
    std::cout << "Ignoring: chat, typing, roster and unignore on one PC only passed.\n";
}

void cosmetic_streaming_checks() {
    cosmetic_cache::simulated_cc_settings = {};
    cosmetic_cache::simulated_cached_items.clear();
    cosmetic_cache::simulated_cached_mods.clear();
    live_cosmetics::simulated_installed_items.clear();
    live_cosmetics::simulated_streamed_items.clear();
    live_cosmetics::simulated_mount_requests.clear();
    live_cosmetics::simulated_blobs.clear();
    item_origins::simulated_game_items.clear();

    const auto id = [](const Session &s) { return s.transport.status().local_id; };

    // 1. Mixed-version capability negotiation: an older peer without cosmetic_transfer_capable
    //    must decode cleanly and never be sent PacketKind::cosmetic_transfer (kind 39).
    {
        Packet legacy_cos;
        legacy_cos.kind = PacketKind::cosmetics;
        legacy_cos.session = 0x1122334455667788ULL;
        legacy_cos.map = 1;
        legacy_cos.epoch = 1;
        legacy_cos.source = 76561198000000002ULL;
        legacy_cos.appearance = {{skater_recipe_key, 2, {}, {{1, "Outfit", {}}}},
                                 {board_recipe_key, 1, {}, {{2, "Deck", {}}}}};
        legacy_cos.cosmetic_transfer_capable = false;
        const auto wire_legacy = encode(legacy_cos);
        const auto decoded_legacy = decode(wire_legacy);
        check(decoded_legacy && !decoded_legacy->cosmetic_transfer_capable,
              "Legacy cosmetics packet unexpectedly advertised cosmetic_transfer_capable");

        Packet modern_cos = legacy_cos;
        modern_cos.cosmetic_transfer_capable = true;
        const auto wire_modern = encode(modern_cos);
        const auto decoded_modern = decode(wire_modern);
        check(decoded_modern && decoded_modern->cosmetic_transfer_capable,
              "Modern cosmetics packet lost cosmetic_transfer_capable");
    }

    // 2. Real mesh test: mixed-version peer capability tracking, bidirectional cancel isolation,
    //    eligibility enforcement, and separate packet budgets.
    {
        Simulation sim;
        for (unsigned i = 0; i < 3; ++i) sim.add();
        sim.run(60);
        sim.fresh(3);
        auto &host = *sim.nodes[0], &modern = *sim.nodes[1], &legacy = *sim.nodes[2];
        auto *p_modern = find_peer(host, id(modern));
        auto *p_legacy = find_peer(host, id(legacy));
        check(p_modern && p_legacy && p_modern->handshaken && p_legacy->handshaken,
              "Cosmetic mesh peers did not handshake");

        const Appearance app{{skater_recipe_key, 2, {}, {{1, "own_custom_hat", {}}}},
                             {board_recipe_key, 1, {}, {{2, "Deck", {}}}}};
        Packet p_mod = packet(modern, PacketKind::cosmetics, sim.now);
        p_mod.appearance = app;
        p_mod.cosmetic_transfer_capable = true;
        Packet p_leg = packet(legacy, PacketKind::cosmetics, sim.now);
        p_leg.appearance = app;
        p_leg.cosmetic_transfer_capable = false;
        accept_data(*p_modern, p_mod, sim.now);
        accept_data(*p_legacy, p_leg, sim.now);
        check(p_modern->cosmetic_transfer_capable && !p_legacy->cosmetic_transfer_capable,
              "Peer capability flags did not match received cosmetics packets");

        cosmetic_cache::simulated_cc_settings.enabled = true;
        cosmetic_cache::simulated_cc_settings.friends_only = false;

        // Bidirectional cancel isolation: matching transfer_id=1 in both directions.
        p_modern->cosmetic_dl = {};
        p_modern->cosmetic_dl.active = true;
        p_modern->cosmetic_dl.id = 1;
        p_modern->cosmetic_dl.item_lower = "own_custom_hat";
        p_modern->cosmetic_dl.last_activity_us = sim.now;
        host.cosmetic_ul = {};
        host.cosmetic_ul.active = true;
        host.cosmetic_ul.target = id(modern);
        host.cosmetic_ul.id = 1;
        host.cosmetic_ul.item_lower = "own_custom_shirt";
        host.cosmetic_ul.last_activity_us = sim.now;

        // Downloader cancel (offset=0) from modern -> host must cancel host.cosmetic_ul ONLY.
        Packet cancel_ul = packet(modern, PacketKind::cosmetic_transfer, sim.now);
        cancel_ul.transfer_target = id(host);
        cancel_ul.transfer_id = 1;
        cancel_ul.transfer_op = 4;
        cancel_ul.transfer_offset = 0;
        send_packet(modern, id(host), cancel_ul, true, false);
        sim.run(2);
        check(!host.cosmetic_ul.active && p_modern->cosmetic_dl.active,
              "Downloader cancel (offset=0) cleared opposite-direction download");

        // Uploader cancel (offset=1) from modern -> host must cancel p_modern->cosmetic_dl ONLY.
        host.cosmetic_ul.active = true;
        host.cosmetic_ul.target = id(modern);
        host.cosmetic_ul.id = 1;
        Packet cancel_dl = cancel_ul;
        cancel_dl.transfer_offset = 1;
        send_packet(modern, id(host), cancel_dl, true, false);
        sim.run(2);
        check(!p_modern->cosmetic_dl.active && host.cosmetic_ul.active,
              "Uploader cancel (offset=1) cleared opposite-direction upload");

        // Ordinary packet budget remains enforced separately from cosmetic_budget.
        ReceiveBudget test_budget;
        CosmeticReceiveBudget test_cos_budget;
        bool ordinary_ok = true;
        for (int i = 0; i < 400; ++i)
            ordinary_ok &= test_budget.accept(1000000ULL, 16384, 1);
        check(!ordinary_ok && test_cos_budget.accept(1000000ULL, 16384),
              "Packet budget did not enforce limits separately");

        // Eligibility check: non-friend peer under friends_only must be ineligible.
        cosmetic_cache::simulated_cc_settings.friends_only = true;
        check(!cosmetic_peer_eligible(host, *p_modern, true, true),
              "Non-friend peer was considered eligible under friends_only");
        cosmetic_cache::simulated_cc_settings = {};
    }
    std::cout << "Cosmetic streaming protocol, directional cancel, eligibility and budget checks passed.\n";
}
} // namespace
} // namespace dingosdk::multiplayer
int main(int argc, char **argv) {
    try {
        // A small stand-in for the catalog read from the level data at startup.
        dingosdk::install_world_layer_catalog({
            {{"Levels/Game/BAM_LevelRoot/Root", dingosdk::WorldMap::bam, -1, true},
             {"Levels/Game/BAM_LevelRoot/TOD_1_Morning", dingosdk::WorldMap::bam, 0, false},
             {"Levels/Game/BAM_LevelRoot/Season_01", dingosdk::WorldMap::bam, 0, false}},
            {0},
            {{"bam_root", "Root", "", dingosdk::WorldMap::bam, 0, 0, "World"},
             {"bam_tod_1_morning", "TOD 1 Morning", "", dingosdk::WorldMap::bam, 1, 1, "Lighting"},
             {"bam_season_01", "Season 01", "", dingosdk::WorldMap::bam, 2, 2, "Seasonal"}}});
        dingosdk::simulated_host_layers = {};
        dingosdk::multiplayer::join_tick_checks();
        dingosdk::multiplayer::tick_settings_checks();
        dingosdk::multiplayer::host_preferences_checks();
        if (argc == 2 && std::string_view(argv[1]) == "--parks-only") {
            dingosdk::multiplayer::random_park_sync_checks(); return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--objects-only") {
            dingosdk::multiplayer::object_sync_checks(); return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--session-controls-only") {
            dingosdk::multiplayer::session_controls_checks();
            dingosdk::multiplayer::guest_building_checks();
            dingosdk::multiplayer::world_layer_sync_checks(); return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--join-tick-only") return 0;
        if (argc == 2 && std::string_view(argv[1]) == "--pacing-only") {
            dingosdk::multiplayer::pacing_checks();
            dingosdk::multiplayer::client_tick_checks(); return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--priorities-only") {
            dingosdk::multiplayer::priority_mesh_checks();
            dingosdk::multiplayer::map_checks();
            dingosdk::multiplayer::travel_checks();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--distance-settings-only") {
            dingosdk::multiplayer::distance_settings_checks(); return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--bandwidth-only") {
            dingosdk::multiplayer::distance_mesh_checks(); return 0;
        }
        dingosdk::multiplayer::skater_hold_checks();
        dingosdk::multiplayer::skater_retry_checks();
        dingosdk::multiplayer::skater_turn_checks();
        dingosdk::multiplayer::outfit_turn_checks();
        dingosdk::multiplayer::slow_frame_checks();
        dingosdk::multiplayer::map_checks();
        if (argc == 2 && std::string_view(argv[1]) == "--map-only") return 0;
        dingosdk::multiplayer::travel_checks();
        if (argc == 2 && std::string_view(argv[1]) == "--travel-only") return 0;
        dingosdk::multiplayer::mesh_checks();
        dingosdk::multiplayer::throwdown_routing_checks();
        dingosdk::multiplayer::typing_checks();
        dingosdk::multiplayer::plugin_chat_command_checks();
        dingosdk::multiplayer::ignore_checks();
        dingosdk::multiplayer::cosmetic_streaming_checks();
        dingosdk::multiplayer::party_checks();
        dingosdk::multiplayer::role_checks();
        dingosdk::multiplayer::global_ban_checks();
        dingosdk::multiplayer::physics_extras_checks();
        dingosdk::multiplayer::stall_checks();
        dingosdk::multiplayer::scoring_checks();
        dingosdk::multiplayer::object_sync_checks();
        dingosdk::multiplayer::session_controls_checks();
        dingosdk::multiplayer::guest_building_checks();
        dingosdk::multiplayer::world_layer_sync_checks();
        dingosdk::multiplayer::random_park_sync_checks();
        std::cout << "Mesh admission, 2-8 players, relay fallback, route loss, packet loss, reconnect and "
                     "password checks passed.\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
