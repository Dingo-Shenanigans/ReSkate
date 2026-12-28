#pragma once
#include <cstdint>

namespace dingosdk::game::build::v20260929::placement_tool {
// Supported SHA-256 fbce74d5e28ef525dbba2cb4adbebc13405bdbd88f31bc940bca45e4ae88b8f9.
// The game's UI model of its object placement tool, which Quick Drop and Build Kit share
// (UI/Features/BuildKit/BuildKitGrabberDataModel), by its TypeNameHash. It has one root, there from
// the level's start on.
inline constexpr std::uint32_t model = 0xb4052d6b;
// IsQuickDropActive, a bool. Despite its name it is the tool's: the game's data describes it as set
// where the tool's data provider begins and cleared where it ends.
inline constexpr std::uint32_t active = 0xe2c82e0e;
}
