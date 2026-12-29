#include "gui_internal.h"

#include "Engine/Vfs/board_shapes.h"
#include "Engine/Vfs/mod_catalog.h"
#include "Engine/Vfs/mod_vram.h"

#include "Engine/Core/Log/logging.h"

#include <algorithm>
#include <fstream>

// MY MODS: how much video memory each mod can take, said on its row. A map only costs while it is
// loaded; game data in the bundles the game keeps loaded costs from the start. An item's look costs
// only while a skater wears it, and nobody wears a whole pack, so that is said in a mod's detail and
// is not in its figure. Each mod's figures are read from its files on a worker
// (Engine/Vfs/mod_vram.h) and kept in Mods/.reskate-vram.txt by the mod's fingerprint, so only a
// mod that changed is read again. An estimate of what the mod ships, not of what Skate takes.
namespace dingosdk::launcher_gui::detail {
namespace {

constexpr wchar_t cache_file[] = L".reskate-vram.txt";

struct Job {
    mods::Mod mod;                    // its folder is what the fingerprint is of
    std::vector<mods::Mod> variants;  // one of them is in the game at a time, unless they are board shapes
};

void add(mods::ModVram& to, const mods::ModVram& more) {
    // (A mod's own levels and a variant's are not loaded together; neither are two mods'.)
    if (more.level > to.level) {
        to.level = more.level;
        to.level_resident = more.level_resident;
    }
    to.always += more.always;
    to.on_demand += more.on_demand;
    to.on_demand_largest = std::max(to.on_demand_largest, more.on_demand_largest);
    to.on_demand_bundles += more.on_demand_bundles;
    to.when_asked += more.when_asked;
    to.textures += more.textures;
    to.meshes += more.meshes;
    to.unread += more.unread;
    if (to.problem.empty()) to.problem = more.problem;
}

// `shapes`: what was made of its variants when the mods were last merged (Engine/Vfs/board_shapes.h).
mods::ModVram read(const Job& job, const std::vector<fs::path>& shapes, const fs::path& data_root, const std::atomic<bool>& stop) {
    mods::ModVram all;
    if (job.mod.provides_layout) add(all, mods::read_mod_vram(data_root, job.mod.directory, &stop));
    // Board shapes are all in the game.
    for (const auto& folder : shapes) add(all, mods::read_mod_vram(data_root, folder, &stop));
    if (!shapes.empty()) return all;
    // Of other variants, the heaviest: whichever is chosen, the mod takes no more.
    mods::ModVram heaviest;
    for (const auto& variant : job.variants) {
        auto one = mods::read_mod_vram(data_root, variant.directory, &stop);
        if (!one.problem.empty() && all.problem.empty()) all.problem = one.problem;
        if (one.most() >= heaviest.most()) heaviest = std::move(one);
    }
    add(all, heaviest);
    return all;
}

// The figures kept from before: "<folder>\t<fingerprint>\t<figures>" a line.
using Kept = std::map<std::string, std::pair<std::string, mods::ModVram>, std::less<>>;
Kept read_kept(const fs::path& file) {
    Kept kept;
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);) {
        const auto first = line.find('\t');
        const auto second = first == std::string::npos ? first : line.find('\t', first + 1);
        if (second == std::string::npos) continue;
        mods::ModVram vram;
        if (mods::parse_vram_line(std::string_view(line).substr(second + 1), vram))
            kept[line.substr(0, first)] = {line.substr(first + 1, second - first - 1), vram};
    }
    return kept;
}
void write_kept(const fs::path& file, const Kept& kept) {
    std::ofstream out(file, std::ios::trunc);
    for (const auto& [name, entry] : kept) out << name << '\t' << entry.first << '\t' << mods::vram_line(entry.second) << '\n';
}

void work(ModVramScan& scan, std::vector<Job> jobs, fs::path root) {
    const auto data_root = root.parent_path();
    const auto file = root / cache_file;
    const auto before = read_kept(file);
    Kept kept;
    bool changed = before.size() != jobs.size();
    for (const auto& job : jobs) {
        if (scan.stop) break;
        mods::ModVram vram;
        try {
            const auto shapes = mods::kept_board_shapes(data_root, job.mod, job.variants);
            // Older estimates counted every variant name, including aliases of the same shape.
            const auto fingerprint = mods::mod_fingerprint(job.mod.directory) + (shapes.empty() ? "" : "+unique-shapes");
            if (const auto found = before.find(job.mod.name); found != before.end() && found->second.first == fingerprint) {
                vram = found->second.second;
                kept[job.mod.name] = found->second;
            } else {
                vram = read(job, shapes, data_root, scan.stop);
                if (scan.stop) break;   // (cut short: not what the mod costs)
                // One that could not be read is read again next time, and says so in the log once a run.
                if (vram.problem.empty()) kept[job.mod.name] = {fingerprint, vram};
                else logging::log(logging::Level::warning, logging::Channel::launcher, "{}: its video memory could not be read: {}",
                                  job.mod.name, vram.problem);
                changed = true;
            }
        } catch (const std::exception& failure) {
            vram.problem = failure.what();
        }
        std::lock_guard lock(scan.mutex);
        scan.done.emplace_back(job.mod.name, std::move(vram));
    }
    if (!scan.stop && changed) write_kept(file, kept);
    scan.running = false;
}

// What a mod takes whatever anyone wears: its map while that is loaded, and what is always loaded.
std::uint64_t standing(const mods::ModVram& vram) { return vram.level + vram.always; }

void start_vram_scan(ModsPanel& panel) {
    auto& scan = panel.vram;
    if (scan.worker.joinable()) scan.worker.join();
    scan.stop = false;
    scan.refresh_requested = false;
    std::vector<Job> jobs;
    for (const auto& entry : panel.list.entries) {
        const auto& mod = entry.mod;
        if (!mod.provides_layout && !mod.variants) continue;
        Job job{mod, {}};
        if (mod.variants)
            for (const auto& variant : mods::installed_variants(mod))
                if (auto folder = mods::variant_folder(mod, variant); !folder.empty()) {
                    auto& part = job.variants.emplace_back();
                    part.name = mod.name + "#" + variant;
                    part.directory = std::move(folder);
                }
        jobs.push_back(std::move(job));
    }
    {
        std::lock_guard lock(scan.mutex);
        scan.done.clear();
    }
    // A mod that is gone is forgotten; the others keep what they showed until they are read again.
    std::erase_if(scan.known, [&](const auto& known) {
        return std::none_of(jobs.begin(), jobs.end(), [&](const Job& job) { return job.mod.name == known.first; });
    });
    scan.waiting = jobs.size();
    if (jobs.empty()) return;
    scan.running = true;
    scan.worker = std::thread(work, std::ref(scan), std::move(jobs), panel.root);
}

} // namespace

void request_vram_scan(ModVramScan& scan) noexcept {
    scan.stop = true;
    scan.refresh_requested = true;
}

void pump_vram_scan(ModsPanel& panel) {
    auto& scan = panel.vram;
    // Installs can finish in quick succession. Wait for the old scan to exit
    // and the mod folders to settle before reading the latest list.
    if (scan.refresh_requested) {
        if (!scan.running && !panel.installing && !panel.removal.busy) start_vram_scan(panel);
        return;
    }
    std::lock_guard lock(scan.mutex);
    for (auto& [name, vram] : scan.done) {
        scan.known[name] = std::move(vram);
        if (scan.waiting) --scan.waiting;
    }
    scan.done.clear();
}

void wait_for_vram_scan(ModsPanel& panel) {
    auto& scan = panel.vram;
    if (!scan.running) return;
    request_vram_scan(scan);
    for (int waited = 0; scan.running && waited < 500; ++waited) Sleep(20);
}

const mods::ModVram* mod_vram(const ModsPanel& panel, std::string_view name) {
    const auto found = panel.vram.known.find(name);
    return found == panel.vram.known.end() || !found->second.problem.empty() ? nullptr : &found->second;
}

std::string mod_vram_text(const ModsPanel& panel, const mods::Mod& mod) {
    const auto* vram = mod_vram(panel, mod.name);
    return vram && standing(*vram) ? size_text(standing(*vram)) : std::string();
}

std::string mod_vram_on_demand_text(const ModsPanel& panel, const mods::Mod& mod) {
    const auto* vram = mod_vram(panel, mod.name);
    if (!vram) return {};
    const auto dynamic = vram->on_demand + vram->when_asked;
    return dynamic ? size_text(dynamic) + " on demand" : std::string();
}

std::string mod_vram_detail(const ModsPanel& panel, const mods::Mod& mod) {
    const auto* vram = mod_vram(panel, mod.name);
    if (!vram || !vram->most()) return {};
    std::string text;
    const auto line = [&](const std::string& more) { text += (text.empty() ? "" : "\n") + more; };
    if (vram->level) line("Up to " + size_text(vram->level) + " while its map is loaded");
    if (vram->always) line(size_text(vram->always) + " always loaded");
    if (vram->on_demand)
        line("Not counted: its items' looks, loaded while worn (" + size_text(vram->on_demand) + " for all of them)");
    if (vram->when_asked)
        line("Not counted: images loaded when shown (" + size_text(vram->when_asked) + ")");
    return text;
}

} // namespace dingosdk::launcher_gui::detail
