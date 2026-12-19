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
        for (const std::uint32_t from : {0u, 1u, 700u, 2048u, 3999u}) {
            std::vector<std::int16_t> part(200);
            const auto count = std::min<std::size_t>(part.size(), 4000 - from);
            ogg &= sound->seek(from);
            std::size_t got = 0;
            while (const auto n = sound->read(std::span(part).subspan(got))) got += n;
            ogg &= got == count;
            for (std::size_t i = 0; i < count; ++i) ogg &= std::abs(part[i] - all[from + i]) <= 1;
        }
        // (And with a part of the block before still unread, as a loop turns.)
        for (const std::uint32_t from : {0u, 256u, 700u}) {
            std::vector<std::int16_t> part(200), before(77);
            ogg &= sound->seek(2000) && sound->read(before) == before.size() && sound->seek(from) && sound->read(part) == part.size();
            for (std::size_t i = 0; i < part.size(); ++i) ogg &= std::abs(part[i] - all[from + i]) <= 1;
        }
        ogg &= !sound->seek(4000);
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
            sound->seek(sound->frames() / 2);
            sound->read(all);
        }
    }
    // Blocks that hold less than the file says: nothing is written outside what is asked for, from wherever it is read.
    std::size_t uneven = 0;
    for (const std::uint8_t sizes : {std::uint8_t{0x98}, std::uint8_t{0xa9}, std::uint8_t{0xb9}})
        for (std::uint8_t sides = 0; sides < 16; ++sides) {
            const auto odd = uneven_tone(sizes, static_cast<std::uint8_t>((sides & 3) * 2), static_cast<std::uint8_t>((sides >> 2) * 2));
            const auto sound = dingosdk::plugins::Vorbis::open(odd, why);
            if (!sound) continue;
            ++uneven;
            constexpr std::size_t guard = 4096, asked = 600;
            constexpr std::int16_t untouched = 0x5a5a;
            for (std::uint32_t from = 0; from < sound->frames(); from += from < 1200 ? 7 : 101) {
                if (!sound->seek(from)) continue;
                std::vector<std::int16_t> part(guard + asked + guard, untouched);
                sound->read(std::span(part).subspan(guard, asked));
                const auto same = [&](auto first, auto last) { return std::all_of(first, last, [](std::int16_t v) { return v == untouched; }); };
                ogg &= same(part.begin(), part.begin() + guard) && same(part.end() - guard, part.end());
            }
        }
    ogg &= uneven == 48;
    ogg &= !open(Bytes(64, 'O')) && !dingosdk::plugins::Vorbis::open(Bytes{'O', 'g', 'g', 'S'}, why) && !why.empty();
    if (!ogg) std::cerr << "Ogg music regression\n";
    ok &= ogg && fs::remove(file);
    return ok ? 0 : 1;
}
