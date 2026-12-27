#include "Launcher/background.h"
#include "Launcher/memory_advice.h"
#include "Launcher/texture_retirement.h"

#include <limits>
#include <iostream>
#include <stdexcept>

using namespace dingosdk;

namespace {
void expect(bool value, const char* reason) {
    if (!value) throw std::runtime_error(reason);
}

void texture_waits_for_current_frame() {
    launcher_gui::detail::TextureRetirement slot;
    slot.release();
    expect(!slot.complete(20), "completed uploads and earlier frames cannot free a texture referenced by unsent draw data");
    slot.submitted(21);
    expect(!slot.complete(20), "the texture remains valid while its last frame is on the GPU");
    expect(slot.complete(21), "the descriptor can be reused after that frame");
    slot.submitted(22);
    expect(slot.complete(21), "later unrelated frames do not extend the retirement");
    expect(!slot.complete(std::numeric_limits<std::uint64_t>::max()), "device removal is not fence completion");
}

void memory_advice_for_the_game() {
    using launcher_app::PcMemory;
    using launcher_app::memory_advice;
    constexpr auto gb = [](double value) { return static_cast<std::uint64_t>(value * (1ull << 30)); };
    const auto says = [](const PcMemory& pc, std::string_view words) { return memory_advice(pc).find(words) != std::string::npos; };
    expect(memory_advice({gb(31.8), gb(36), gb(27)}).empty(), "a PC with room for the game hears nothing");
    expect(says({gb(7.8), gb(24), gb(18)}, "8 GB of RAM and room for 24 GB"), "too little RAM");
    expect(says({gb(15.5), gb(16.5), gb(12)}, "room for 17 GB"), "too small a page file");
    expect(says({gb(15.5), gb(24), gb(12.9)}, "has 13 GB of its memory and page file free"), "large enough, but other apps have too much of it");
    expect(memory_advice({gb(15.5), gb(24), gb(14)}).empty(), "with 14 GB free there is enough");
    expect(memory_advice({gb(15.5), gb(24), 0}).empty(), "how much is free is not known");
    // The same under Wine. A Steam Deck: 16 GB, 1 GB of it set aside for the GPU, and 1 GB of swap.
    using enum launcher_app::HostSystem;
    const PcMemory deck{gb(14.5), gb(15.5), gb(13), wine_linux}, mac{gb(16), gb(17), 0, wine_macos};
    expect(says(deck, "15 GB of RAM and room for 16 GB with its swap;") && says(deck, "Close other apps, make the swap file bigger, and use"),
           "a Steam Deck as it comes");
    expect(memory_advice({gb(14.5), gb(30.5), gb(28), wine_linux}).empty(), "a Steam Deck with a swap file of 16 GB");
    expect(says({gb(14.5), gb(22.5), gb(12.9), wine_linux}, "13 GB of its memory and swap free") &&
           says({gb(14.5), gb(22.5), gb(12.9), wine_linux}, "before you play, make the swap file bigger, and use"), "too much in use on Linux");
    expect(says(mac, "room for 17 GB with its swap;") && says(mac, "Close other apps, and use fewer mods."), "a Mac sees to its swap itself");
    for (const PcMemory pc : {deck, mac, PcMemory{gb(14.5), gb(22.5), gb(12.9), wine_linux}})
        expect(!says(pc, "Windows") && !says(pc, "page file"), "nothing of Windows' under Wine");
    expect(says({gb(7.8), gb(24), gb(18)}, "let Windows manage the page file size, and use fewer mods."), "Windows' own as before");
}

void launcher_background_preference() {
    using namespace launcher_gui::detail;
    expect(parse_background("") == BackgroundMode::legacy, "older settings keep file override migration");
    expect(parse_background("unknown") == BackgroundMode::shuffle, "unknown image uses the rotation");
    for (const auto& candidate : background_options)
        expect(parse_background(candidate.key) == candidate.mode, "background setting round-trip");
    expect(background_option(BackgroundMode::original).resource != nullptr, "the original background is available as a fallback");
    expect(!background_option(BackgroundMode::shuffle).resource, "shuffle uses saved images");
    expect(!background_option(BackgroundMode::custom).resource, "custom image comes from disk");

    BackgroundImages library;
    library.restore_selection(L"C:/photos/old.jpg");
    expect(library.saved.size() == 1 && library.selected == library.saved[0], "migrate a previously saved custom photo");
    expect(library.add(L"C:/photos/new.png") && !library.add(L"C:/photos/./new.png") && !library.add(L"c:/Photos/NEW.png"),
        "ignore duplicate paths with different spelling or capitalisation");
    library.restore_selection(L"c:/PHOTOS/new.png");
    expect(library.saved.size() == 2 && library.selected == library.saved[1], "use the saved spelling when choosing a photo");
    library.restore_selection({});
    expect(library.selected.empty() && library.saved.size() == 2, "fallback can clear the selection while keeping saved photos");
    library.restore_selection(L"C:/photos/new.png");
    expect(!library.remove(L"C:/photos/old.jpg") && library.saved.size() == 1 && !library.selected.empty(),
        "removing another photo leaves the current choice");
    expect(library.remove(L"C:/photos/new.png") && library.saved.empty() && library.selected.empty(),
        "removing the current photo clears the fixed selection");
}
}

int main() {
    try {
        memory_advice_for_the_game();
        launcher_background_preference();
        texture_waits_for_current_frame();
        std::cout << "Launcher options tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
