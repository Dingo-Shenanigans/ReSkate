#include "../plugin_stream_wave.h"
#include "../plugin_vorbis.h"
#include "ogg_fixture.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <vector>

using Bytes = std::vector<std::uint8_t>;
namespace fs = std::filesystem;

// Each page's checksum as what it holds has it.
void put_sums_right(Bytes& file) {
    for (std::size_t page = 0; page + 27 <= file.size();) {
        std::size_t size = 27 + std::size_t{file[page + 26]};
        for (std::size_t i = 0; i < file[page + 26]; ++i) size += file[page + 27 + i];
        std::fill_n(file.begin() + static_cast<std::ptrdiff_t>(page) + 22, 4, std::uint8_t{});
        std::uint32_t sum = 0;
        for (std::size_t i = 0; i < size; ++i) {
            sum ^= std::uint32_t{file[page + i]} << 24;
            for (int bit = 0; bit < 8; ++bit) sum = sum & 0x80000000u ? (sum << 1) ^ 0x04c11db7u : sum << 1;
        }
        for (std::size_t i = 0; i < 4; ++i) file[page + 22 + i] = static_cast<std::uint8_t>(sum >> (8 * i));
        page += size;
    }
}
// The tone with blocks of two sizes, all of them the long one, of which its first two are said to lie beside a short one on
// the sides in `first` and `second` (bit 1 the one before, bit 2 the one after). What it holds is no tone any more, but a file
// may say so: its first blocks then hold less than the decoder reckons. Its page's checksums are put right.
Bytes uneven_tone(std::uint8_t sizes, std::uint8_t first, std::uint8_t second) {
    constexpr std::size_t sizes_at = 56, blocks_at = 2706, second_at = 2725; // (in ogg_fixture.h's file)
    Bytes file(std::begin(ogg_tone), std::end(ogg_tone));
    file[sizes_at] = sizes;
    // (The last thing the headers hold, before the last page's own 44 bytes: the one mode, its first bit for the long size, 41
    // bits before the bit they end with.)
    const std::size_t last = blocks_at - 44 - 1;
    std::size_t end = last * 8 + 7;
    while (!(file[end / 8] >> (end % 8) & 1)) --end;
    file[(end - 41) / 8] |= static_cast<std::uint8_t>(1u << ((end - 41) % 8));
    file[blocks_at] = static_cast<std::uint8_t>((file[blocks_at] & ~7u) | first);
    file[second_at] = static_cast<std::uint8_t>((file[second_at] & ~7u) | second);
    put_sums_right(file);
    return file;
}

// The tone as if cut out of a longer file where a long block comes before short ones: the headers name a second mode, the
// long one, and only the first block is of it. The short blocks are too short to give any sound until there are some of them.
Bytes cut_tone() {
    constexpr std::size_t sizes_at = 56, blocks_at = 2706, last_page = blocks_at - 44;
    Bytes file(std::begin(ogg_tone), std::end(ogg_tone));
    file[sizes_at] = 0xb8; // (256 and 2048)
    const auto bit = [&](std::size_t at) { return file[at / 8] >> (at % 8) & 1; };
    const auto set = [&](std::size_t at, int to) {
        file[at / 8] = static_cast<std::uint8_t>((file[at / 8] & ~(1u << (at % 8))) | static_cast<unsigned>(to) << (at % 8));
    };
    std::size_t end = last_page * 8 - 1; // (the bit the headers end with; before it the one mode, 41 bits, and how many, 6)
    while (!bit(end)) --end;
    const auto mode = end - 41;
    const auto more = (end + 41) / 8 + 1 - last_page;
    file.insert(file.begin() + static_cast<std::ptrdiff_t>(last_page), more, std::uint8_t{});
    for (std::size_t i = 0; i < 41; ++i) set(mode + 41 + i, bit(mode + i));
    set(mode - 6, 1);
    set(mode + 41, 1);
    set(mode + 82, 1);
    // (The page the headers end in is that much longer.)
    std::size_t page = 0, next = 0;
    while (next < last_page) {
        page = next;
        next += 27 + std::size_t{file[page + 26]};
        for (std::size_t i = 0; i < file[page + 26]; ++i) next += file[page + 27 + i];
    }
    file[page + 26 + file[page + 26]] += static_cast<std::uint8_t>(more);
    const auto sizes = last_page + more + 27;
    auto at = blocks_at + more;
    for (std::size_t i = 0; i < 17; ++i) {
        if (i) set(at * 8 + 1, 0);
        else file[at] = static_cast<std::uint8_t>((file[at] & ~15u) | 2u);
        at += file[sizes + i];
    }
    put_sums_right(file);
    return file;
}

int main() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto file = fs::temp_directory_path() / ("reskate-pcm-" + std::to_string(stamp) + ".wav");
    const Bytes stereo{'R','I','F','F',40,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,
        1,0,2,0,0x44,0xac,0,0,0x10,0xb1,2,0,4,0,16,0,'d','a','t','a',4,0,0,0,1,2,3,4};
    const auto open = [&](const Bytes& bytes) {
        std::ofstream out(file, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        out.close();
        if (!out) throw std::runtime_error("writing fixture failed");
        std::string error;
        return dingosdk::plugins::open_stream_wave(file, error);
    };
    auto wave = open(stereo);
    bool ok = wave && wave->rate == 44100 && wave->channels == 2 && wave->frames() == 1 &&
        std::equal(wave->pcm.begin(), wave->pcm.end(), stereo.end() - 4, stereo.end());
    wave.reset();
    auto padded = stereo;
    padded.insert(padded.end(), {'J','U','N','K',1,0,0,0,42,0});
    padded[4] += 10;
    ok &= static_cast<bool>(open(padded));
    padded.pop_back();
    --padded[4];
    ok &= !open(padded);
    auto trailing = stereo;
    trailing.push_back(42);
    ++trailing[4];
    ok &= !open(trailing);
    auto duplicate = stereo;
    duplicate.insert(duplicate.begin() + 36, {'d','a','t','a',0,0,0,0});
    duplicate[4] += 8;
    ok &= !open(duplicate);
    if (!ok) std::cerr << "file-backed PCM regression\n";

    // An Ogg file: told as it is, and decoded to the tone it holds, from anywhere in it, to its end and no further.
    const Bytes tone(std::begin(ogg_tone), std::end(ogg_tone));
    wave = open(tone);
    bool ogg = wave && wave->rate == 8000 && wave->channels == 1 && wave->frames() == 4000 && wave->pcm.empty() && wave->ogg.size() == tone.size();
    std::string why;
    std::vector<std::int16_t> all(5000);
    if (const auto sound = ogg ? dingosdk::plugins::Vorbis::open(wave->ogg, why) : nullptr) {
        std::size_t made = 0;
        while (const auto got = sound->read(std::span(all).subspan(made, std::min<std::size_t>(all.size() - made, 333)))) made += got;
        ogg &= made == 4000 && !sound->read(all);
        double worst = 0;
        for (std::size_t i = 100; i < 3900; ++i)
            if (i < 1800 || i > 2400) // (the step between its halves is blurred, as Vorbis does)
                worst = std::max(worst, std::abs(all[i] / 32768.0 - (i < 2000 ? 0.5 : 0.2) * std::sin(2 * 3.14159265358979 * 440 * static_cast<double>(i) / 8000)));
        ogg &= worst < 0.05;
        // (From a place kept, as a loop turns, as often as it does: from the next sample on, the very same.)
        for (const std::uint32_t from : {0u, 1u, 256u, 700u, 2048u, 3999u, 4000u}) {
            const auto again = dingosdk::plugins::Vorbis::open(wave->ogg, why);
            std::vector<std::int16_t> part(4000);
            ogg &= again && !again->kept() && !again->back();
            if (!again) break;
            for (std::size_t got = 0; got < from;) {
                const auto n = again->read(std::span(part).subspan(0, from - got));
                if (!n) return std::cerr << "Ogg music ends early\n", 1;
                got += n;
            }
            again->keep();
            for (const std::size_t most : {4000u, 77u, 4000u}) {
                std::size_t got = 0;
                while (const auto n = again->read(std::span(part).subspan(got, std::min(most, part.size() - got)))) got += n;
                ogg &= got == 4000 - from && std::equal(part.begin(), part.begin() + static_cast<std::ptrdiff_t>(got), all.begin() + from) && again->back();
            }
        }
        // A loop, of a few frames or of many, in blocks of any size: the tone to its end, and on from its start again without a
        // frame too many or too few.
        const std::atomic<bool> stop{}, stopped{true};
        for (const auto& [first, end] : {std::pair{0u, 1u}, {0u, 4000u}, {700u, 701u}, {700u, 707u}, {700u, 1500u}, {2000u, 3999u}, {3990u, 4000u}})
            for (const std::size_t room : {1u, 5u, 64u, 800u, 3200u}) {
                const auto again = dingosdk::plugins::Vorbis::open(wave->ogg, why);
                if (!again) return std::cerr << "Ogg music does not open again\n", 1;
                dingosdk::plugins::VorbisRun run(*again, true, first, end);
                std::vector<std::int16_t> block(room);
                bool more = true;
                std::size_t at = 0;
                for (int blocks = 0; blocks < 12 || at < 9000; ++blocks, at += room) {
                    ogg &= run.read(block, more, stop) == room && more;
                    for (std::size_t i = 0; i < room; ++i)
                        ogg &= block[i] == all[at + i < end ? at + i : first + (at + i - first) % (end - first)];
                    if (!ogg) break;
                }
                ogg &= run.read(block, more, stopped) == 0 && more;
            }
        // And played once: to its end, and no more after it.
        const auto once = dingosdk::plugins::Vorbis::open(wave->ogg, why);
        if (!once) return std::cerr << "Ogg music does not open again\n", 1;
        dingosdk::plugins::VorbisRun run(*once, false, 0, 4000);
        std::vector<std::int16_t> block(3000);
        bool more = true;
        ogg &= run.read(block, more, stop) == 3000 && more && run.read(block, more, stop) == 1000 && !more;
    } else {
        ogg = false;
    }
    wave.reset();
    // Cut short or damaged anywhere: refused, or played as far as it goes, and never read past.
    for (std::size_t size = 44; size < tone.size(); size += 97) {
        const Bytes cut(tone.begin(), tone.begin() + static_cast<std::ptrdiff_t>(size));
        if (const auto sound = dingosdk::plugins::Vorbis::open(cut, why))
            while (sound->read(all)) {}
    }
    for (std::size_t at = 4; at < tone.size(); at += 7) {
        auto hurt = tone;
        hurt[at] ^= 0x5a;
        if (const auto sound = dingosdk::plugins::Vorbis::open(hurt, why)) {
            std::size_t total = 0;
            for (std::size_t got; (got = sound->read(all)) != 0;) total += got * sound->channels();
            ogg &= total <= static_cast<std::size_t>(sound->frames()) * sound->channels();
            sound->keep();
            ogg &= sound->back() && !sound->read(all);
        }
    }
    // Blocks that hold less than the file says: nothing is written outside what is asked for, from wherever it is read.
    std::size_t uneven = 0, total = 0;
    for (const std::uint8_t sizes : {std::uint8_t{0x98}, std::uint8_t{0xa9}, std::uint8_t{0xb9}})
        for (std::uint8_t sides = 0; sides < 16; ++sides) {
            const auto odd = uneven_tone(sizes, static_cast<std::uint8_t>((sides & 3) * 2), static_cast<std::uint8_t>((sides >> 2) * 2));
            const auto sound = dingosdk::plugins::Vorbis::open(odd, why);
            if (!sound) continue;
            ++uneven;
            constexpr std::size_t guard = 4096, asked = 600;
            constexpr std::int16_t untouched = 0x5a5a;
            for (bool more = true; more;) {
                std::vector<std::int16_t> part(guard + asked + guard, untouched);
                sound->keep();
                more = sound->read(std::span(part).subspan(guard, 1 + total++ % asked)) != 0;
                ogg &= sound->back();
                more = sound->read(std::span(part).subspan(guard, asked)) != 0 && more;
                const auto same = [&](auto first, auto last) { return std::all_of(first, last, [](std::int16_t v) { return v == untouched; }); };
                ogg &= same(part.begin(), part.begin() + guard) && same(part.end() - guard, part.end());
            }
        }
    ogg &= uneven == 48;
    // Cut out of a longer file: its first blocks give no sound of their own, and it is not at its end for that.
    const auto cut = cut_tone();
    if (const auto sound = dingosdk::plugins::Vorbis::open(cut, why)) {
        sound->keep();
        const auto first = sound->read(all);
        ogg &= first && sound->back() && sound->read(all) == first;
    } else {
        ogg = false;
    }
    ogg &= !open(Bytes(64, 'O')) && !dingosdk::plugins::Vorbis::open(Bytes{'O', 'g', 'g', 'S'}, why) && !why.empty();
    if (!ogg) std::cerr << "Ogg music regression\n";
    ok &= ogg && fs::remove(file);
    return ok ? 0 : 1;
}
