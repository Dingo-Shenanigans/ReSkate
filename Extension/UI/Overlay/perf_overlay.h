// The pieces the profiler window's tabs share (perf_overlay.cpp), and the tabs with a file of their own.
#pragma once
#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>

namespace dingosdk::overlay::detail {
// Bars against a budget's line, scaled to the largest value with `fit`. Returns the bar the pointer is on.
std::optional<std::size_t> perf_graph(const char* label, std::span<const float> values, float budget, float height, bool fit = false);
void perf_file(const char* label, const std::filesystem::path& path); // a written file, with a button that copies its path
void draw_perf_plugins(float scale); // the Plugins tab (perf_plugins.cpp)
}
