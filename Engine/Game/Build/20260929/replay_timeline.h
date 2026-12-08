#pragma once
#include <cstdint>

namespace dingosdk::game::build::v20260929::replay_timeline {
// Supported SHA-256 fbce74d5e28ef525dbba2cb4adbebc13405bdbd88f31bc940bca45e4ae88b8f9.
// The replay editor's timeline in the game's UI models (`ui dump`, 2026-11-16; Extension/ReplayKeyframes/replay_editor.cpp
// reads it): a root of schema root_schema lists the editor's widgets (widgets: a StackViewModel's Items, as hud_corner.h
// has them), each holding (slot, then binding) a reference to its own model. The timeline's model is the one with a
// length: the replay's length in seconds (a double), and three shares of it (floats): the trim's start and end, and the
// playhead.
inline constexpr std::uint32_t root_schema = 0xd71ee0a1;
inline constexpr std::uint32_t widgets = 0x61742cb4;
inline constexpr std::uint32_t slot = 0x716496c8, binding = 0x25e4d6c8, reference = 0xecfbf5f3;
inline constexpr std::uint32_t length = 0x3e6bd625, trim_from = 0xadb99775, trim_to = 0xa2df9b3b, playhead = 0x50b950bb;
}
