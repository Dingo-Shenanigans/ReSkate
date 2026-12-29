// When the game gets the tables of contents a live merge wrote (pending_tables.h): between two levels, never while
// one is being played, loaded or left.
#include "Extension/Assets/pending_tables.h"
#include "Extension/Assets/pending_levels.h"
#include <cstdio>
#include <stdexcept>
#include <string_view>

namespace {
using namespace dingosdk::live_mods;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

PendingTable table(std::string_view superbundle, char mark, unsigned before = waiting_for_server) {
    return {std::string(superbundle), std::vector<char>(4, mark), before};
}
MergedTables merge(char mark, unsigned before = waiting_for_server) {
    return {table("Win32/globals", mark, before), table("Win32/items", mark)};
}
bool is(const std::vector<PendingTable>& taken, std::string_view superbundle, char mark) {
    return std::ranges::any_of(taken, [&](const PendingTable& t) {
        return t.superbundle == superbundle && t.bytes == std::vector<char>(4, mark);
    });
}

// A level load as the logs show it, from the level being played to the next one.
void between_levels() {
    PendingTables p;
    p.keep(merge('a'));
    for (const unsigned next : {13u, 21u, 22u, 14u, 5u})
        check(p.take(next).empty(), "nothing while the last level is played, left, or still there");
    const auto taken = p.take(6);
    check(taken.size() == 2 && is(taken, "Win32/globals", 'a') && is(taken, "Win32/items", 'a'), "both once it is gone");
    for (const unsigned next : {7u, 8u, 9u, 10u, 11u, 12u, 13u, 14u, 5u, 6u}) check(p.take(next).empty(), "and only once");
}

// A merge that ends while a level loads is too late for it.
void during_a_load() {
    PendingTables p;
    p.keep(merge('a'));
    for (const unsigned next : {7u, 8u, 9u, 10u, 11u, 12u, 13u}) check(p.take(next).empty(), "not in the middle of a load");
    for (const unsigned next : {0u, 1u, 2u, 3u, 4u, 24u, 25u}) check(p.take(next).empty(), "nor on the way out or at the title screen");
    check(p.take(5).empty() && is(p.take(6), "Win32/items", 'a'), "the next load gets it");
}

// The loading screen is chosen in "Starting server", so a new one's table cannot wait until that is over.
void a_new_loading_screen() {
    PendingTables p;
    p.keep(merge('a', starting_server));
    const auto first = p.take(5);
    check(first.size() == 1 && is(first, "Win32/globals", 'a'), "the loading screen's comes first");
    const auto second = p.take(6);
    check(second.size() == 1 && is(second, "Win32/items", 'a'), "the other when nothing is left");
    // Kept once "Starting server" had begun.
    p.keep(merge('c', starting_server));
    check(is(p.take(6), "Win32/globals", 'c'), "one that came late for it goes in with the rest");
}

void reading_a_second_merge() {
    for (const bool fail : {false, true}) {
        PendingTables p;
        p.keep(merge('a'));
        auto second = read_tables([&](std::string_view name) {
            if (name == "Win32/items") {
                const auto due = p.take(waiting_for_server);
                check(is(due, "Win32/globals", 'a') && is(due, "Win32/items", 'a'), "neither table changes during the read");
                if (fail) return std::vector<char>{};
            }
            return std::vector<char>(4, 'b');
        });
        if (second) p.keep(std::move(*second));
        const auto due = p.take(waiting_for_server);
        check(fail ? due.empty() : is(due, "Win32/globals", 'b') && is(due, "Win32/items", 'b'),
              "the next load gets both new tables or neither after a read failure");
    }
}

void applied_during_transition() {
    for (const auto before : {starting_server, waiting_for_server}) {
        PendingTables p;
        p.keep(merge('a', before));
        const auto first = p.take(starting_server);
        p.keep(merge('b', starting_server));
        check(p.take(starting_server).empty(), "a repeated state does not start another merge");
        const auto second = p.take(waiting_for_server);
        check(first.size() + second.size() == 2 && is(second, "Win32/items", 'a') &&
              is(before == starting_server ? first : second, "Win32/globals", 'a'), "both stages use the first merge");
        check(is(p.take(starting_server), "Win32/globals", 'b') && is(p.take(waiting_for_server), "Win32/items", 'b'),
              "the intervening merge stays together for the next level");
    }
}

void manifests() {
    PendingLevels levels;
    check(levels.keep({"first.json"}, true), "a reload is requested");
    const auto first = levels.current();
    check(first && first->reload && first->paths.front() == "first.json", "the manifest and reload go together");
    // The read threw before finish: the next tick can try the same paths again.
    check(levels.current() == first, "an interrupted update leaves the manifests pending");
    check(levels.keep({"second.json"}, false), "a later apply still reports the outstanding reload");
    check(!levels.finish(first), "a late read cannot take a newer apply's place");
    const auto second = levels.current();
    check(second && second->reload && second->paths.front() == "second.json", "the last paths keep the outstanding reload");
    check(levels.finish(second) && !levels.current() && !levels.finish(second), "only one tick accepts the result");
    check(!levels.keep({}, false), "a completed reload is no longer reported");
    const auto empty = levels.current();
    check(empty && empty->paths.empty() && !empty->reload && levels.finish(empty), "removing every map is an update too");
}

void applied_again() {
    PendingTables p;
    p.keep(merge('a', starting_server));
    p.keep(merge('c'));
    const auto first = p.take(5);
    check(first.size() == 1 && is(first, "Win32/globals", 'c'), "the last merge's, as soon as the one it replaces was needed");
    const auto second = p.take(6);
    check(second.size() == 1 && is(second, "Win32/items", 'c'), "of every table");
    p.keep(merge('e'));
    check(p.take(5).empty() && is(p.take(6), "Win32/globals", 'e'), "once the game has it, the next one can wait again");
}
}

int main() {
    try {
        between_levels();
        during_a_load();
        a_new_loading_screen();
        applied_again();
        reading_a_second_merge();
        applied_during_transition();
        manifests();
        std::puts("pending tables tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "pending tables test failed: %s\n", error.what());
        return 1;
    }
}
