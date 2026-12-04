#pragma once

#include "gui_renderer.h"

#include <deque>

namespace dingosdk::launcher_gui::detail {

// Preserve atlas indices and keep the pixels until the renderer can accept them.
inline void upload_thumbnail_atlases(Renderer& renderer, UINT width,
    std::deque<std::vector<unsigned char>>& pending, std::vector<ImTextureID>& atlases) {
    while (!pending.empty()) {
        const auto uploaded = renderer.try_upload_texture(pending.front(), width, width);
        if (!uploaded) return;
        atlases.push_back(*uploaded);
        pending.pop_front();
    }
}

}
