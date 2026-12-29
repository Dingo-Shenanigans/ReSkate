// The profiler window's Plugins tab: what each plugin costs, its last two minutes, and the CSV export.
#include "overlay_internal.h"
#include "perf_overlay.h"
#include "skate_style.h"
#include "Engine/Core/Log/logging.h"
#include "Extension/Plugins/plugin_usage.h"
#include <algorithm>
#include <cmath>
#include <format>

namespace dingosdk::overlay::detail {
namespace {
namespace skate = dingosdk::skate_theme;
using plugin_usage::Plugin;
using plugin_usage::Second;

std::vector<float> figures(const Plugin& plugin, float Second::*figure) { // one figure of each second, for a graph
    std::vector<float> values;
    for (const auto& second : plugin.seconds) values.push_back(second.*figure);
    return values;
}

void table_row(const Plugin& plugin, std::string& selected) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    const bool open = selected == plugin.id;
    if (ImGui::Selectable(plugin.id.c_str(), open, ImGuiSelectableFlags_SpanAllColumns)) selected = open ? std::string{} : plugin.id;
    ImGui::TableNextColumn();
    if (plugin.seconds.empty()) {
        ImGui::TextColored(ImColor(plugin.state == "stopped" ? skate::danger : skate::grey_text), "%s", plugin.state.c_str());
        return;
    }
    const auto& last = plugin.seconds.back();
    ImGui::TextColored(ImColor(last.ms > plugin.budget_ms ? skate::danger : last.ms > plugin.budget_ms * 0.75f ? skate::warning : skate::white),
        "%.3f", last.ms);
    ImGui::TableNextColumn(); ImGui::Text("%.2f", std::ranges::max(plugin.seconds, {}, &Second::longest_ms).longest_ms);
    ImGui::TableNextColumn(); ImGui::Text("%.1f", last.memory_mb);
}

void details(const Plugin& plugin, float scale) {
    ImGui::Separator();
    ImGui::TextUnformatted(plugin.id.c_str());
    if (!plugin.reason.empty()) ImGui::TextWrapped("%s: %s", plugin.state.c_str(), plugin.reason.c_str());
    if (plugin.seconds.empty()) return;
    ImGui::TextDisabled("Took %.1f ms to load. Holds %.1f MB of clips and sounds besides its memory.", plugin.load_ms,
        plugin.seconds.back().assets_mb);
    const auto ms = figures(plugin, &Second::ms), memory = figures(plugin, &Second::memory_mb);
    const auto on_ms = perf_graph(std::format("Time a tick, last {} s: up to {:.3f} ms", ms.size(), std::ranges::max(ms)).c_str(), ms,
        plugin.budget_ms, 80 * scale, true);
    const auto on_memory = perf_graph(std::format("Memory: up to {:.2f} MB", std::ranges::max(memory)).c_str(), memory,
        plugin.memory_limit_mb, 50 * scale, true);
    if (const auto at = on_ms ? on_ms : on_memory) {
        const auto& second = plugin.seconds[*at];
        ImGui::SetTooltip("%zu s ago\n%.3f ms a tick, longest %.2f ms\n%.2f MB", ms.size() - 1 - *at, second.ms, second.longest_ms,
            second.memory_mb);
    }
}
}

void draw_perf_plugins(float scale) {
    static std::string selected;
    const auto plugins = plugin_usage::latest();
    if (plugins->empty()) { ImGui::TextDisabled("No plugins. A plugin is a mod in Mods with a reskate-plugin.json."); return; }
    const auto sum = plugin_usage::totals(*plugins);
    ImGui::Text("All plugins: %.3f ms a tick, %.1f MB", sum.ms, sum.memory_mb);
    ImGui::SameLine();
    if (ImGui::SmallButton("Export CSV")) plugin_usage::start_export(logging::status().directory);
    const auto exported = plugin_usage::last_export();
    if (exported.failed) ImGui::TextColored(ImColor(skate::danger), "The file could not be written.");
    else if (exported.writing) ImGui::TextDisabled("Saving...");
    else if (!exported.path.empty()) perf_file("Saved", exported.path);
    const auto& limits = plugins->front();
    ImGui::TextDisabled("Click a plugin for its last two minutes. One that %sgoes over %.0f MB is stopped.",
        std::isinf(limits.budget_ms) ? "" : std::format("stays over {:.0f} ms a tick or ", limits.budget_ms).c_str(), limits.memory_limit_mb);
    const auto open = std::ranges::find(*plugins, selected, &Plugin::id);
    const float height = open == plugins->end() ? 0 : std::max(0.0f, ImGui::GetContentRegionAvail().y * 0.5f); // 0: all that is left
    if (ImGui::BeginTable("##plugins", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
            ImVec2(0, height))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Plugin", ImGuiTableColumnFlags_WidthStretch, 3.0f);
        for (const char* name : {"ms a tick", "longest ms", "memory MB"})
            ImGui::TableSetupColumn(name, ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableHeadersRow();
        for (const auto& plugin : *plugins) table_row(plugin, selected);
        ImGui::EndTable();
    }
    if (open != plugins->end()) details(*open, scale);
}
}
