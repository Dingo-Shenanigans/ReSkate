#include "Launcher/background.h"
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
        launcher_background_preference();
        texture_waits_for_current_frame();
        std::cout << "Launcher options tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
