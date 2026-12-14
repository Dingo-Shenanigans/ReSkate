#include "Extension/Music/app_audio_source.h"
#include <atomic>
#include <cstdio>
#include <thread>

using dingosdk::app_audio::Ownership;
using dingosdk::app_audio::Source;

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        if (!ok) { std::printf("FAIL: %s\n", message); ++failures; }
    };

    {
        // From what is captured to the game's device.
        Ownership buffer;
        std::atomic<std::uint64_t> written{};
        check(buffer.source() == Source::capture && buffer.rate() == 48000, "the buffer is the capture's at first, at its rate");
        check(!buffer.turn(Source::device, written) && !buffer.turn(Source::youtube, written), "one who was not given the buffer gets no turn in it");
        {
            const auto capture = buffer.turn(Source::capture, written);
            check(capture && capture.rate() == 48000, "the capture's turn, at its rate");
            check(!buffer.turn(Source::capture, written), "no second writer while one is in it");
            // (The game gives the buffer over while the capture writes: not yet.)
            check(!buffer.give(Source::device, 44100) && buffer.source() == Source::capture && buffer.rate() == 48000, "given over while the capture writes: not yet, and it is the capture's still");
            check(!buffer.turn(Source::device, written), "the device's block while the capture is still writing: let go");
            check(capture.rate() == 48000, "the capture's block is at its own rate");
        }
        check(buffer.give(Source::device, 44100) && buffer.source() == Source::device && buffer.rate() == 44100, "given again on the next tick, the capture having left: the device's, with its rate");
        check(!buffer.turn(Source::capture, written), "the capture gets no turn after that");
        const auto device = buffer.turn(Source::device, written);
        check(device && device.rate() == 44100, "then the device's turn, at its rate");
    }
    {
        // And back: from the game's device to what is captured.
        Ownership buffer;
        std::atomic<std::uint64_t> written{};
        buffer.give(Source::device, 44100);
        check(!buffer.turn(Source::capture, written), "the buffer is the device's: what is captured is not written");
        {
            const auto device = buffer.turn(Source::device, written);
            check(device && device.rate() == 44100, "the device's turn");
            check(!buffer.give(Source::capture, 48000) && buffer.source() == Source::device, "given over while the device writes: not yet");
            check(!buffer.turn(Source::capture, written), "the capture's block while the device is still writing: let go");
        }
        check(buffer.give(Source::capture, 48000), "given again once the device has left");
        check(!buffer.turn(Source::device, written), "the device gets no turn after that");
        const auto capture = buffer.turn(Source::capture, written);
        check(capture && capture.rate() == 48000, "then the capture's turn, at its rate");
    }
    {
        // The device that takes itself for the player before the game has given it the buffer (a
        // song played on one Spotify had refused): nothing of its is written until it is given.
        Ownership buffer;
        std::atomic<std::uint64_t> written{};
        check(!buffer.turn(Source::device, written), "not given yet: the device's sound is let go");
        check(static_cast<bool>(buffer.turn(Source::capture, written)), "and the capture goes on writing");
        buffer.give(Source::device, 44100);
        check(static_cast<bool>(buffer.turn(Source::device, written)) && !buffer.turn(Source::capture, written), "given: the device writes, and the capture does not");
        // (YouTube Music is another that pushes: not the device's turn, nor the other way.)
        buffer.give(Source::youtube, 48000);
        check(!buffer.turn(Source::device, written) && static_cast<bool>(buffer.turn(Source::youtube, written)), "the buffer given to another that pushes: only that one");
        // A turn moved is one turn.
        auto first = buffer.turn(Source::youtube, written);
        {
            const auto moved = std::move(first);
            check(moved && !first && !buffer.turn(Source::youtube, written), "a turn handed on is still the one turn");
        }
        check(static_cast<bool>(buffer.turn(Source::youtube, written)), "and is let go of once");
    }
    {
        // Two writers at it, each sure the buffer is its own, while the game gives it back and
        // forth: never both in it, and each block written at the rate of the source whose turn it was.
        Ownership buffer;
        std::atomic<std::uint64_t> written{};
        std::atomic<bool> stop{}, inside{};
        std::atomic<int> together{}, wrong_rate{}, turns{};
        const auto writer = [&](Source source, unsigned rate) {
            while (!stop.load(std::memory_order_relaxed)) {
                if (const auto turn = buffer.turn(source, written)) {
                    if (inside.exchange(true)) ++together;
                    if (turn.rate() != rate) ++wrong_rate;
                    ++turns;
                    inside.store(false);
                }
            }
        };
        std::thread capture(writer, Source::capture, 48000u), device(writer, Source::device, 44100u);
        for (int i = 0; i < 20000; ++i) {
            buffer.give(i % 2 ? Source::capture : Source::device, i % 2 ? 48000u : 44100u);
            std::this_thread::yield();
        }
        stop.store(true);
        capture.join();
        device.join();
        check(together.load() == 0, "two writers were never in the buffer together");
        check(wrong_rate.load() == 0, "and none wrote at the other's rate");
        check(turns.load() > 0, "turns were taken");
    }
    {
        // From which frame the buffer's sound is its present source's (the second review of
        // 2026-12-12). The device is in the buffer with a block of 100 frames when the game
        // gives the buffer to the capture; it finishes, and then 480 frames are captured.
        Ownership buffer;
        std::atomic<std::uint64_t> written{};
        check(buffer.began() == 0, "the capture's from the first frame, at first");
        buffer.give(Source::device, 44100);
        check(buffer.began() == Ownership::not_begun, "given to the device: none of it is the device's until it writes");
        {
            const auto device = buffer.turn(Source::device, written);
            check(device && buffer.began() == 0, "the device's first turn: its sound begins where the buffer stood");
            // (While the device holds its turn: the buffer stays the device's, as does where its sound began.)
            check(!buffer.give(Source::capture, 48000) && buffer.source() == Source::device && buffer.began() == 0, "given to the capture while the device writes: not yet");
            check(!buffer.turn(Source::capture, written) && buffer.began() == 0, "nor does the capture get a turn, or anything begin for it");
            written.store(100); // (the device's last block, as store() leaves it)
        }
        check(buffer.give(Source::capture, 48000) && buffer.began() == Ownership::not_begun, "the device has left, and the buffer is given over: none of it is the capture's until it writes");
        {
            const auto capture = buffer.turn(Source::capture, written);
            check(capture && buffer.began() == 100, "the capture's first turn: its sound begins after the device's last block");
            written.store(580);
        }
        {
            const auto capture = buffer.turn(Source::capture, written);
            check(capture && buffer.began() == 100, "and stays there for its later turns");
        }
        buffer.give(Source::capture, 48000);
        check(buffer.began() == 100, "given to the one it already is (each tick of the game's): as it was");
        // The other order: the device has finished before the buffer is given over.
        Ownership after;
        std::atomic<std::uint64_t> count{};
        after.give(Source::device, 44100);
        {
            const auto device = after.turn(Source::device, count);
            count.store(100);
        }
        after.give(Source::capture, 48000);
        {
            const auto capture = after.turn(Source::capture, count);
            check(capture && after.began() == 100, "given over after the device's last block: the same");
        }
        // The one before gets no turn once the buffer is given over, and so is never the one
        // taken for the new source's first writer.
        after.give(Source::device, 44100);
        check(!after.turn(Source::capture, count) && after.began() == Ownership::not_begun, "the one before asks for a turn: none, and nothing begins for it");
    }
    {
        // The game gives the buffer over inside a writer's turn (the third review of
        // 2026-12-12): after the device has seen the buffer to be its own, and before it takes
        // where its sound begins. The device then writes 100 loud frames, and the capture 480.
        // (The device took the capture's beginning: 0, and its block was the capture's first.)
        Ownership buffer;
        std::atomic<std::uint64_t> written{};
        buffer.give(Source::device, 44100);
        {
            const auto device = buffer.turn(Source::device, written);
            written.store(50); // (an earlier block of the device's)
        }
        check(buffer.began() == 0, "the device's sound began at the first frame");
        bool given{true};
        {
            const auto device = buffer.turn(Source::device, written, [&] { given = buffer.give(Source::capture, 48000); });
            check(device && !given, "given over inside the device's turn: not yet, and the device has its turn");
            check(buffer.source() == Source::device && buffer.began() == 0, "the buffer is the device's still, its sound from where it began");
            check(!buffer.turn(Source::capture, written), "and the capture gets no turn in it");
            written.store(150); // (the device's block of 100)
        }
        check(buffer.give(Source::capture, 48000) && buffer.began() == Ownership::not_begun, "given on the next tick: the capture's, with none of its sound yet");
        check(!buffer.turn(Source::device, written) && buffer.began() == Ownership::not_begun, "the device's next block gets no turn, and takes nothing");
        {
            const auto capture = buffer.turn(Source::capture, written);
            check(capture && buffer.began() == 150, "the capture's first block: its sound begins after all of the device's");
            written.store(630);
        }
        check(buffer.began() == 150, "and stays there");
        // The same on the device's very first turn, when none of its sound has begun yet.
        Ownership first;
        std::atomic<std::uint64_t> count{40};
        first.give(Source::device, 44100);
        {
            const auto device = first.turn(Source::device, count, [&] { given = first.give(Source::capture, 48000); });
            check(device && !given && first.began() == 40, "inside the device's first turn: its own beginning is taken, not the capture's");
            count.store(140);
        }
        first.give(Source::capture, 48000);
        {
            const auto capture = first.turn(Source::capture, count);
            check(capture && first.began() == 140, "and the capture's begins after it");
        }
        // Given to the one it already is: no turn is needed, a writer in it or not.
        {
            const auto capture = first.turn(Source::capture, count);
            check(first.give(Source::capture, 48000) && first.began() == 140, "given to the one it is, while that one writes: as it was");
        }
    }

    if (failures == 0) std::printf("app_audio_source: all passed\n");
    return failures == 0 ? 0 : 1;
}
