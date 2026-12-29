// What the log says of a level load that takes long: one warning for a stage that stands still, with what the
// stage still waits for when that is known (level_loading_progress.h).
#include "Extension/World/level_loading_progress.h"
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace dingosdk::crash_report { void set_destination(std::wstring_view) noexcept {} }

namespace {
using namespace dingosdk::level_logging;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

struct Line { Level level; std::string text; };
std::vector<Line>& lines() { static std::vector<Line> value; return value; }
void emit(Level level, std::string_view text) { lines().push_back({level, std::string(text)}); }
std::size_t waiting(std::string_view words) {
    std::size_t count{};
    for (const auto& line : lines()) count += line.level == Level::warning && line.text.find(words) != std::string::npos;
    return count;
}
Sample at(std::uint64_t ms, unsigned state, std::uintptr_t client = 1) {
    Sample s;
    s.client = client, s.at = ms, s.state = state;
    return s;
}
std::string waits(unsigned state) { return state == 5 ? "; of the last level, a test is still there" : ""; }

void stalls() {
    Progress p;
    p.waits = &waits;
    p.observe(at(0, 13), false, &emit);
    p.observe(at(100, 14), false, &emit);
    for (std::uint64_t t = 200; t <= 30100; t += 500) p.observe(at(t, 5), false, &emit);
    check(!waiting("still waiting"), "nothing is said before 30 s");
    for (std::uint64_t t = 30200; t <= 90000; t += 500) p.observe(at(t, 5), false, &emit);
    check(waiting("still waiting: Starting server") == 1, "one line, however long it stays");
    check(waiting("; of the last level, a test is still there.") == 1, "with what it waits for");
    p.observe(at(90500, 9), false, &emit);
    p.observe(at(121000, 9), false, &emit);
    check(waiting("still waiting") == 2 && waiting("a test is still there") == 1, "another stage has nothing to add");
    p.observe(at(121500, 13), false, &emit);
    check(!p.running, "and the load ends");
    // A client made anew (the game can) is told of in the same way.
    p.observe(at(200000, 14, 2), false, &emit);
    p.observe(at(200500, 5, 2), false, &emit);
    p.observe(at(231000, 5, 2), false, &emit);
    check(waiting("a test is still there") == 2, "of another client too");
}

void what_is_left() {
    LastLevel left;
    check(still_there(left) == "its own server", "nothing of the level left: only its server can be");
    left.step = 1;
    check(still_there(left) == "its own server", "the registry was not asked yet, which comes after the server");
    left.bundles = true;
    check(still_there(left).starts_with("bundles"), "bundles told to go come before the registry");
    left = {.step = 2, .meshes = false, .textures = true};
    check(still_there(left).starts_with("streamed textures"), "textures");
    left.meshes = true;
    check(still_there(left).starts_with("streamed meshes and textures"), "both");
    left.textures = false;
    check(still_there(left).starts_with("streamed meshes,"), "meshes");
    left.meshes = false;
    check(still_there(left).find("other than mesh and texture streaming") != std::string_view::npos, "neither");
    left.step = 3;
    check(still_there(left) == "its memory", "the last step");
    left.step = 77;
    check(still_there(left).empty(), "a step the game does not have says nothing");
}
}

int main() {
    try {
        stalls();
        what_is_left();
        std::puts("level loading progress tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "level loading progress test failed: %s\n", error.what());
        return 1;
    }
}
