#include "replay_editor.h"
#include "replay_keyframes.h"
#include "replay_restore.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Abi/native_data.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/engine.h"
#include "Engine/Game/Build/20260929/replay_activity.h"
#include "Engine/Game/Build/20260929/replay_keyframes.h"
#include "Engine/Game/Build/20260929/replay_timeline.h"
#include "Extension/Multiplayer/Hud/game_ui_state.h"
#include "Extension/Rendering/replay_export.h"
#include "Extension/UI/NativeMenu/native_menu_data.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>

namespace dingosdk::replay_editor {
namespace {
namespace md = multiplayer::menu_data;
namespace activity = addr::replay_activity;
namespace kf = addr::replay_keyframes;
using Address = std::uintptr_t;

Address peek_pointer(Address at) noexcept {
    Address value{};
    return memory::peek(at, value) ? value : 0;
}
bool matches(Address base, const game::build::Fingerprint& f) noexcept {
    std::array<unsigned char, 32> bytes{};
    return memory::peek(base + f.rva, bytes) && bytes == f.bytes;
}

// ---- The keyframe player's time (segment_eval, hooked) ------------------------------------------------------------------
// Each frame the replay's camera plays its keyframe segment at the replay's time, and that time goes as the keys' playback
// speed has it, slow motion and all, in exports too. Only with keyframes: with none, nothing is played.
using SegmentEval = bool (*)(Address camera, double time, Address segment, Address out);
std::atomic<SegmentEval> segment_original{};
std::atomic<int> played_hook{}; // 0 not tried, 1 hooked, 2 unavailable
// The last play: its time, when it was, and the run of plays it is in. Under a lock, so that the three read are one play's.
struct Play {
    double time{};
    std::uint64_t at{};
    int streak{};
};
std::mutex play_mutex;
Play last_play;
bool segment_eval(Address camera, double time, Address segment, Address out) {
    if (std::isfinite(time)) {
        // (One play a frame, each frame's on one job thread or another, one after the other.)
        std::lock_guard lock(play_mutex);
        last_play = {time, GetTickCount64(), replay_keyframes::next_streak(last_play.streak, last_play.time, time)};
    }
    return segment_original.load(std::memory_order_acquire)(camera, time, segment, out);
}
void hook_player(Address base) noexcept {
    int idle = 0;
    if (!played_hook.compare_exchange_strong(idle, 2)) return;
    if (!matches(base, kf::segment_eval)) {
        logging::write(logging::Level::info, logging::Channel::graphics,
                       "Replay editor: the game's keyframe player is not the one known; exports are timed by their frames (slow motion not followed).");
        return;
    }
    auto* const target = reinterpret_cast<void*>(base + kf::segment_eval.rva);
    void* relay{};
    const auto failed = [](HookStatus status) {
        logging::log(logging::Level::warning, logging::Channel::graphics, "Replay editor: the keyframe player's hook did not go in ({}).",
                     hook_status_string(status));
    };
    if (const auto status = hook_prepare(target, reinterpret_cast<void*>(&segment_eval), &relay); status != HookOk) return failed(status);
    segment_original.store(reinterpret_cast<SegmentEval>(relay), std::memory_order_release);
    {
        HookBatch batch;
        (void)hook_enable(target);
    }
    // The batch only queues it, and answers HookOk whatever comes of it: asked again after the batch, hook_enable says
    // whether it is in, and tries once more when it is not.
    if (const auto status = hook_enable(target); status != HookOk) {
        failed(status);
        (void)hook_remove(target);
        return;
    }
    played_hook.store(1, std::memory_order_release);
}

// ---- What the client thread reads, and the export's timing ---------------------------------------------------------------
constexpr std::uint64_t search_every_ms = 2000;
struct Reader {
    std::mutex mutex;
    // The timeline's model (UI/Features/Social/Replay/Widgets/ReplayTimeline_Widget), kept as found.
    md::Handle timeline_handle{};
    Address timeline_type{};
    std::uint64_t next_search{}, next_read{};
    double length{};
    float trim_from{}, trim_to{1}, at{};
    bool timeline_read{};
    // The timeline as the editor shows it (kept while no video is exported), and the export timed by it.
    replay_keyframes::Timeline shown;
    std::uint64_t export_session{};
    replay_keyframes::Timeline exported;
    double export_clock{};
    std::uint64_t export_began{};
    bool export_played{};
    double export_held{};
    // Copies of the camera keys (copy_keys), by owner.
    struct Copy {
        std::uint64_t id{};
        struct Kept {
            std::int32_t session{};
            double time{};
            std::array<std::uint8_t, kf::value_bytes> value{};
        };
        std::vector<Kept> keys;
        replay_keyframes::ReplayIdentity replay; // the replay it was taken from: it goes back into no other
        // The sessions a put_keys of it began and did not finish, what it left of each key there, and the editor session
        // that was in (replay_restore.h).
        replay_keyframes::RestoreHistory history;
    };
    std::map<std::string, std::deque<Copy>, std::less<>> copies;
    std::uint64_t next_copy{1};
    // The editor's sessions: counted up each time it is seen to open (from 1; watch, and every call here that finds it open),
    // and whether it was open when last seen.
    std::uint64_t editor_session{};
    bool editor_open{};
};
Reader& reader() {
    static auto* value = new Reader;
    return *value;
}
// The editor seen open or closed now; the editor session it is in (0 while it has not been seen open). Under r's lock.
std::uint64_t note_editor(Reader& r, bool open) {
    if (open && !r.editor_open) {
        ++r.editor_session;
        // The last session's timeline, maybe of another replay: neither shown now nor an export timed by it.
        r.shown = {};
        r.timeline_read = false;
        r.timeline_handle = 0;
        r.next_read = r.next_search = 0;
    }
    r.editor_open = open;
    return r.editor_session;
}

// The replay editor's timeline in the game's UI models (Engine/Game/Build/20260929/replay_timeline.h: a root lists the
// editor's widgets, each with a reference to its model; the timeline's is the one with a length). Under the UI model's
// lock. False when it could not be read.
bool read_timeline(const md::Context& context, Reader& r, std::uint64_t now) {
    namespace tl = addr::replay_timeline;
    constexpr std::uint32_t root_schema = tl::root_schema, widgets = tl::widgets, slot = tl::slot, binding = tl::binding, reference = tl::reference;
    constexpr std::uint32_t length = tl::length, trim_from = tl::trim_from, trim_to = tl::trim_to, at = tl::playhead;
    if (!r.timeline_handle || context.type_of(r.timeline_handle) != r.timeline_type) {
        r.timeline_handle = 0;
        if (now < r.next_search) return false;
        r.next_search = now + search_every_ms;
        for (const auto& root : context.roots({root_schema})) {
            const auto list = context.field(root.model, widgets);
            unsigned count{}, stride{};
            (void)context.array(list, 64, count, stride);
            for (unsigned i = 0; i < std::min(count, 64u) && !r.timeline_handle; ++i) {
                try {
                    const auto inner = context.field(context.field(context.element(list, i), slot), binding);
                    const auto ref = context.member(inner.type, reference);
                    const auto found = md::read<md::Handle>(context.address(inner) + ref.offset);
                    const auto found_type = found ? context.type_of(found) : 0;
                    if (!found_type) continue;
                    // The timeline's model is the one with a length (member throws for the others).
                    if (md::size(context.member(found_type, length).type) != sizeof(double)) continue;
                    r.timeline_handle = found;
                    r.timeline_type = found_type;
                } catch (...) {
                    // Another widget: passed over.
                }
            }
            if (r.timeline_handle) break;
        }
        if (!r.timeline_handle) return false;
    }
    const auto at_model = context.address(md::Value{r.timeline_handle, r.timeline_type});
    const auto field = [&](std::uint32_t hash, std::size_t bytes) {
        const auto f = context.member(r.timeline_type, hash);
        md::require(md::size(f.type) == bytes, "The replay timeline's model differs.");
        return at_model + f.offset;
    };
    const double seconds = md::read<double>(field(length, sizeof(double)));
    const float from = md::read<float>(field(trim_from, sizeof(float))), to = md::read<float>(field(trim_to, sizeof(float))),
                where = md::read<float>(field(at, sizeof(float)));
    if (!std::isfinite(seconds) || seconds <= 0 || seconds > 3600 || !std::isfinite(from) || !std::isfinite(to) || !std::isfinite(where)) return false;
    r.length = seconds;
    r.trim_from = std::clamp(from, 0.0f, 1.0f);
    r.trim_to = std::max(std::clamp(to, 0.0f, 1.0f), r.trim_from);
    r.at = where;
    return true;
}
// The timeline at most every 100 ms (the UI model's lock is the game's). Client thread.
void sample_timeline(Address base, Reader& r) {
    const auto now = GetTickCount64();
    if (now < r.next_read) return;
    r.next_read = now + 100;
    try {
        const auto ui = peek_pointer(base + addr::engine::ui_manager);
        const auto manager = ui ? peek_pointer(ui + addr::engine::ui_model_registry) : 0;
        if (!manager || !game::native_data().models.value) {
            r.timeline_read = false;
            return;
        }
        const md::Context context(base, manager);
        game::ModelWriteLock lock(manager);
        r.timeline_read = read_timeline(context, r, now);
    } catch (...) {
        r.timeline_handle = 0;
        r.timeline_read = false;
    }
}
// The replay's chunks, as the game strings its footage on the clock (none when they cannot be read).
std::vector<Chunk> read_chunks(Address replay) {
    std::vector<Chunk> chunks;
    const auto first = replay ? peek_pointer(replay + activity::chunks_begin) : 0, last = replay ? peek_pointer(replay + activity::chunks_end) : 0;
    if (!first || last <= first || (last - first) % activity::chunk_size || (last - first) / activity::chunk_size > 256) return chunks;
    for (auto at = first; at < last; at += activity::chunk_size) {
        Chunk c;
        if (!memory::peek(at + activity::chunk_clock_from, c.clock_from) || !memory::peek(at + activity::chunk_clock_to, c.clock_to) ||
            !memory::peek(at + activity::chunk_share_from, c.from) || !memory::peek(at + activity::chunk_share_to, c.to) ||
            !std::isfinite(c.clock_from) || !std::isfinite(c.clock_to) || !std::isfinite(c.from) || !std::isfinite(c.to) || c.clock_to < c.clock_from ||
            c.to < c.from)
            return {};
        chunks.push_back(c);
    }
    return chunks;
}
Address editor_replay(Address base) {
    const auto client = peek_pointer(base + activity::client);
    return client ? peek_pointer(client + activity::manager) : 0;
}
// The replay the editor has now, as a copy of the keys remembers it (replay_restore.h ReplayIdentity): its footage on
// the clock and its chunks. None when either cannot be read: a copy is taken of no replay it cannot tell apart.
std::optional<replay_keyframes::ReplayIdentity> replay_identity(Address base) {
    const auto replay = editor_replay(base);
    replay_keyframes::ReplayIdentity id;
    if (!replay || !memory::peek(replay + activity::replay_from, id.from) || !memory::peek(replay + activity::replay_to, id.to) ||
        !std::isfinite(id.from) || !std::isfinite(id.to) || !(id.to > id.from))
        return std::nullopt;
    const auto chunks = read_chunks(replay);
    if (chunks.empty()) return std::nullopt;
    for (const auto& c : chunks) id.chunks.emplace_back(c.clock_from, c.clock_to);
    return id;
}

// ---- The camera's keyframes ----------------------------------------------------------------------------------------------
using AddFramingKey = bool (*)(void* manager, int session, double time, int camera, int target, float fov, float tilt, float roll, float x_offset,
                               float y_offset, float speed);
using RebuildSession = void (*)(void* manager, int session);
using KeyTime = double (*)(void* manager, double time);
std::atomic<int> keys_known{}; // 0 not checked, 1 known, 2 not this build's
bool keyframes_known(Address base) {
    if (const int k = keys_known.load(std::memory_order_acquire)) return k == 1;
    // (The rebuild is ReSkate's own keyframe smoothing's to hook, which checked it first: its first bytes are then a jump.)
    const bool ok = matches(base, kf::add_framing_key) && matches(base, kf::fill_framing_key) && matches(base, kf::key_time) &&
                    (replay_keyframes::available() || matches(base, kf::session_rebuild));
    keys_known.store(ok ? 1 : 2, std::memory_order_release);
    if (!ok)
        logging::write(logging::Level::info, logging::Channel::graphics,
                       "Replay editor: the game's keyframe functions are not the ones known; plugins cannot copy and put back camera keyframes.");
    return ok;
}
// The next node of an EASTL map (kf::map_right, map_left, map_parent), as the game steps through one.
Address map_next(Address node) {
    if (const auto right = peek_pointer(node + kf::map_right)) {
        node = right;
        for (int guard = 0; guard < 64; ++guard) {
            const auto left = peek_pointer(node + kf::map_left);
            if (!left) break;
            node = left;
        }
        return node;
    }
    auto parent = peek_pointer(node + kf::map_parent);
    for (int guard = 0; parent && node == peek_pointer(parent + kf::map_right) && guard < 64; ++guard) {
        node = parent;
        parent = peek_pointer(parent + kf::map_parent);
    }
    if (peek_pointer(node + kf::map_right) != parent) node = parent;
    return node;
}
// Every session, as the manager has them now: enter(session), then visit(session, node of the key) for each of its framing
// keys. False when it has no session (the editor is not up, or closing) or the walk went wrong (a read that fails is not a
// session with no keys).
template <class Enter, class Visit>
bool walk_sessions(Address manager, Enter enter, Visit visit) {
    const auto anchor = manager + kf::manager_sessions;
    std::uint64_t sessions{};
    if (!memory::peek(anchor + kf::map_size_after_anchor, sessions) || !sessions || sessions > 64) return false;
    int n = 0;
    for (auto node = peek_pointer(anchor + kf::map_left); node && node != anchor && n < 64; node = map_next(node), ++n) {
        std::int32_t session{};
        if (!memory::peek(node + kf::session_id, session)) return false;
        const auto keys = node + kf::session_framing_keys;
        std::uint64_t count{}, k{};
        if (!memory::peek(keys + kf::map_size_after_anchor, count)) return false;
        enter(session);
        for (auto at = peek_pointer(keys + kf::map_left); at && at != keys && k < 512; at = map_next(at), ++k)
            if (!visit(session, at)) return false;
        if (k != count) return false;
    }
    return n == static_cast<int>(sessions);
}
template <class Visit>
bool walk_keys(Address manager, Visit visit) {
    return walk_sessions(manager, [](std::int32_t) {}, visit);
}
// The node of the copy's key i in its session (replay_restore.h is_copy_key), or 0.
Address key_node(Address manager, const std::vector<replay_keyframes::RestoreKey>& keys, std::size_t i) {
    const auto [session, time] = keys[i];
    Address best{};
    double gap = replay_keyframes::same_key_time;
    (void)walk_keys(manager, [&](std::int32_t s, Address at) {
        double at_time{};
        if (s == session && memory::peek(at + kf::framing_key_time, at_time) && std::abs(at_time - time) < gap &&
            replay_keyframes::is_copy_key(keys, i, at_time)) {
            gap = std::abs(at_time - time);
            best = at;
        }
        return true;
    });
    return best;
}
bool poke_bytes(Address address, const void* source, std::size_t size) noexcept {
    if (!source || !size || address < 0x10000 || address > memory::highest_user_address - size) return false;
    __try {
        std::memcpy(reinterpret_cast<void*>(address), source, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool call_add(Address function, Address manager, std::int32_t session, double time, std::int32_t camera, float fov, float speed) noexcept {
    __try {
        (void)reinterpret_cast<AddFramingKey>(function)(reinterpret_cast<void*>(manager), session, time, camera, 0, fov, 0, 0, 0, 0, speed);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool call_key_time(Address function, Address manager, double time, double& out) noexcept {
    __try {
        out = reinterpret_cast<KeyTime>(function)(reinterpret_cast<void*>(manager), time);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool call_rebuild(Address function, Address manager, std::int32_t session) noexcept {
    __try {
        reinterpret_cast<RebuildSession>(function)(reinterpret_cast<void*>(manager), session);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
Address keyframe_manager(Address base) { return base && keyframes_known(base) ? peek_pointer(base + kf::manager) : 0; }
// Whether the replay editor is open now, noted (note_editor): a call that finds it open counts its opening even before
// the next tick's watch does.
bool open_now(Address base) {
    const bool open = base && multiplayer::replay_editor_open(base);
    auto& r = reader();
    std::lock_guard lock(r.mutex);
    (void)note_editor(r, open);
    return open;
}
} // namespace

void watch(bool open) noexcept {
    try {
        auto& r = reader();
        std::lock_guard lock(r.mutex);
        (void)note_editor(r, open);
    } catch (...) {}
}

std::optional<State> state(Address base) noexcept {
    try {
        if (!open_now(base)) return std::nullopt;
        hook_player(base);
        auto& r = reader();
        std::lock_guard lock(r.mutex);
        State s;
        std::uint8_t lane{};
        double playhead{};
        if (memory::peek(base + activity::playing, lane) && lane && memory::peek(base + activity::playhead, playhead) && std::isfinite(playhead))
            s.playhead = playhead;
        const auto replay = editor_replay(base);
        double from{}, to{};
        if (replay && memory::peek(replay + activity::replay_from, from) && memory::peek(replay + activity::replay_to, to) && std::isfinite(from) &&
            std::isfinite(to) && to > from)
            s.from = from, s.to = to;
        sample_timeline(base, r);
        s.timeline.chunks = read_chunks(replay);
        if (r.timeline_read && lane) {
            s.timeline.known = true;
            s.timeline.length = r.length;
            s.timeline.start = s.playhead - static_cast<double>(r.at) * r.length;
            s.timeline.trim_from = r.trim_from;
            s.timeline.trim_to = r.trim_to;
            s.at = r.at;
            // Trimmed, the bar is the trimmed part (Advanced Edit's tabs, the export's) or the whole replay (its Trim tab):
            // whichever puts the playhead where the timeline has it. The trim and the chunks are shares of the whole.
            if (r.trim_to - r.trim_from > 1e-4f && (r.trim_from > 1e-4f || r.trim_to < 1.0f - 1e-4f) && !s.timeline.chunks.empty()) {
                replay_keyframes::Timeline whole = s.timeline;
                whole.shown_from = 0, whole.shown_to = 1;
                const float share = replay_keyframes::share_of(whole, s.playhead);
                if (share >= 0) {
                    const float as_trimmed = (share - r.trim_from) / (r.trim_to - r.trim_from);
                    if (std::abs(as_trimmed - r.at) < std::abs(share - r.at)) s.timeline.shown_from = r.trim_from, s.timeline.shown_to = r.trim_to;
                }
            }
        }
        s.ui_hidden = multiplayer::sample_game_ui_state(base).ui_hidden;
        const auto play = [] {
            std::lock_guard play_lock(play_mutex);
            return last_play;
        }();
        // (The time now read after the play: a play is never later than it.)
        s.keys_playing = played_hook.load(std::memory_order_acquire) == 1 && play.at && GetTickCount64() - play.at < 250;
        // The export, from the frames its encoder takes.
        const auto running = replay_export::running();
        s.time = s.playhead;
        if (running.running) {
            s.exporting = true;
            s.frame = running.frames;
            s.fps = running.fps > 1.0f ? running.fps : 60.0f;
            if (running.session != r.export_session) {
                // A new export: the timeline as the editor showed it, and the clock where it stood. While a video is
                // exported the clock stands where the editor's playhead was when it began, wherever that was; the export
                // runs from the trim's start.
                r.export_session = running.session;
                r.exported = r.shown;
                r.export_clock = s.playhead;
                r.export_began = running.began_ms;
                r.export_played = false;
            }
            // As the game plays the camera's keyframes in this export, once its plays run on (not the export's odd first one),
            // whatever the clock says; held through a stall once taken. Without keyframes, by its frames from the trim's start.
            if (s.keys_playing && play.at >= r.export_began && play.streak >= 2) {
                r.export_played = true;
                r.export_held = play.time;
            }
            s.time = r.export_played ? r.export_held
                                     : replay_keyframes::time_by_frames(r.exported, r.export_clock, static_cast<double>(running.frames) / s.fps);
        } else if (s.timeline.known) {
            r.shown = s.timeline;
        }
        return s;
    } catch (...) {
        return std::nullopt;
    }
}

std::vector<Key> keys(Address base) noexcept {
    std::vector<Key> out;
    try {
        if (!open_now(base)) return out;
        const auto manager = keyframe_manager(base);
        if (!manager) return out;
        const bool ok = walk_keys(manager, [&](std::int32_t session, Address at) {
            Key key;
            key.session = session;
            std::array<std::uint8_t, kf::value_bytes> value{};
            if (!memory::peek(at + kf::framing_key_time, key.time) || !std::isfinite(key.time) ||
                !memory::peek_bytes(at + kf::framing_key_value, value.data(), value.size()))
                return false;
            std::memcpy(&key.camera, value.data() + kf::value_camera, sizeof(key.camera));
            std::memcpy(&key.fov, value.data() + kf::value_fov, sizeof(key.fov));
            std::memcpy(&key.speed, value.data() + kf::value_speed, sizeof(key.speed));
            out.push_back(key);
            return out.size() <= 4096;
        });
        if (!ok) out.clear();
        std::sort(out.begin(), out.end(), [](const Key& a, const Key& b) { return a.session != b.session ? a.session < b.session : a.time < b.time; });
    } catch (...) {
        out.clear();
    }
    return out;
}

std::uint64_t copy_keys(Address base, std::string_view owner) noexcept {
    try {
        if (!open_now(base)) return 0;
        const auto manager = keyframe_manager(base);
        if (!manager) return 0;
        const auto identity = replay_identity(base);
        if (!identity) return 0;
        Reader::Copy copy;
        copy.replay = *identity;
        const bool ok = walk_keys(manager, [&](std::int32_t session, Address at) {
            Reader::Copy::Kept kept;
            kept.session = session;
            if (!memory::peek(at + kf::framing_key_time, kept.time) || !std::isfinite(kept.time) ||
                !memory::peek_bytes(at + kf::framing_key_value, kept.value.data(), kept.value.size()))
                return false;
            copy.keys.push_back(kept);
            return copy.keys.size() <= 4096;
        });
        if (!ok || copy.keys.empty()) return 0;
        auto& r = reader();
        std::lock_guard lock(r.mutex);
        copy.id = r.next_copy++;
        auto& kept = r.copies[std::string(owner)];
        if (kept.size() >= 8) kept.pop_front();
        kept.push_back(std::move(copy));
        return kept.back().id;
    } catch (...) {
        return 0;
    }
}

PutResult put_keys(Address base, std::string_view owner, std::uint64_t id) noexcept {
    replay_keyframes::RestoreHistory history;
    std::uint64_t editor{};
    bool loaded = false;
    // What the copy began and did not finish, kept with it for the next call (unless it has gone meanwhile: 8 are kept).
    const auto keep_begun = [&] {
        auto& r = reader();
        std::lock_guard lock(r.mutex);
        if (const auto found = r.copies.find(owner); found != r.copies.end())
            for (auto& copy : found->second)
                if (copy.id == id) copy.history = history;
    };
    try {
        if (!open_now(base)) return {0, "not in the replay editor"};
        const auto manager = keyframe_manager(base);
        if (!manager) return {0, "this game build's keyframes are not the ones known"};
        std::vector<Reader::Copy::Kept> kept;
        replay_keyframes::ReplayIdentity copied;
        {
            auto& r = reader();
            std::lock_guard lock(r.mutex);
            editor = r.editor_session; // (open_now has counted this one)
            const auto found = r.copies.find(owner);
            if (found != r.copies.end())
                for (const auto& copy : found->second)
                    if (copy.id == id) {
                        kept = copy.keys;
                        copied = copy.replay;
                        history = copy.history;
                    }
        }
        if (kept.empty()) return {0, "no such copy of this plugin's"};
        // Only into the replay it was taken from (replay_restore.h ReplayIdentity).
        const auto now_replay = replay_identity(base);
        if (!now_replay || !replay_keyframes::same_replay(copied, *now_replay)) return {0, std::string(replay_keyframes::another_replay)};
        // The sessions the editor has now, each with the times of its keys.
        std::map<int, std::vector<double>> present;
        if (!walk_sessions(manager, [&](std::int32_t session) { present[session]; },
                           [&](std::int32_t session, Address at) {
                               double time{};
                               if (!memory::peek(at + kf::framing_key_time, time) || !std::isfinite(time)) return false;
                               present[session].push_back(time);
                               return true;
                           }))
            return {0, "the editor's keyframes are not up yet"};
        // What the editor shows: the replay's footage, within what a key can be put at now (its trim).
        double from{}, to{}, first{}, last{};
        const auto replay = editor_replay(base);
        const auto at_time = base + kf::key_time.rva;
        if (!replay || !memory::peek(replay + activity::replay_from, from) || !memory::peek(replay + activity::replay_to, to) ||
            !call_key_time(at_time, manager, -1.0e7, first) || !call_key_time(at_time, manager, 1.0e7, last) || !std::isfinite(first) ||
            !std::isfinite(last) || last - first < 0.25)
            return {0, "the editor's range is not up yet"};
        const double footage_from = from, footage_to = to;
        from = std::max(from, first);
        to = std::min(to, last);
        const auto add = base + kf::add_framing_key.rva, rebuild = base + kf::session_rebuild.rva;
        std::vector<replay_keyframes::RestoreKey> keys;
        keys.reserve(kept.size());
        for (const auto& key : kept) keys.push_back({key.session, key.time});
        replay_keyframes::RestoreGame game;
        game.placeable = [&](double time) {
            double lands{};
            return time >= from - 1e-3 && time <= to + 1e-3 && call_key_time(at_time, manager, time, lands) &&
                   std::abs(lands - time) < replay_keyframes::same_key_time;
        };
        game.trimmed_away = [&](double time) {
            return time >= footage_from - 1e-3 && time <= footage_to + 1e-3 && (time < from - 1e-3 || time > to + 1e-3);
        };
        game.put = [&](std::size_t i) {
            const auto& key = kept[i];
            std::int32_t camera{};
            float fov{}, speed{};
            std::memcpy(&camera, key.value.data() + kf::value_camera, sizeof(camera));
            std::memcpy(&fov, key.value.data() + kf::value_fov, sizeof(fov));
            std::memcpy(&speed, key.value.data() + kf::value_speed, sizeof(speed));
            if (camera < 0 || camera > 16) camera = 0;
            if (!std::isfinite(fov) || fov < 1 || fov > 179) fov = 65;
            if (!std::isfinite(speed) || speed <= 0 || speed > 100) speed = 1;
            // The session's key at its time if an earlier call made it (the add makes none where there is one), else the
            // game's own add makes it; then its kept value, read back the same.
            auto node = key_node(manager, keys, i);
            if (!node && call_add(add, manager, key.session, key.time, camera, fov, speed)) node = key_node(manager, keys, i);
            double node_time{};
            if (!node || !memory::peek(node + kf::framing_key_time, node_time)) return false;
            auto value = key.value;
            std::memcpy(value.data() + kf::value_time, &node_time, sizeof(node_time));
            std::array<std::uint8_t, kf::value_bytes> written{};
            return poke_bytes(node + kf::framing_key_value, value.data(), value.size()) &&
                   memory::peek_bytes(node + kf::framing_key_value, written.data(), written.size()) && written == value;
        };
        game.rebuild = [&](int session) { return call_rebuild(rebuild, manager, session); };
        // The session's key at the copy's key's time as it is now: its time and its value (FNV-1a), so that a key the player
        // changed between two calls (a new camera, its FOV, its speed...) is told from one left as it was. Not what the
        // game writes into a key itself as others are made round it (kf::value_kept_by_game_from): that is no edit.
        game.stamp = [&](std::size_t i) -> std::optional<std::uint64_t> {
            const auto node = key_node(manager, keys, i);
            if (!node) return std::nullopt;
            std::array<std::uint8_t, sizeof(double)> time{};
            std::array<std::uint8_t, kf::value_bytes> value{};
            if (!memory::peek_bytes(node + kf::framing_key_time, time.data(), time.size()) ||
                !memory::peek_bytes(node + kf::framing_key_value, value.data(), value.size()))
                return std::uint64_t{0}; // (unreadable: a stamp of its own)
            std::uint64_t hash = 14695981039346656037ull;
            for (const auto byte : time) hash = (hash ^ byte) * 1099511628211ull;
            for (std::size_t at = 0; at < value.size(); ++at)
                if (at < kf::value_kept_by_game_from || at >= kf::value_kept_by_game_to) hash = (hash ^ value[at]) * 1099511628211ull;
            return hash;
        };
        loaded = true;
        const auto done = replay_keyframes::restore(keys, present, editor, history, game);
        keep_begun();
        return {done.put, done.why, done.unfinished};
    } catch (...) {
        // What it began is kept all the same, for the next call to finish.
        if (loaded) {
            try {
                keep_begun();
            } catch (...) {}
        }
        return {0, "they could not be put back", loaded && replay_keyframes::unfinished(history)};
    }
}

void forget(std::string_view owner) noexcept {
    try {
        auto& r = reader();
        std::lock_guard lock(r.mutex);
        if (const auto found = r.copies.find(owner); found != r.copies.end()) r.copies.erase(found);
    } catch (...) {}
}

void level_changed() noexcept {
    try {
        auto& r = reader();
        std::lock_guard lock(r.mutex);
        r.copies.clear();
    } catch (...) {}
}

std::optional<Skater> skater(Address base) noexcept {
    try {
        if (!open_now(base)) return std::nullopt;
        const auto manager = keyframe_manager(base);
        if (!manager) return std::nullopt;
        std::array<float, 4> body{}, upper{}, board{};
        if (!memory::peek(manager + kf::manager_skater_body, body) || !memory::peek(manager + kf::manager_skater_upper, upper) ||
            !memory::peek(manager + kf::manager_skater_board, board))
            return std::nullopt;
        for (const auto* v : {&body, &upper, &board})
            for (std::size_t i = 0; i < 3; ++i)
                if (!std::isfinite((*v)[i]) || std::abs((*v)[i]) > 1e6f) return std::nullopt;
        if (body[0] == 0 && body[1] == 0 && body[2] == 0) return std::nullopt;
        return Skater{{body[0], body[1], body[2]}, {upper[0], upper[1], upper[2]}, {board[0], board[1], board[2]}};
    } catch (...) {
        return std::nullopt;
    }
}
} // namespace dingosdk::replay_editor
