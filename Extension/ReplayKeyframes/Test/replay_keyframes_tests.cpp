// Replay keyframe smoothing, apart from the game: at smoothness 0 the camera plays the game's own curve,
// at any smoothness it meets every key, at 1 its speed and acceleration carry on through the keys, and a
// framing segment rewritten for the game's own spline plays the tangents it was given.
// (The game's spline is copied here term for term, so these run without it.)
#include "Extension/ReplayKeyframes/replay_clock.h"
#include "Extension/ReplayKeyframes/replay_curve.h"
#include "Extension/ReplayKeyframes/replay_restore.h"
#include "Extension/ReplayKeyframes/replay_settings.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace dingosdk::replay_keyframes;
namespace {
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
bool near(double a, double b, double within) { return std::abs(a - b) <= within * (1.0 + std::abs(b)); }

// Keys a second, two seconds and half a second apart: uneven, as the user places them.
const std::vector<double> times{0.0, 1.0, 3.0, 3.5, 6.0};
// The game's spline (0x602a20).
float game_spline(float p0, float p1, float p2, float p3, float s, float k1, float k2) {
    const float m1 = (1 - k1) * 0.5f * (p2 - p0), m2 = (1 - k2) * 0.5f * (p3 - p1);
    return (2 * s * s * s - 3 * s * s + 1) * p1 + (3 * s * s - 2 * s * s * s) * p2 + (s * s * s - 2 * s * s + s) * m1 + (s * s * s - s * s) * m2;
}
// Acceleration per second² at the start (s = 0) and end (s = 1) of a segment with velocities v per second.
double acceleration_at_start(double p1, double p2, double v1, double v2, double h) { return (6 * (p2 - p1) - (4 * v1 + 2 * v2) * h) / (h * h); }
double acceleration_at_end(double p1, double p2, double v1, double v2, double h) { return (-6 * (p2 - p1) + (2 * v1 + 4 * v2) * h) / (h * h); }

void blends_run_from_the_games_tangent_to_the_smooth_one() {
    check(blend(0.25f, 99.0, 0.0f) == 0.25f, "At smoothness 0 a tangent is the game's, exactly");
    check(blend(0.25f, 99.0, 1.0f) == 99.0f, "at 1 the smooth curve's");
    check(near(blend(1.0f, 3.0, 0.25f), 1.5, 1e-6), "and in between a mix");
}

void at_one_speed_and_acceleration_carry_on() {
    const std::vector<double> values{0.0, 4.0, -2.0, 1.0, 7.0};
    std::vector<double> v(values.size()), work;
    check(c2_velocities(times, values, v, work), "The spline is solved");
    for (std::size_t i = 1; i + 1 < values.size(); ++i) {
        const double before = times[i] - times[i - 1], after = times[i + 1] - times[i];
        check(near(acceleration_at_end(values[i - 1], values[i], v[i - 1], v[i], before),
                   acceleration_at_start(values[i], values[i + 1], v[i], v[i + 1], after), 1e-9),
              "The acceleration is the same either side of every inner key");
    }
    const auto last = values.size() - 1;
    check(near(acceleration_at_start(values[0], values[1], v[0], v[1], times[1]), 0, 1e-9) &&
              near(acceleration_at_end(values[last - 1], values[last], v[last - 1], v[last], times[last] - times[last - 1]), 0, 1e-9),
          "It starts and ends without accelerating");
    check(std::abs(v[0]) > 0.1 && std::abs(v.back()) > 0.1, "(the keys don't start or end at rest by themselves)");
}

void straight_lines_stay_straight() {
    std::vector<double> values;
    for (const double t : times) values.push_back(2.5 * t - 1.0);
    std::vector<double> v(values.size()), work;
    check(c2_velocities(times, values, v, work), "The spline is solved");
    for (const double velocity : v) check(near(velocity, 2.5, 1e-12), "Keys on a line at uneven times move along it evenly");
    const std::vector<double> one{2.0}, value{5.0};
    std::vector<double> still(1, 9.0);
    check(c2_velocities(one, value, still, work) && still[0] == 0, "One key holds still");
    const std::vector<double> backwards{0.0, 1.0, 1.0}, three{0.0, 1.0, 2.0};
    std::vector<double> none(3, 9.0);
    check(!c2_velocities(backwards, three, none, work) && none[0] == 9.0, "Keys that don't move on in time are refused");
}

// A framing segment as the game builds it (0x60c7a0) from four of the keys, starting at key `from`.
struct Framing {
    std::vector<float> slots;
    std::vector<double> key_times;
    alignas(16) unsigned char segment[layout::segment_size]{};
};
Framing framing_keys(std::size_t from) {
    constexpr auto floats = layout::slot_floats;
    Framing result;
    result.key_times = times;
    result.slots.assign(times.size() * floats, 0.0f);
    for (std::size_t key = 0; key < times.size(); ++key) {
        float* slot = result.slots.data() + key * floats;
        for (std::size_t lane = 0; lane < floats; ++lane)
            slot[lane] = static_cast<float>(std::cos(0.9 * static_cast<double>(lane) + 1.7 * static_cast<double>(key)) * 5.0);
        std::memcpy(reinterpret_cast<unsigned char*>(slot) + layout::slot_time, &times[key], sizeof(double));
    }
    const auto slot = [&](std::size_t key) { return reinterpret_cast<const unsigned char*>(result.slots.data() + key * floats); };
    const auto last = times.size() - 1;
    const auto previous = from ? from - 1 : from, to = from < last ? from + 1 : from, next = to < last ? to + 1 : to;
    std::memcpy(result.segment + layout::segment_from, slot(from), layout::slot_size);
    std::memcpy(result.segment + layout::segment_to, slot(to), layout::slot_size);
    std::memcpy(result.segment + layout::segment_previous, slot(previous), layout::slot_size);
    std::memcpy(result.segment + layout::segment_next, slot(next), layout::slot_size);
    // The neighbours moved to one segment's time away (0x624e50), and some braking.
    const double gap = times[to] - times[from];
    auto* const p0 = reinterpret_cast<float*>(result.segment + layout::segment_previous);
    auto* const p1 = reinterpret_cast<float*>(result.segment + layout::segment_from);
    auto* const p2 = reinterpret_cast<float*>(result.segment + layout::segment_to);
    auto* const p3 = reinterpret_cast<float*>(result.segment + layout::segment_next);
    for (std::size_t lane = 0; lane < floats; ++lane) {
        if (lane * sizeof(float) >= layout::slot_time && lane * sizeof(float) < layout::slot_time + sizeof(double)) continue;
        if (previous != from) p0[lane] = static_cast<float>(p1[lane] + (p0[lane] - p1[lane]) * gap / (times[from] - times[previous]));
        if (next != to) p3[lane] = static_cast<float>(p2[lane] + (p3[lane] - p2[lane]) * gap / (times[next] - times[to]));
    }
    auto* const k_to = reinterpret_cast<float*>(result.segment + layout::segment_k_to);
    auto* const k_from = reinterpret_cast<float*>(result.segment + layout::segment_k_from);
    for (std::size_t k = 0; k < layout::segment_k_count; ++k) {
        k_to[k] = 0.1f * static_cast<float>(k % 4);
        k_from[k] = k == 4 ? 1.0f : 0.05f * static_cast<float>(k);
    }
    const int behaviour = 1;
    std::memcpy(result.segment + layout::segment_behaviour, &behaviour, sizeof(behaviour));
    return result;
}
float segment_float(const unsigned char* segment, std::size_t offset) {
    float value;
    std::memcpy(&value, segment + offset, sizeof(value));
    return value;
}
// What the game's player makes of a lane of the segment at s.
float play(const unsigned char* segment, layout::Lane lane, float s) {
    const auto f = [&](std::size_t slot) { return segment_float(segment, slot + lane.slot_float * sizeof(float)); };
    return game_spline(f(layout::segment_previous), f(layout::segment_from), f(layout::segment_to), f(layout::segment_next), s,
                       segment_float(segment, layout::segment_k_from + lane.k * sizeof(float)),
                       segment_float(segment, layout::segment_k_to + lane.k * sizeof(float)));
}

void a_framing_segment_plays_as_meant() {
    const auto lanes_played = framing_lanes(1);
    check(lanes_played.size() == 7 && framing_lanes(7).empty(), "Behaviour 1 plays seven lanes, an unknown one none");
    Work work;
    for (std::size_t from = 0; from + 1 < times.size(); ++from) {
        // At smoothness 0 the game plays the segment as it built it.
        auto stock = framing_keys(from);
        const auto built = stock;
        check(smooth_segment(stock.segment, {stock.key_times, stock.slots, from}, lanes_played, 0.0f, work) == SegmentResult::smoothed,
              "A segment is rewritten");
        for (const auto lane : lanes_played)
            for (float s = 0; s <= 1.0f; s += 0.125f)
                check(near(play(stock.segment, lane, s), play(built.segment, lane, s), 1e-4), "At 0 it plays as the game built it");

        // Above 0 the game's spline plays the blended tangents (the C2 ones at 1), and still starts at one
        // key and ends at the next.
        const double gap = times[from + 1] - times[from];
        for (const float smoothness : {0.3f, 1.0f}) {
            auto smooth = framing_keys(from);
            check(smooth_segment(smooth.segment, {smooth.key_times, smooth.slots, from}, lanes_played, smoothness, work) ==
                      SegmentResult::smoothed,
                  "A segment is rewritten");
            for (const auto lane : lanes_played) {
                std::vector<double> values, v(times.size()), solver;
                for (std::size_t key = 0; key < times.size(); ++key) values.push_back(smooth.slots[key * layout::slot_floats + lane.slot_float]);
                c2_velocities(times, values, v, solver);
                const auto f = [&](const unsigned char* segment, std::size_t slot) {
                    return segment_float(segment, slot + lane.slot_float * sizeof(float));
                };
                const auto k = [&](const unsigned char* segment, std::size_t block) { return segment_float(segment, block + lane.k * sizeof(float)); };
                const float game_m1 = (1 - k(built.segment, layout::segment_k_from)) * 0.5f *
                                      (f(built.segment, layout::segment_to) - f(built.segment, layout::segment_previous));
                const float game_m2 = (1 - k(built.segment, layout::segment_k_to)) * 0.5f *
                                      (f(built.segment, layout::segment_next) - f(built.segment, layout::segment_from));
                check(near(0.5 * (f(smooth.segment, layout::segment_to) - f(smooth.segment, layout::segment_previous)),
                           blend(game_m1, v[from] * gap, smoothness), 1e-4) &&
                          near(0.5 * (f(smooth.segment, layout::segment_next) - f(smooth.segment, layout::segment_from)),
                               blend(game_m2, v[from + 1] * gap, smoothness), 1e-4),
                      "The game's spline plays the blended tangents");
                check(play(smooth.segment, lane, 0.0f) == values[from] && near(play(smooth.segment, lane, 1.0f), values[from + 1], 1e-5),
                      "and still goes from key to key");
            }
        }

        // At 1, the two segments the game plays either side of a key have the same speed per second there.
        if (from > 0) {
            auto into = framing_keys(from - 1), out = framing_keys(from);
            check(smooth_segment(into.segment, {into.key_times, into.slots, from - 1}, lanes_played, 1.0f, work) ==
                          SegmentResult::smoothed &&
                      smooth_segment(out.segment, {out.key_times, out.slots, from}, lanes_played, 1.0f, work) ==
                          SegmentResult::smoothed,
                  "Both segments at a key are rewritten");
            const double before = times[from] - times[from - 1];
            for (const auto lane : lanes_played) {
                const auto f = [&](const unsigned char* segment, std::size_t slot) {
                    return static_cast<double>(segment_float(segment, slot + lane.slot_float * sizeof(float)));
                };
                const double arriving = 0.5 * (f(into.segment, layout::segment_next) - f(into.segment, layout::segment_from)) / before;
                const double leaving = 0.5 * (f(out.segment, layout::segment_to) - f(out.segment, layout::segment_previous)) / gap;
                check(near(arriving, leaving, 1e-4), "The speed carries on through a key");
            }
        }
        auto smooth = framing_keys(from);
        check(smooth_segment(smooth.segment, {smooth.key_times, smooth.slots, from}, lanes_played, 1.0f, work) == SegmentResult::smoothed,
              "A segment is rewritten");
        // Lanes the Behaviour doesn't play, and their k, are left as they were.
        for (std::size_t offset = 0; offset < layout::segment_size; offset += sizeof(float)) {
            bool played = false;
            for (const auto lane : lanes_played)
                for (const auto slot : {layout::segment_previous, layout::segment_next})
                    played = played || offset == slot + lane.slot_float * sizeof(float);
            for (const auto lane : lanes_played)
                for (const auto block : {layout::segment_k_from, layout::segment_k_to})
                    played = played || offset == block + lane.k * sizeof(float);
            if (!played)
                check(std::memcmp(smooth.segment + offset, built.segment + offset, sizeof(float)) == 0 ||
                          offset == layout::segment_behaviour,
                      "Nothing else in the segment changes");
        }
    }
    auto last = framing_keys(times.size() - 1);
    check(smooth_segment(last.segment, {last.key_times, last.slots, times.size() - 1}, lanes_played, 1.0f, work) ==
              SegmentResult::stock,
          "The last key's segment holds still and is left alone");
    auto odd = framing_keys(1);
    reinterpret_cast<float*>(odd.segment + layout::segment_from)[12] += 1.0f;
    const auto changed = odd;
    check(smooth_segment(odd.segment, {odd.key_times, odd.slots, 1}, lanes_played, 1.0f, work) == SegmentResult::mismatch &&
              std::memcmp(odd.segment, changed.segment, layout::segment_size) == 0,
          "A segment that doesn't match its keys is left as the game built it");
}

void settings_are_kept_as_left() {
    const Settings fresh = from_text("");
    check(!fresh.on && fresh.amount == 1.0f, "With nothing saved, smoothing is off (on, it would be the smoothest)");
    const Settings left{true, 0.3f};
    const Settings read = from_text(to_text(left));
    check(read.on && read.amount == 0.3f, "Settings read back as they were written");
    const Settings odd = from_text("on = 1\r\namount=7\nease=0.5\nonly=0\nwho=me\n");
    check(odd.on && odd.amount == 1.0f,
          "Values out of range, and lines it doesn't know (an earlier build's ease and only too), keep the defaults");
    check(from_text("amount=1.5").amount == 1.0f && from_text("amount=0").amount == 0.0f, "The amount runs from 0 to 1");
}
} // namespace

// The replay editor's clock (replay_clock.h): a timeline through its chunks both ways, the trimmed bar, an export's time by
// its frames, and the run of the keyframe player's plays.
void the_clock_follows_the_replays_chunks() {
    Timeline t;
    t.known = true;
    t.start = 10, t.length = 20;
    check(near(share_of(t, 15), 0.25, 1e-6) && near(clock_at_share(t, 0.5), 20, 1e-9), "One stretch: shares and clock alike");
    // Two chunks: 10..20 fills the first half, 40..50 the second (the footage between is gone).
    t.chunks = {{10, 20, 0, 0.5f}, {40, 50, 0.5f, 1}};
    check(near(share_of(t, 45), 0.75, 1e-6) && share_of(t, 30) < 0, "Through the chunks; none between them");
    check(near(clock_at_share(t, 0.25), 15, 1e-6) && near(clock_at_share(t, 0.75), 45, 1e-6), "and back to the clock");
    check(clock_at_share(t, 1.5) == 50 && clock_at_share(t, -1) == 10, "past the ends, the ends");
    // Trimmed to the second half: the bar shows it alone.
    t.shown_from = 0.5f, t.shown_to = 1;
    check(near(share_of(t, 45), 0.5, 1e-6) && share_of(t, 15) < 0, "The trimmed bar shows the trim; the rest is off it");
    // An export of the trim from its start, 2.5 s of frames in: the whole replay is 20 s of footage over its shares.
    t.trim_from = 0.5f, t.trim_to = 1;
    check(near(time_by_frames(t, 99, 2.5), 42.5, 1e-6), "An export's time by its frames, through the chunks from the trim's start");
    Timeline unknown;
    check(near(time_by_frames(unknown, 7, 1.5), 8.5, 1e-9), "with no timeline, on from the clock");
    check(next_streak(3, 1.0, 1.0 + 1.0 / 240) == 4 && next_streak(3, 1.0, 1.0) == 4, "a play a frame on (slow motion or held) runs on");
    check(next_streak(3, 5.0, 4.0) == 0 && next_streak(3, 1.0, 2.0) == 0, "a jump back, or of over half a second, starts again");
}

// The game's keyframes as a restore sees them (replay_restore.h), for the tests below. The copy: three keys in session 1,
// one in session 2, and one in session 3 past the footage (100 s). A key's value stands for its 0x120 bytes: the copy's
// key i writes 100 + i; the game's add fills a new key with the camera as it is (-1); the player's edits are their own.
const std::vector<RestoreKey> restore_copy{{1, 1.0}, {1, 2.0}, {1, 3.0}, {2, 5.0}, {3, 200.0}};
struct FakeKeys {
    std::set<int> live{1, 2, 3, 4};            // the sessions the editor has, with keys or not
    std::map<int, std::map<double, int>> keys; // each session's keys: time, value
    std::set<std::size_t> failing;             // the copy's keys whose write fails (the add has made the key by then)
    std::set<std::size_t> unmade;              // and those the add makes no key for
    std::set<int> unbuilt;                     // the sessions whose rebuild fails
    double trim_to = 100;                      // the end of the editor's trim (the footage ends at 100)
    std::vector<int> rebuilt;
    unsigned made{}, written{}; // keys made by the add; values written
    RestoreHistory history;     // kept with the copy
    std::uint64_t editor = 1;   // the editor session (each time the editor opens is a new one)
    // As the game's own add: a key made changes something of each other key of its session (counted here, and part of a
    // key's stamp), which no player did.
    bool adds_touch_others{};
    std::map<int, std::map<double, int>> touched;

    std::map<double, int>::iterator at(int session, double time) {
        auto& session_keys = keys[session];
        return std::find_if(session_keys.begin(), session_keys.end(), [&](const auto& key) { return std::abs(key.first - time) < same_key_time; });
    }
    RestoreGame game() {
        RestoreGame g;
        g.placeable = [this](double time) { return time >= 0 && time <= trim_to; };
        g.trimmed_away = [this](double time) { return time > trim_to && time <= 100; };
        g.put = [this](std::size_t i) {
            // As the game's add: a key made where its session has none at its time; then the copy's value written.
            const auto& key = restore_copy[i];
            auto found = at(key.session, key.time);
            if (found == keys[key.session].end()) {
                if (unmade.contains(i)) return false;
                if (adds_touch_others)
                    for (const auto& other : keys[key.session]) ++touched[key.session][other.first];
                found = keys[key.session].emplace(key.time, -1).first;
                ++made;
            }
            if (failing.contains(i)) return false;
            found->second = 100 + static_cast<int>(i);
            ++written;
            return true;
        };
        g.rebuild = [this](int session) {
            rebuilt.push_back(session);
            return !unbuilt.contains(session);
        };
        g.stamp = [this](std::size_t i) -> std::optional<std::uint64_t> {
            const auto& key = restore_copy[i];
            const auto found = at(key.session, key.time);
            if (found == keys[key.session].end()) return std::nullopt;
            return static_cast<std::uint64_t>(static_cast<std::int64_t>(found->second)) * 1000 +
                   static_cast<std::uint64_t>(touched[key.session][found->first]);
        };
        return g;
    }
    RestoreResult put_back() {
        std::map<int, std::vector<double>> present;
        for (const int session : live) {
            auto& there = present[session];
            for (const auto& key : keys[session]) there.push_back(key.first);
        }
        return restore(restore_copy, present, editor, history, game());
    }
    // The sessions begun and not done (left for a retry to finish).
    bool began(std::set<int> sessions) const {
        std::set<int> now;
        for (const auto& [session, begun] : history.begun)
            if (!begun.done) now.insert(session);
        return now == sessions;
    }
    int value(int session, double time) {
        const auto found = at(session, time);
        return found == keys[session].end() ? 0 : found->second;
    }
};

// Keyframes put back: only into sessions with no keys; a key that could not be written, or a session that could not be
// rebuilt, is said, and calling again with the copy finishes it (only the key left unwritten written, none made twice, the
// finished sessions left alone); a session the copy began that the player has keyed since is left as it is; keys off the
// footage are not put; every key deleted in the same editor session stays deleted, and the next editor session (its
// sessions new and empty) puts the copy back whole.
void a_restore_is_finished_by_calling_again() {
    FakeKeys fake;
    fake.keys[4] = {{9.0, 7}}; // the player's own

    // The second key cannot be written: the others go back, and it is said.
    fake.failing = {1};
    auto r = fake.put_back();
    check(r.put == 3 && r.unfinished && r.why.find("1 of its 4 key(s) could not be written") != std::string::npos, "A key not written is said");
    check(fake.began({1}) && fake.rebuilt == std::vector<int>{1, 2}, "its session is left begun, and each one written into is rebuilt");
    check(fake.keys[3].empty() && fake.keys[4] == std::map<double, int>{{9.0, 7}}, "Nothing off the footage, nothing into the player's session");
    // Called again: the begun session (each of its keys at the copy's times) is finished; the finished one is not touched.
    fake.failing.clear();
    fake.rebuilt.clear();
    r = fake.put_back();
    check(r.put == 3 && r.why.empty() && !r.unfinished && fake.began({}), "Calling again finishes it");
    check(fake.made == 4 && fake.written == 4 && fake.keys[1].size() == 3 && fake.rebuilt == std::vector<int>{1},
          "writing only the key left unwritten, with no key made twice, and only that session rebuilt");
    check(fake.value(1, 1.0) == 100 && fake.value(1, 2.0) == 101 && fake.value(1, 3.0) == 102 && fake.value(2, 5.0) == 103, "(each as the copy has it)");
    r = fake.put_back();
    check(r.put == 0 && !r.unfinished && r.why == "it went back in this editor session already", "A copy put back goes in no more");

    // A session that cannot be rebuilt (in the editor's next session): said, and finished the same way, without its key
    // written again.
    ++fake.editor;
    fake.keys = {};
    fake.unbuilt = {2};
    r = fake.put_back();
    check(r.put == 4 && r.unfinished && r.why.find("1 session(s) could not be rebuilt") != std::string::npos && fake.began({2}),
          "A session not rebuilt is said, and left begun");
    fake.unbuilt.clear();
    const auto written = fake.written;
    r = fake.put_back();
    check(r.put == 1 && !r.unfinished && r.why.empty() && fake.began({}) && fake.written == written, "and calling again rebuilds it");

    // A session the copy began that the player has keyed since: left as it is, and said.
    ++fake.editor;
    fake.keys = {};
    fake.failing = {0};
    r = fake.put_back();
    check(r.unfinished && fake.began({1}), "(begun again)");
    fake.failing.clear();
    fake.keys[1][2.5] = 7;
    const auto before = fake.keys[1];
    r = fake.put_back();
    check(r.put == 0 && !r.unfinished && r.why == "the sessions it began putting back have keys of their own now" && fake.keys[1] == before,
          "A session the player has keyed since is left as it is");

    // Every key deleted in the same editor session: none comes back.
    fake.keys = {};
    r = fake.put_back();
    check(r.put == 0 && !r.unfinished && fake.began({}) && fake.keys[1].empty() && fake.keys[2].empty(),
          "Keys deleted in the same editor session stay deleted");

    // The editor's next session (every session new and empty): put back whole, what the earlier calls left forgotten.
    ++fake.editor;
    fake.keys = {};
    fake.rebuilt.clear();
    r = fake.put_back();
    check(r.put == 4 && !r.unfinished && r.why.empty() && fake.began({}) && fake.value(1, 1.0) == 100 && fake.value(1, 2.0) == 101,
          "The next editor session puts it back whole");
}

// A keyframe changed in the editor between two calls stays as the player has it (the review, 2026-12-03): the retry writes
// only what the last call left unwritten, and only while it is still as that call left it, whatever its time.
void an_edit_between_calls_stays() {
    // A key that went back, changed at its own time before the call that finishes the rest: not written again.
    {
        FakeKeys fake;
        fake.failing = {1};
        auto r = fake.put_back();
        check(r.unfinished && fake.value(1, 1.0) == 100 && fake.value(1, 2.0) == -1, "(the first key went back, the second's write failed)");
        fake.keys[1][1.0] = 555; // the player's edit: the same time, another camera
        fake.failing.clear();
        r = fake.put_back();
        check(r.put == 3 && r.changed == 0 && !r.unfinished && r.why.empty() && fake.began({}), "The retry finishes it");
        check(fake.value(1, 1.0) == 555, "and a key that went back and was edited since keeps the player's edit");
        check(fake.value(1, 2.0) == 101 && fake.written == 4, "while the one left unwritten is written, and nothing else");
    }
    // The key a failed write left (the add's), changed at its time before the next call: the player's now.
    {
        FakeKeys fake;
        fake.failing = {1, 2};
        auto r = fake.put_back();
        check(r.unfinished && fake.value(1, 2.0) == -1 && fake.value(1, 3.0) == -1, "(two keys' writes failed)");
        fake.keys[1][2.0] = 777;
        fake.failing = {2};
        r = fake.put_back();
        check(r.unfinished && r.changed == 1 && fake.value(1, 2.0) == 777, "A key edited where a write failed is left as the player has it");
        check(r.why == "1 of its 1 key(s) could not be written (1 went back, 1 changed in the editor since and left as they are; calling put_keys "
                       "again with this copy finishes it)",
              "and said, beside what is still unfinished");
        fake.failing.clear();
        r = fake.put_back();
        check(r.put == 2 && r.changed == 0 && !r.unfinished && r.why.empty() && fake.began({}), "The next call finishes the rest");
        check(fake.value(1, 2.0) == 777 && fake.value(1, 3.0) == 102, "still without touching the edited key");
    }
    // A key that went back and was deleted since is not made again; one the add could not make, made by the player since,
    // is theirs; one still missing is made.
    {
        FakeKeys fake;
        fake.unmade = {1, 2};
        auto r = fake.put_back();
        check(r.unfinished && fake.value(1, 1.0) == 100 && fake.keys[1].size() == 1, "(two keys not made)");
        fake.keys[1].erase(1.0);    // the player deletes the key that went back
        fake.keys[1][2.0] = 888;    // and keys the moment of one not made
        fake.unmade.clear();
        const auto made = fake.made;
        r = fake.put_back();
        check(r.put == 1 && r.changed == 1 && !r.unfinished && r.why.empty() && fake.began({}), "The retry finishes it");
        check(!fake.keys[1].contains(1.0) && fake.value(1, 2.0) == 888 && fake.value(1, 3.0) == 102 && fake.made == made + 1,
              "making only the key still missing: one deleted or made by the player since is left as it is");
    }
}

// A key that went back and was deleted before the retry stays deleted while the editor session lasts (the review,
// 2026-12-04): what calls left is kept until the editor opens anew, for a session the player emptied and for one already
// done; the next editor session puts the copy back whole.
void a_deleted_key_stays_deleted() {
    // The first call puts back only one key, and the player deletes it before the retry, the editor still open.
    {
        FakeKeys fake;
        fake.unmade = {1, 2, 3};
        auto r = fake.put_back();
        check(r.unfinished && fake.keys[1].size() == 1 && fake.value(1, 1.0) == 100 && fake.keys[2].empty(), "(only one key went back)");
        fake.keys[1].erase(1.0);
        fake.unmade.clear();
        r = fake.put_back();
        check(!fake.keys[1].contains(1.0), "The retry does not bring back the only key that went back, deleted since");
        check(r.put == 3 && !r.unfinished && fake.began({}) && fake.value(1, 2.0) == 101 && fake.value(1, 3.0) == 102 && fake.value(2, 5.0) == 103,
              "and finishes the rest");
        // The editor opened anew: its sessions are new, and the copy goes back whole.
        ++fake.editor;
        fake.keys = {};
        r = fake.put_back();
        check(r.put == 4 && !r.unfinished && fake.value(1, 1.0) == 100, "A new editor session puts it back whole");
    }
    // A session done in the first call (another left unfinished), its keys deleted before the retry: nothing goes back in.
    {
        FakeKeys fake;
        fake.unmade = {3}; // session 2's key not made
        auto r = fake.put_back();
        check(r.unfinished && fake.keys[1].size() == 3, "(session 1 went back whole, session 2 did not)");
        fake.keys[1].clear();
        fake.unmade.clear();
        r = fake.put_back();
        check(fake.keys[1].empty() && fake.value(2, 5.0) == 103 && r.put == 1 && !r.unfinished && fake.began({}),
              "A session done and emptied by the player stays empty, while the retry finishes the other");
    }
}

// A call looks at every key left open in a session before it writes anything there: the game's add of one key changes the
// others' bytes too, and a key looked at after its neighbour was made would seem changed by the player.
void a_retry_looks_before_it_writes() {
    FakeKeys fake;
    fake.adds_touch_others = true;
    fake.unmade = {0};  // the first key not made
    fake.failing = {1}; // the second made, its write failed
    auto r = fake.put_back();
    check(r.unfinished && !fake.keys[1].contains(1.0) && fake.value(1, 2.0) == -1 && fake.value(1, 3.0) == 102, "(one key not made, one not written)");
    fake.unmade.clear();
    fake.failing.clear();
    r = fake.put_back();
    check(r.put == 3 && r.changed == 0 && !r.unfinished && r.why.empty() && fake.began({}),
          "The retry finishes both: making the first does not make the second seem changed");
    check(fake.value(1, 1.0) == 100 && fake.value(1, 2.0) == 101 && fake.value(1, 3.0) == 102, "(each as the copy has it)");
}

// Two keys on neighbouring frames are told apart, though they are closer together than same_key_time.
void neighbouring_keys_are_two() {
    const std::vector<RestoreKey> keys{{0, 10.0}, {0, 10.0 + 1.0 / 60.0}, {1, 10.0 + 1.0 / 60.0}};
    check(is_copy_key(keys, 0, 10.0) && !is_copy_key(keys, 1, 10.0), "The first key's node is not taken for the second's");
    check(is_copy_key(keys, 1, 10.0 + 1.0 / 60.0) && !is_copy_key(keys, 0, 10.0 + 1.0 / 60.0), "nor the second's for the first's");
    check(is_copy_key(keys, 2, 10.0), "A key of another session does not count");
    check(is_copy_key(keys, 0, 9.98) && !is_copy_key(keys, 0, 9.97), "and a key a little off its time is still it");
}

// Keys outside the editor's trim are said, and go back when it is widened; ones off the footage are not waited for.
void keys_outside_the_trim_go_back_later() {
    FakeKeys fake;
    fake.trim_to = 0.5;
    auto r = fake.put_back();
    check(r.put == 0 && !r.unfinished && r.why == "its keys are outside the replay editor's trim" && fake.began({}), "Nothing in the trim: nothing written");
    fake.trim_to = 2.5;
    r = fake.put_back();
    check(r.put == 2 && r.unfinished && fake.began({1}) &&
              r.why == "2 key(s) are outside the replay editor's trim (2 went back; calling put_keys again with this copy finishes it)",
          "Part of it in the trim goes back, and the rest is said");
    fake.trim_to = 100;
    r = fake.put_back();
    check(r.put == 4 && !r.unfinished && r.why.empty() && fake.began({}) && fake.made == 4 && fake.written == 4 && fake.keys[3].empty(),
          "With the trim widened, calling again finishes it");
}

// A session is rebuilt when something was written into it, or when its last rebuild failed, and not by a call that finds
// nothing to write (a plugin that asks again and again while the trim leaves keys out).
void a_retry_rebuilds_only_what_changed() {
    FakeKeys fake;
    fake.trim_to = 2.5;
    fake.unbuilt = {1};
    auto r = fake.put_back();
    check(r.unfinished && fake.began({1}) && fake.rebuilt == std::vector<int>{1}, "(written into, and its rebuild failed)");
    fake.unbuilt.clear();
    r = fake.put_back();
    check(r.unfinished && fake.rebuilt == std::vector<int>{1, 1} && fake.written == 2, "A rebuild that failed is tried again, with nothing written");
    r = fake.put_back();
    check(r.put == 2 && r.unfinished && fake.began({1}) && fake.rebuilt == std::vector<int>{1, 1}, "Once it is rebuilt, a call with nothing to write leaves it");
    fake.trim_to = 100;
    r = fake.put_back();
    check(r.put == 4 && !r.unfinished && fake.began({}) && fake.rebuilt == std::vector<int>{1, 1, 1, 2}, "and one that writes the rest rebuilds it");
}

// A session of the copy's that the editor does not have is passed over: the game is asked for no key and no rebuild in it.
void a_session_the_editor_does_not_have_is_passed_over() {
    FakeKeys fake;
    fake.live = {2};
    auto r = fake.put_back();
    check(r.put == 1 && !r.unfinished && r.why.empty() && fake.value(2, 5.0) == 103, "The session it has gets its key");
    check(fake.keys[1].empty() && fake.made == 1 && fake.rebuilt == std::vector<int>{2}, "and nothing is made or rebuilt in the one it has not");
    FakeKeys none;
    none.live = {7};
    r = none.put_back();
    check(r.put == 0 && !r.unfinished && r.why == "the replay editor does not have its keys' sessions now" && !none.made && none.rebuilt.empty(),
          "With none of them there, that is said");
    // One begun, gone before the retry: no more is asked of it.
    FakeKeys left;
    left.failing = {1};
    r = left.put_back();
    check(r.unfinished && left.began({1}), "(session 1 begun)");
    left.live = {2};
    left.rebuilt.clear();
    const auto made = left.made, written = left.written;
    (void)left.put_back();
    check(left.made == made && left.written == written && left.rebuilt.empty(), "A session begun and gone since is left alone");
}

// A copy of the keys goes back only into the replay it came from (replay_restore.h same_replay): the same start and the
// copy's chunks, each within half a frame, with more footage recorded since or not; another start, footage cut short or
// other chunks is another replay, and a copy of no footage fits none.
void a_copy_is_of_one_replay() {
    const ReplayIdentity taken{10.0, 56.5, {{10.0, 30.0}, {31.0, 56.5}}};
    check(same_replay(taken, taken), "The replay it was taken from");
    const ReplayIdentity jitter{10.0 + 1.0 / 240.0, 56.5 - 1.0 / 240.0, {{10.0, 30.0 + 1.0 / 240.0}, {31.0 - 1.0 / 240.0, 56.5}}};
    check(same_replay(taken, jitter), "read a quarter of a frame off, still the same");
    check(same_replay(taken, {10.0, 60.0, {{10.0, 30.0}, {31.0, 60.0}}}), "The same replay with its last chunk grown since is still it");
    check(same_replay(taken, {10.0, 90.0, {{10.0, 30.0}, {31.0, 56.5}, {57.0, 90.0}}}), "as with a chunk recorded after the copy's");
    check(!same_replay(taken, {10.0, 50.0, {{10.0, 30.0}, {31.0, 50.0}}}), "Footage cut short is not");
    check(!same_replay({10.0, 56.5, {{10.0, 56.5}}}, {10.0, 56.5, {{10.0, 30.0}, {31.0, 56.5}}}), "nor one whose chunks were split since");
    check(!same_replay(taken, {12.0, 58.5, {{12.0, 32.0}, {33.0, 58.5}}}), "as is other footage");
    check(!same_replay(taken, {10.0, 56.5, {{10.0, 56.5}}}), "or the same footage in other chunks");
    check(!same_replay(taken, {10.0, 56.5, {{10.0, 30.0}, {31.5, 56.5}}}), "or a chunk's clock moved by half a second");
    check(!same_replay({}, {}), "A copy of no footage fits no replay");
    check(!same_replay(taken, {}), "and a replay that cannot be read takes none");
}

int main() {
    try {
        blends_run_from_the_games_tangent_to_the_smooth_one();
        at_one_speed_and_acceleration_carry_on();
        straight_lines_stay_straight();
        a_framing_segment_plays_as_meant();
        settings_are_kept_as_left();
        the_clock_follows_the_replays_chunks();
        a_restore_is_finished_by_calling_again();
        an_edit_between_calls_stays();
        a_retry_looks_before_it_writes();
        a_deleted_key_stays_deleted();
        neighbouring_keys_are_two();
        keys_outside_the_trim_go_back_later();
        a_retry_rebuilds_only_what_changed();
        a_session_the_editor_does_not_have_is_passed_over();
        a_copy_is_of_one_replay();
        std::cout << "replay keyframes tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "replay keyframes test failed: " << error.what() << '\n';
        return 1;
    }
}
