#include "mod_merge_internal.h"
#include "mod_conflicts.h"
#include "Engine/Resource/cas_codec.h"
#include "Engine/Resource/ebx_document.h"
#include "Engine/Resource/ebx_fixup_repair.h"
#include "Engine/Resource/bundle_ref_table.h"
#include "Engine/Resource/ebx_merge.h"
#include "Engine/Resource/ebx_writer.h"
#include "Engine/Resource/mesh_variation_merge.h"
#include "Engine/Resource/shader_block_depot.h"
#include "Engine/Resource/shader_lookup.h"
#include "Engine/Core/Platform/path_text.h"

#include <memory>
#include <algorithm>
#include <functional>
#include <cstdio>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <stdexcept>
#include <tuple>

namespace dingosdk::mods::detail {
namespace {
// The first bytes of a payload, for a log line: whether they look like a
// bundle manifest, a compressed block or nothing at all tells a reader what a
// mod really put where its manifest was expected.
std::string hex_preview(std::span<const std::byte> bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (const auto value : bytes) {
        const auto byte = static_cast<unsigned>(value);
        if (!text.empty()) text += ' ';
        text += digits[byte >> 4];
        text += digits[byte & 15];
    }
    return text.empty() ? std::string("(empty)") : text;
}

struct Asset {
    fb::BundleAsset asset;
    fb::BundleFileInfo file;
    bool base{};
    const std::string* mod{};   // whose copy of the bundle it came in; null for the game's
    // For a chunk: where its record is in the chunk metadata of the copy this version
    // of it came in, and where the game's copy lists the chunk (merge_chunk_metadata).
    ChunkRecord record;
    const AssetAddition* carried_from{};
    std::size_t slot{};   // BundleState::slots: what the bundle knows of the asset under this key
};

// Where one contributor's copy of an asset lives, so conflicting copies can be
// fetched and combined later.
struct Contribution {
    const fs::path* root{};    // the source's folder, in `sources` or baseRoot: neither moves while combine runs
    fb::BundleFileInfo file;   // still pointing at the archive it came from
    fb::Sha1 sha1;
    std::vector<std::byte> resourceMeta;
    bool base{};
    std::uint64_t resourceId{};
    std::uint32_t resourceType{};
};

// Region files run parallel to the manifest's ebx, then resources, then chunks. The assets are
// taken out of `manifest` (their names and metadata move): its lists keep their lengths and each
// chunk its guid, which is all that is read of them afterwards.
std::vector<Asset> flatten(const fb::BundleRegion& region, fb::BinaryBundle& manifest,
                           std::size_t first = 0) {
    std::vector<Asset> result;
    result.reserve(manifest.ebx.size() + manifest.resources.size() + manifest.chunks.size());
    const auto take = [&](std::vector<fb::BundleAsset>& list) {
        for (auto& asset : list) {
            const auto index = first + result.size();
            if (index >= region.files.size())
                throw std::runtime_error("Bundle region has fewer files than its manifest lists");
            const auto guid = asset.guid;
            result.push_back({std::move(asset), region.files[index]});
            asset.guid = guid;
        }
    };
    take(manifest.ebx);
    take(manifest.resources);
    take(manifest.chunks);
    return result;
}

// What an asset is known by in a bundle: its kind, and its name without case or, for a chunk, its
// guid. It carries its own hash: one asset is looked up in several tables, and a level's shared
// bundle has tens of thousands of them, in every copy.
struct AssetKey {
    std::string text;
    std::size_t hash{};
    AssetKey() = default;
    explicit AssetKey(std::string value) : text(std::move(value)), hash(std::hash<std::string_view>{}(text)) {}
    bool operator==(const AssetKey& other) const noexcept { return hash == other.hash && text == other.text; }
};
struct AssetKeyHash {
    std::size_t operator()(const AssetKey& key) const noexcept { return key.hash; }
};
template <class Value> using ByAsset = std::unordered_map<AssetKey, Value, AssetKeyHash>;

AssetKey asset_key(const fb::BundleAsset& asset) {
    return AssetKey(asset_key_text(asset));
}

constexpr std::string_view item_list_type = "delmaritemcollectionasset";

// Some bundles carry no inline manifest: their region only lists placements,
// so their assets cannot be named and the bundle can only be passed through
// whole, with the highest-priority copy winning.
struct BundleState {
    bool opaque{};
    // The mod whose copy is being carried whole because it could not be read,
    // and why; its additions vanish if a readable copy later takes over.
    std::string opaqueBy, opaqueWhy;
    // The manifest was read out of cas and has to be written back the same way.
    bool casBacked{};
    std::uint32_t manifestChunk{};
    std::vector<Asset> assets;
    std::vector<fb::BundleFileInfo> files;
    // Each copy's chunk metadata; copies that carry the same list share an entry.
    // Every chunk remembers its record in one of these (Asset::record), and the
    // list is written again when the manifest is rebuilt (merge_chunk_metadata).
    std::vector<std::vector<std::byte>> metadata;
    // Which of those is the game's own, and the chunks the game's copy lists.
    std::size_t gameMetadata{ChunkRecord::none};
    std::vector<fb::Guid> shippedChunks;
    // What the bundle knows of each asset by its key, whether or not it holds one under it now
    // (a copy carried whole or a variant's bundle takes assets away again). An asset says which
    // is its own (Asset::slot), so only finding it for a copy's asset goes by the key, and
    // mostly not even that (slot_of): these bundles hold tens of thousands of entries, in
    // every copy. Hashed: the keys are asset paths that share long beginnings, which an ordered
    // map compares byte by byte at every step, and nothing reads these in key order.
    struct Slot {
        static constexpr std::size_t none = static_cast<std::size_t>(-1);
        std::size_t asset{none};   // its place in `assets`
        // Each source's copy of the asset, base first; a mod's copy equal to the base's first is left out.
        std::vector<Contribution> history;
        // The base's own sha1 for it, so a mod that merely carries an unchanged copy can be
        // told apart from one that changed it.
        bool shipped{};
        fb::Sha1 baseSha;
        // Of a Lua script, every version a mod shipped as its own change (not the game's copy, not
        // one rewritten to carry another mod's change), and which mod: a later mod shipping another
        // version means each of those is lost, a conflict.
        std::vector<std::pair<fb::Sha1, std::string>> ownChange;

        // Whether `sha1` is the game's first copy: the copy edits are combined onto.
        [[nodiscard]] bool matches_game_copy(const fb::Sha1& sha1) const {
            return !history.empty() && history.front().base && history.front().sha1 == sha1;
        }
    };
    std::vector<Slot> slots;
    ByAsset<std::size_t> slotAt;
    // Assets a mod added that a higher-priority mod's different asset of the
    // same name then replaced: the slot, and the sha1 of the copy that went.
    std::vector<std::pair<std::size_t, fb::Sha1>> displaced;

    // The slot of a copy's asset, the `position`th it lists. A copy of a bundle is the game's
    // with assets added, in the game's order, so its asset is nearly always the one the bundle
    // holds as far along as the last one found was (`ahead`), and is known by looking at that
    // one: no key is made. Else by its key, a new slot when the bundle has none for it.
    std::size_t slot_of(const fb::BundleAsset& asset, std::size_t position, std::ptrdiff_t& ahead) {
        if (const auto guess = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(position) + ahead); guess < assets.size()) {
            const auto& held = assets[guess].asset;
            if (held.kind == asset.kind && (asset.kind == fb::AssetKind::chunk ? held.guid == asset.guid
                                                                                : same_name(held.name, asset.name)))
                return assets[guess].slot;
        }
        const auto [at, fresh] = slotAt.try_emplace(asset_key(asset), slots.size());
        if (fresh) slots.emplace_back();
        if (const auto held = slots[at->second].asset; held != Slot::none)
            ahead = static_cast<std::ptrdiff_t>(held) - static_cast<std::ptrdiff_t>(position);
        return at->second;
    }
    // The bundle holds none of its assets any more, or others: where each slot's asset is, again.
    void place_assets() {
        for (auto& slot : slots) slot.asset = Slot::none;
        for (std::size_t at = 0; at < assets.size(); ++at) slots[assets[at].slot].asset = at;
    }

private:
    // Two asset names without case (ASCII), as asset_key spells them.
    [[nodiscard]] static bool same_name(std::string_view left, std::string_view right) noexcept {
        if (left.size() != right.size()) return false;
        for (std::size_t at = 0; at < left.size(); ++at) {
            auto a = left[at], b = right[at];
            if (a == b) continue;
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + ('a' - 'A'));
            if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + ('a' - 'A'));
            if (a != b) return false;
        }
        return true;
    }
};

// The guids of the EBX a merged bundle ends up holding, to tell whether what a
// list entry names is in it. Read on first use: the assets mods added, which is
// where a mod's entry nearly always points, and the game's own thousands only
// when one of those is not the answer.
class HeldAssets final {
public:
    using Decode = std::function<std::vector<std::byte>(const Contribution&)>;
    HeldAssets(const BundleState& state, Decode decode) : state_(state), decode_(std::move(decode)) {}

    [[nodiscard]] bool holds(const fb::Guid& guid) {
        if (!added_) { read(false); added_ = true; }
        if (guids_.contains(guid)) return true;
        if (!shipped_ && !unsure_) { read(true); shipped_ = true; }
        // A copy that could not be read may be the very one asked about.
        return unsure_ || guids_.contains(guid);
    }
    // Whether a mod's addition that the bundle holds is known to be the document with this guid. For
    // an item the player left out of a mod (AssetOverrides::left_out_documents): its entry stays only
    // when another mod's copy of the item is certainly here, never on a copy that could not be read.
    [[nodiscard]] bool added(const fb::Guid& guid) {
        if (!added_) { read(false); added_ = true; }
        return guids_.contains(guid);
    }

    // The asset that took the place of the one with this guid, when it was a
    // mod's addition another mod's of the same name replaced; null otherwise.
    [[nodiscard]] const Asset* replacement(const fb::Guid& guid) {
        if (!displacedRead_) {
            displacedRead_ = true;
            for (const auto& [slot, sha1] : state_.displaced) {
                const auto& known = state_.slots[slot];
                if (known.history.empty() || known.asset == BundleState::Slot::none) continue;
                for (const auto& copy : known.history) {
                    if (copy.sha1 != sha1) continue;
                    try {
                        displaced_.emplace(fb::ebx::read_file_guid(decode_(copy)), &state_.assets[known.asset]);
                    } catch (const std::exception&) {}
                    break;
                }
            }
        }
        const auto found = displaced_.find(guid);
        return found == displaced_.end() ? nullptr : found->second;
    }

private:
    void read(bool shipped) {
        for (const auto& asset : state_.assets) {
            if (asset.asset.kind != fb::AssetKind::ebx) continue;
            const auto& known = state_.slots[asset.slot];
            if (known.shipped != shipped) continue;
            // The copy the bundle keeps. One combined from several mods' is none
            // of theirs, and has the guid of the game's it was combined onto.
            const Contribution* kept{};
            for (const auto& copy : known.history) {
                if (copy.sha1 == asset.asset.sha1) { kept = &copy; break; }
                if (copy.base) kept = &copy;
            }
            try {
                if (!kept) throw std::runtime_error("no copy to read");
                guids_.insert(fb::ebx::read_file_guid(decode_(*kept)));
            } catch (const std::exception&) {
                unsure_ = true;
            }
        }
    }

    const BundleState& state_;
    Decode decode_;
    std::set<fb::Guid> guids_;
    std::map<fb::Guid, const Asset*> displaced_;
    bool added_{}, shipped_{}, unsure_{}, displacedRead_{};
};

// Rebuilds the manifest and the matching placement list in the order the
// format requires: ebx, then resources, then chunks.
void build_manifest(const std::vector<Asset>& assets, std::span<const std::byte> chunkMetadata,
                    fb::BinaryBundle& manifest, std::vector<fb::BundleFileInfo>& files) {
    manifest.chunkMetadata.assign(chunkMetadata.begin(), chunkMetadata.end());
    files.reserve(assets.size());
    const auto emit = [&](fb::AssetKind kind, std::vector<fb::BundleAsset>& into) {
        for (const auto& entry : assets) {
            if (entry.asset.kind != kind) continue;
            into.push_back(entry.asset);
            files.push_back(entry.file);
        }
    };
    emit(fb::AssetKind::ebx, manifest.ebx);
    emit(fb::AssetKind::resource, manifest.resources);
    emit(fb::AssetKind::chunk, manifest.chunks);
}

std::span<const unsigned char> unsigned_bytes(std::span<const std::byte> data) {
    return {reinterpret_cast<const unsigned char*>(data.data()), data.size()};
}

// `lost`'s change to `asset` is not in the game, `kept`'s copy being there (MergeReport::conflicts).
void conflict(MergeReport& report, const std::string& kept, const std::string& lost, const std::string& asset) {
    if (kept.empty() || lost.empty() || kept == lost) return;
    auto row = std::ranges::find_if(report.conflicts, [&](const MergeReport::Conflict& held) { return held.kept == kept && held.lost == lost; });
    if (row == report.conflicts.end()) row = report.conflicts.insert(report.conflicts.end(), {kept, lost, asset, 0});
    ++row->assets;
    if (auto area = asset_area(asset); std::ranges::find(row->areas, area) == row->areas.end()) row->areas.push_back(std::move(area));
}

} // namespace

std::vector<std::byte> merge_chunk_metadata(std::span<const std::vector<std::byte>> lists,
                                            std::span<const ChunkRecord> chunks, std::size_t game,
                                            std::span<const fb::Guid> shipped, std::vector<std::size_t>* rows) {
    // Unless the records are put in another order below, each chunk's is where it is listed.
    if (rows) {
        rows->resize(chunks.size());
        for (std::size_t index = 0; index < chunks.size(); ++index) (*rows)[index] = index;
    }
    // A bundle with no chunks has nothing to describe; what the first copy has stays.
    if (chunks.empty()) return lists.empty() ? std::vector<std::byte>{} : lists.front();
    const bool shippedList = game < lists.size() && !lists[game].empty();

    // Nothing moved: nearly every bundle is this, and its list is not read at all.
    // With the game's list, every chunk is the game's own where the game lists it;
    // without one, every chunk keeps one copy's record at its own place.
    const auto first = shippedList ? game : chunks.front().copy;
    bool whole = first < lists.size() && (!shippedList || chunks.size() == shipped.size());
    for (std::size_t index = 0; whole && index < chunks.size(); ++index)
        whole = chunks[index].copy == first && chunks[index].index == index &&
                (!shippedList || chunks[index].shipped == index);
    // A carried dependency can be only the first chunk of a larger source
    // bundle. Matching its indices does not mean that source's whole list fits.
    if (whole && !shippedList)
        whole = native_db::read(unsigned_bytes(lists[first]), "chunk metadata", nullptr,
            {.unique_fields=false,.max_entries=lists[first].size()}).children.size()==chunks.size();
    if (whole) {
        // The game's own list, when it has a record for each chunk, has them by the chunks' guids.
        if (rows && shippedList && native_db::read(unsigned_bytes(lists[first]), "chunk metadata", nullptr,
                {.unique_fields=false,.max_entries=lists[first].size()}).children.size()==chunks.size()) {
            std::vector<std::size_t> order(chunks.size());
            for (std::size_t index = 0; index < order.size(); ++index) order[index] = index;
            std::ranges::stable_sort(order, [&](std::size_t left, std::size_t right) { return chunks[left].guid < chunks[right].guid; });
            for (std::size_t at = 0; at < order.size(); ++at) (*rows)[order[at]] = at;
        }
        return lists[first];
    }

    std::vector<std::optional<native_db::Node>> read(lists.size());
    const auto list = [&](std::size_t copy) -> const native_db::Node* {
        if (copy >= lists.size() || lists[copy].empty()) return nullptr;
        // A level's root bundle has thousands of chunks; every value takes a byte at least.
        if (!read[copy])
            read[copy] = native_db::read(unsigned_bytes(lists[copy]), "chunk metadata", nullptr,
                                         {.unique_fields = false, .max_entries = lists[copy].size()});
        return &*read[copy];
    };
    const auto row = [&](std::size_t copy, std::size_t index) -> const native_db::Node* {
        const auto* from = list(copy);
        return from && index < from->children.size() ? &from->children[index] : nullptr;
    };

    // The game's list, when it is the kind this is written as: a record for each of
    // the game's chunks, in the order of their guids.
    const auto* original = shippedList ? list(game) : nullptr;
    if (original && original->children.size() != shipped.size()) original = nullptr;
    std::vector<std::size_t> place(shipped.size());   // where each of the game's chunks has its record
    if (original) {
        std::vector<std::size_t> order(shipped.size());
        for (std::size_t index = 0; index < order.size(); ++index) order[index] = index;
        std::ranges::sort(order, [&](std::size_t left, std::size_t right) { return shipped[left] < shipped[right]; });
        for (std::size_t at = 0; at < order.size(); ++at) place[order[at]] = at;
    }

    std::vector<native_db::Node> records;
    std::vector<bool> described(chunks.size());
    records.reserve(chunks.size());
    for (std::size_t index = 0; index < chunks.size(); ++index) {
        const auto& chunk = chunks[index];
        const auto* written = row(chunk.copy, chunk.index);
        const native_db::Node* kept = written;
        std::optional<native_db::Node> changed;
        if (original && chunk.shipped < shipped.size()) {
            kept = &original->children[place[chunk.shipped]];
            // A mod's version of the chunk: its tool started from the game's list and wrote a
            // record where the chunk is listed, in place of whatever the game has there. The
            // first mip it gave is the one the mod's texture has; the rest of it is not the
            // chunk's (the hash is another chunk's, or empty).
            const auto* before = chunk.index < original->children.size() ? &original->children[chunk.index] : nullptr;
            if (chunk.copy != game && written && (!before || native_db::write(*written) != native_db::write(*before)))
                if (const auto* meta = written->field("meta"))
                    if (const auto* mip = meta->field("firstMip")) {
                        changed = *kept;
                        if (auto* own = changed->field("meta")) {
                            if (auto* current = own->field("firstMip")) *current = *mip;
                            else own->children.push_back(*mip);
                            kept = &*changed;
                        }
                    }
        }
        described[index] = kept != nullptr;
        records.push_back(kept ? *kept : native_db::Node{});
    }
    const native_db::Node* shape = original;
    for (std::size_t copy = 0; !shape && copy < read.size(); ++copy)
        if (read[copy]) shape = &*read[copy];
    if (!shape) return {};   // no copy has a list at all
    // A chunk no list describes still takes up its place, with a record that says nothing: an owner
    // hash no resource has, and no meta. The game's reader (0x41af080) takes a record without "h64"
    // as a "g" record and, with no "g" either, reads its guid through null (Skate.exe+0x15b2c34: a
    // mod's grip texture added to a game deck bundle whose list has no record for it; 2026-10-25).
    native_db::Node blank;
    blank.type = 2;
    blank.terminated = true;
    for (std::size_t index = 0; index < records.size(); ++index)
        if (described[index]) {
            blank = records[index];
            blank.children.clear();
            break;
        }
    {
        native_db::Node owner;
        owner.type = 9;
        owner.named = true;
        owner.name = "h64";
        owner.owned.assign(8, 0);
        native_db::Node meta;
        meta.type = 2;
        meta.named = true;
        meta.name = "meta";
        meta.terminated = true;
        blank.children.push_back(std::move(owner));
        blank.children.push_back(std::move(meta));
    }
    for (std::size_t index = 0; index < records.size(); ++index)
        if (!described[index]) records[index] = blank;

    // As the game writes it: by the chunks' guids. Only a bundle whose own list in the
    // game is of another kind keeps the order its chunks are listed in.
    std::vector<std::size_t> order(chunks.size());
    for (std::size_t index = 0; index < order.size(); ++index) order[index] = index;
    if (original || !shippedList)
        std::ranges::stable_sort(order, [&](std::size_t left, std::size_t right) { return chunks[left].guid < chunks[right].guid; });
    auto merged = *shape;
    merged.children.clear();
    merged.children.reserve(records.size());
    for (const auto index : order) merged.children.push_back(std::move(records[index]));
    if (rows)
        for (std::size_t at = 0; at < order.size(); ++at) (*rows)[order[at]] = at;
    const auto bytes = native_db::write(merged);
    const auto* data = reinterpret_cast<const std::byte*>(bytes.data());
    return {data, data + bytes.size()};
}

// One superbundle, combined across every mod that ships it. `used` collects the
// patch archives the result actually references, keyed by install chunk, so the
// layout declares those and only those.
fb::TocDocument combine(const fs::path& baseToc, const fs::path& baseRoot,
                        std::vector<Source>& sources, MergeReport& report,
                        const std::string& relative, ArchiveUse& used, CasStore& store,
                        std::uint16_t manifestArchive, const fs::path& gameRoot, const GridPlan& grid,
                        const AssetOverrides& overrides, ScanCache& scans) {
    fb::TocDocument merged;
    merged.flags = 3;

    std::map<std::string, fb::TocDocument, std::less<>> baseHolder;
    const fb::TocDocument* base{};
    std::error_code error;
    if (fs::is_regular_file(long_path(baseToc), error) && !error) {
        baseHolder.emplace(relative, fb::read_toc(read_file(baseToc)));
        base = &baseHolder.at(relative);
    }

    // Only bundles more than one mod ships need their contents merged; the rest
    // pass through as they arrived, which keeps the risky path narrow.
    std::map<std::string, std::size_t, std::less<>> providers;
    for (const auto& source : sources)
        for (const auto& bundle : source.toc.bundles) ++providers[ascii_lower(bundle.name)];

    // Bundle order follows the base, then anything a mod introduces.
    std::vector<std::string> order;
    std::map<std::string, BundleState, std::less<>> states;

    // Per mod: bundles whose payloads lie outside the archives the mod ships.
    struct ArchiveFault {
        std::size_t bundles{}, missing{}, overrun{};
        std::string example;
    };
    std::map<std::string, ArchiveFault> archiveFaults;
    // Mods whose added assets went into a copy here: their added chunks come too.
    std::set<std::string> addedFrom;
    // The mods absorbed so far, so each asset can say whose copy it is.
    std::set<std::string> owners;
    // Every EBX a mod added to one of the game's bundles, by its document's guid
    // and with the bundle it was added to: what a changed list names is looked
    // up here, whichever bundle the mod put it in.
    std::multimap<fb::Guid, std::pair<const std::string*, const AssetAddition*>> addedByGuid;
    // The resource a mod added to a bundle under a name, by bundle, mod and name.
    std::map<std::tuple<std::string, std::string, std::string>, const AssetAddition*> companions;
    std::map<const AssetAddition*,const std::string*> additionBundles;
    std::map<std::tuple<std::string,std::string,fb::Guid>,const AssetAddition*> bundleChunks;
    for (const auto& [bundleName, list] : overrides.added)
        for (const auto& addition : list) {
            additionBundles.emplace(&addition,&bundleName);
            if (addition.asset.kind == fb::AssetKind::ebx)
                addedByGuid.emplace(addition.file, std::pair{&bundleName, &addition});
            else if (addition.asset.kind == fb::AssetKind::resource)
                companions.emplace(std::tuple{bundleName, addition.mod, ascii_lower(addition.asset.name)}, &addition);
            else if (addition.asset.kind == fb::AssetKind::chunk)
                bundleChunks.emplace(std::tuple{bundleName,addition.mod,addition.asset.guid},&addition);
        }
    // The map meshes already counted (reskate-map-meshes.json), by where they lie in a mod's folder.
    std::set<std::tuple<std::string, std::uint32_t, std::uint16_t, std::uint32_t>> countedMeshes;
    // The carried place each addition got in this superbundle, by install chunk.
    std::map<std::pair<std::uint32_t, const AssetAddition*>, fb::BundleFileInfo> carriedAt;
    // The names any mod changed, to rule the rest out without a copy of each (name_hash).
    std::unordered_set<std::uint64_t> changedNames, scriptNames;
    for (const auto& [name, versions] : overrides.changed) changedNames.insert(name_hash(name));
    for (const auto& [name, versions] : overrides.scripts) scriptNames.insert(name_hash(name));

    // The name the catalog knows the mod in the folder `root` by, which MergeReport::problems and
    // ::conflicts are keyed by. A variant's folder (Mods/<Owner>/<variants folder>/<variant>) is
    // named for the variant alone, and the catalog calls it <Owner>#<variant>: filed under its
    // folder's name, a variant's problem was never found and the variant was not left out.
    // `root` is a source's own (Contribution::root points at it, as absorb gets it).
    const auto catalog_name = [&](const fs::path& root) {
        for (const auto& source : sources)
            if (&source.root == &root && source.mod) return source.mod->name;
        return path_utf8(root.filename());
    };

    // `tocChunks`: the chunks the copy's own TOC lists, which a texture streams its mips from.
    const auto absorb = [&](const fb::TocBundle& bundle, const ArchivePlacement* placement,
                            bool isBase, const fs::path& root, const std::set<fb::Guid>* tocChunks,
                            std::set<fb::Guid>* takenChunks, std::map<fb::Guid, fb::Guid>* renamedChunks,
                            const Mod* contributor) {
        const auto key = ascii_lower(bundle.name);
        auto region = fb::read_bundle_region(bundle.region);
        const auto provider = providers.find(key);
        const auto shared = provider != providers.end() && provider->second > 1;
        // The catalog's name for this copy's mod (catalog_name), which everything the merge keeps
        // or reports of a mod goes by: problems and conflicts, the asset overrides (AssetOverride::mod,
        // AssetAddition::mod), the material grid's renumbering and the scan cache.
        const auto modName = isBase ? std::string("base") : catalog_name(root);
        // The bundle holding the live material grid is rebuilt to carry the
        // combined one, and a mod whose surfaces moved has its collision
        // renumbered; both need the asset list even where one mod ships it.
        const auto gridBundle = !grid.payload.empty() && key == grid.bundle;
        const auto renumber = !isBase && grid.rewrites(modName);
        // A mod's copies of assets another mod changed take that change.
        const auto propagate = !isBase && !overrides.empty();
        // Reading the manifest only to look for such copies is optional: a
        // bundle that cannot be read that way just passes through as it is.
        const auto cooperative = contributor && (contributor->variant_projection.contains(key) || contributor->variant_authority.contains(key));
        // A copy of a bundle in which a mod changed one of the game's item lists is read even where
        // that mod alone ships it, and the game's copy with it: the combine below drops an entry
        // naming an item the bundle does not hold (a pack that kept the entry of an item it no
        // longer ships, 2026-11-04), which passed through whole was a crash on every launch.
        const auto itemList = overrides.item_list_bundles.contains(key);
        // The assets of this copy that are not merged: the items the player left out of the mod and
        // what only they use (AssetOverrides::left_out). The copy is read even where the mod alone
        // ships the bundle, and its other assets go in as they are.
        const std::set<std::string, std::less<>>* skipped{};
        if (contributor)
            if (const auto mod = overrides.left_out.find(contributor->name); mod != overrides.left_out.end())
                if (const auto here = mod->second.find(key); here != mod->second.end() && !here->second.empty()) skipped = &here->second;
        const auto needed = shared || gridBundle || renumber || cooperative || itemList || skipped;

        // A mod's payloads have to lie inside the archives it ships. A bundle
        // pointing past the end of one, or into one that is not there, means
        // the folder was truncated or copied from a different build, and the
        // level would wait for data that never arrives.
        if (!isBase) {
            std::size_t missing{}, overrun{};
            std::string example;
            for (const auto& file : region.files) {
                if (!file.location.patch) continue;
                const auto size = store.archive_size(root, file.location);
                if (!size) {
                    ++missing;
                    if (example.empty()) example = store.describe(file.location) + " is not in the mod folder";
                } else if (static_cast<std::uint64_t>(file.offset) + file.size > *size) {
                    ++overrun;
                    if (example.empty())
                        example = std::to_string(file.size) + " bytes at byte " + std::to_string(file.offset) +
                            " lie past the end of " + store.describe(file.location) + " (" +
                            std::to_string(*size) + " bytes long)";
                }
            }
            if (missing || overrun) {
                auto& fault = archiveFaults[modName];
                ++fault.bundles;
                fault.missing += missing;
                fault.overrun += overrun;
                if (fault.example.empty()) fault.example = bundle.name + ": " + example;
            }
        }

        // Read a cas-backed manifest before shifting, while the placement still
        // points at the archive it came from.
        fb::BinaryBundle casManifest;
        bool casBacked{};
        // Why the manifest could not be read, for the problem recorded once the
        // consequence for this copy is known.
        std::string manifestFailure;
        // Best effort: if the manifest cannot be recovered the bundle falls back
        // to being passed through whole, which is what it did before in-bundle
        // merging existed. Losing a merge is far better than losing every mod.
        // Studio writes the manifest as the region's first file, but a mod built
        // by another tool or an older build may keep it elsewhere, so every small
        // file is a candidate; a placement outside the patch lives in the base.
        if (region.inlineManifest.empty() && (needed || propagate || !isBase) && !region.files.empty()) {
            std::string firstFailure;
            constexpr std::uint32_t largestManifest = 32u << 20;
            const auto expected = region.files.size() - 1;
            for (std::size_t index = 0; index < region.files.size() && !casBacked; ++index) {
                const auto& candidate = region.files[index];
                if (candidate.size > largestManifest) continue;
                try {
                    auto manifest = store.read_manifest(candidate.location.patch ? root : baseRoot,
                                                        candidate.location, candidate.offset,
                                                        candidate.size, gameRoot);
                    const auto assets = manifest.ebx.size() + manifest.resources.size() +
                        manifest.chunks.size();
                    if (assets != expected)
                        throw std::runtime_error("manifest lists " + std::to_string(assets) +
                            " assets but the region holds " + std::to_string(region.files.size()) +
                            " files");
                    casManifest = std::move(manifest);
                    casBacked = true;
                    if (index != 0) {
                        const auto at = region.files.begin() + static_cast<std::ptrdiff_t>(index);
                        std::rotate(region.files.begin(), at, at + 1);
                        report.notes.push_back(modName + ": " + bundle.name + ": manifest found at file " +
                            std::to_string(index) + " of the region");
                    }
                } catch (const std::exception& failure) {
                    if (firstFailure.empty()) firstFailure = failure.what();
                }
            }
            if (!casBacked && needed) {
                // Say where the manifest was looked for and what is really
                // there, so a broken mod can be diagnosed from the log alone.
                const auto& first = region.files.front();
                const auto& firstRoot = first.location.patch ? root : baseRoot;
                std::string where = "file 0 of " + std::to_string(region.files.size()) + " is " +
                    std::to_string(first.size) + " bytes at byte " + std::to_string(first.offset) + " of " +
                    store.describe(first.location) + (first.location.patch ? "" : " in the base game");
                if (const auto archive = store.archive_size(firstRoot, first.location); !archive) {
                    where += ", which is missing";
                } else if (static_cast<std::uint64_t>(first.offset) + first.size > *archive) {
                    where += ", which is only " + std::to_string(*archive) + " bytes long";
                } else {
                    try {
                        const auto head = store.read(firstRoot, first.location, first.offset,
                                                     std::min<std::uint32_t>(first.size, 8));
                        where += ", starting " + hex_preview(head);
                    } catch (const std::exception&) {}
                }
                manifestFailure = "its manifest could not be read (" + firstFailure + "); " + where;
                report.notes.push_back(modName + ": " + bundle.name + ": " + manifestFailure);
            }
        }

        // Collision renumbered for the combined material grid goes into the
        // merged patch now, while the placements still point into the mod's
        // own archives.
        std::map<std::size_t, fb::BundleFileInfo> renumbered;
        if (renumber && casBacked) {
            const auto first = 1 + casManifest.ebx.size();
            std::size_t failed{};
            std::string failure;
            for (std::size_t index = 0; index < casManifest.resources.size(); ++index) {
                auto& asset = casManifest.resources[index];
                if (asset.resourceType != fb::material_grid::physicsResourceType) continue;
                const auto* slots = grid.remap_for(modName, asset.name);
                if (!slots || first + index >= region.files.size()) continue;
                try {
                    const auto& file = region.files[first + index];
                    auto payload = fb::decode_cas(store.read(file.location.patch ? root : baseRoot, file.location,
                                                             file.offset, file.size), {gameRoot});
                    if (!fb::material_grid::remap_physics(payload, *slots)) continue;
                    renumbered[first + index] = store.write(file.location.installChunk, manifestArchive,
                                                            fb::encode_cas(payload, {gameRoot}));
                    asset.sha1 = sha1_of(payload);
                    asset.originalSize = payload.size();
                } catch (const std::exception& error) {
                    if (!failed++) failure = asset.name + ": " + error.what();
                }
            }
            if (!renumbered.empty())
                report.notes.push_back(modName + ": " + bundle.name + ": " + std::to_string(renumbered.size()) +
                    " collision resource(s) renumbered for the combined material grid");
            if (failed)
                report.notes.push_back(modName + ": " + bundle.name + ": " + std::to_string(failed) +
                    " collision resource(s) could not be renumbered, e.g. " + failure);
        }

        // The mod's unchanged copies of assets another mod changed: the change
        // goes into the merged patch, next to this bundle's other files.
        std::map<std::size_t, fb::BundleFileInfo> overridden;
        // The documents those changes refer to: the ones a mod added come along below.
        std::set<fb::Guid> wanted;
        if (propagate && (casBacked || !region.inlineManifest.empty())) {
            std::string example;
            auto manifest = casBacked ? std::move(casManifest) : fb::read_binary_bundle(region.inlineManifest);
            const auto replace = [&](std::vector<fb::BundleAsset>& assets, const auto& changes,
                                     const std::unordered_set<std::uint64_t>& names, std::size_t first) {
                for (std::size_t index = 0; index < assets.size(); ++index) {
                    auto& asset = assets[index];
                    if (!names.contains(name_hash(asset.name))) continue;
                    const auto named = changes.find(ascii_lower(asset.name));
                    if (named == changes.end()) continue;
                    const auto change = named->second.find(asset.sha1);
                    const auto at = (casBacked ? 1 : 0) + first + index;
                    if (change == named->second.end() || change->second.mod == modName || at >= region.files.size())
                        continue;
                    const auto& resource = change->second.resource;
                    if (asset.kind == fb::AssetKind::resource &&
                        (!resource || resource->resourceType != asset.resourceType || resource->resourceId != asset.resourceId))
                        continue;
                    try {
                        overridden[at] = store.write(region.files[at].location.installChunk, manifestArchive,
                                                     change->second.encoded);
                        asset.sha1 = change->second.sha1;
                        asset.originalSize = change->second.originalSize;
                        if (resource) asset.resourceMeta = resource->resourceMeta;
                        wanted.insert(change->second.names.begin(), change->second.names.end());
                        if (example.empty()) example = asset.name + " from " + change->second.mod;
                    } catch (const std::exception& error) {
                        report.notes.push_back(modName + ": " + bundle.name + ": " + asset.name +
                            " kept the game's copy, the change could not be copied (" + error.what() + ")");
                    }
                }
            };
            replace(manifest.ebx, overrides.changed, changedNames, 0);
            replace(manifest.resources, overrides.scripts, scriptNames, manifest.ebx.size());
            if (casBacked) casManifest = std::move(manifest);
            else if (!overridden.empty()) region.inlineManifest = fb::write_binary_bundle(manifest);
            if (!overridden.empty())
                report.notes.push_back(modName + ": " + bundle.name + ": " + std::to_string(overridden.size()) +
                    " asset(s) take another mod's change, e.g. " + example);
        }
        // The mod's own EBX whose type-reference fixups sit on another fixup's slot, which crash
        // the game as it loads (Engine/Resource/ebx_fixup_repair.h): the repaired copy goes into
        // the merged patch. The one in the mod's folder, by where it lies there and its sha1, is
        // still what a combine reads and compares.
        std::map<std::size_t, fb::BundleFileInfo> repaired;
        std::map<std::size_t, std::pair<fb::BundleFileInfo, fb::Sha1>> repairedFrom;
        bool offsetsRepaired{};
        // The mod's own EBX whose asset list entry gives another size than the payload decodes to:
        // the merged copy's entry gives the payload's (repair_ebx_payload). The payload stays where
        // it is; only the list is written again.
        std::size_t resized{};
        if (!isBase && (casBacked || !region.inlineManifest.empty())) {
            auto manifest = casBacked ? std::move(casManifest) : fb::read_binary_bundle(region.inlineManifest);
            std::size_t removed{};
            std::string example, resizedExample;
            // What reading this copy found (ScanCache), before the superbundles were merged or in
            // an earlier merge while the mod's files are as they were: only that is read again.
            // One with nothing found for it (it could not all be read then) is read here, on
            // copies, as the pass over the textures changes what it is given.
            const auto scanKey = ascii_lower(relative) + '|' + key;
            const std::size_t listed = casBacked ? 1 : 0;   // the region file of the first EBX
            auto known = scans.find(modName, scanKey);
            if (!known) {
                auto copy = manifest;
                auto files = region.files;
                auto scan = scan_bundle(store, root, key, copy, files, listed, tocChunks, gameRoot);
                if (scan.whole) scans.keep(modName, scanKey, scan.found);
                known = std::move(scan.found);
            }
            const auto check = [&](std::size_t index) {
                const auto at = listed + index;
                if (index >= manifest.ebx.size() || at >= region.files.size()) return;
                const auto& file = region.files[at];
                if (!file.location.patch) return;   // the game's own copy
                auto& asset = manifest.ebx[index];
                try {
                    auto encoded = store.read(root, file.location, file.offset, file.size);
                    auto checked = asset;
                    const auto result = repair_ebx_payload(encoded, checked, gameRoot);
                    if (!result) return;
                    // (One that carries another mod's change is that change, not this copy.)
                    if (overridden.contains(at)) return;
                    if (result.listed) {
                        ++resized;
                        if (resizedExample.empty())
                            resizedExample = asset.name + " (" + std::to_string(*result.listed) + " bytes listed, " +
                                             std::to_string(checked.originalSize) + " decoded)";
                    }
                    if (!result.removed) {
                        // The payload as it ships, under an entry that describes it: still this
                        // mod's copy where it lies, which a combine reads as it is.
                        asset.sha1 = checked.sha1;
                        asset.originalSize = checked.originalSize;
                        return;
                    }
                    const auto before = asset.sha1;
                    asset = checked;
                    repaired[at] = store.write(file.location.installChunk, manifestArchive, encoded);
                    repairedFrom.emplace(at, std::pair{file, before});
                    removed += result.removed;
                    if (example.empty()) example = asset.name;
                } catch (const std::exception& error) {
                    report.notes.push_back(modName + ": " + bundle.name + ": " + asset.name +
                        ": its type references could not be checked (" + error.what() + ")");
                }
            };
            for (const auto at : known->repair) check(at - listed);
            const auto ebxRepaired = repaired.size();
            // A map's level bundle: its own meshes, every level of detail, for the mesh streaming
            // pool the runtime gives the map (reskate-map-meshes.json). Each payload once, however
            // many of the level's bundles list it.
            if (constexpr std::string_view levels = "win32/levels/game/"; key.starts_with(levels) &&
                key.compare(levels.size(), 19, "dingolevel_reskate_") == 0) {
                const auto folder = key.substr(levels.size(), key.find('/', levels.size()) - levels.size());
                for (const auto& mesh : known->meshes)
                    if (countedMeshes.emplace(root.string(), mesh.chunk, mesh.archive, mesh.offset).second)
                        report.map_meshes[folder] += mesh.bytes;
            }
            // Its textures that never stream (mod_merge_textures.cpp): the changed headers go into
            // the merged patch; the chunk is still the mod's, its bundle file narrowed to the tail.
            // A map's own level bundles only (Studio names them after the level).
            if (tocChunks && key.starts_with("win32/levels/game/dingolevel_reskate_")) {
                auto streamed = stream_resident_textures(store, root, manifest, region.files, casBacked ? 1 : 0, *tocChunks, gameRoot,
                                                         &known->textures, takenChunks);
                for (auto& [at, encoded] : streamed.headers)
                    repaired[at] = store.write(region.files[at].location.installChunk, manifestArchive, encoded);
                if (renamedChunks)
                    for (const auto& [oldGuid, newGuid] : streamed.renamed) {
                        renamedChunks->emplace(oldGuid, newGuid);
                        if (takenChunks) takenChunks->insert(newGuid);
                    }
                offsetsRepaired = !streamed.offsets.empty();
                if (!streamed.headers.empty())
                    report.notes.push_back(modName + ": " + bundle.name + ": " + std::to_string(streamed.headers.size()) +
                        " texture(s) kept every mip loaded; they stream now, " + std::to_string(streamed.bytes >> 20) +
                        " MB less in video memory, e.g. " + streamed.example);
                if (offsetsRepaired)
                    report.notes.push_back(modName + ": " + bundle.name + ": " + std::to_string(streamed.offsets.size()) +
                        " streamed texture(s) listed logicalOffset 0 for their mip tail; repaired, e.g. " +
                        streamed.offset_example);
            }
            if (casBacked) casManifest = std::move(manifest);
            else if (!repaired.empty() || offsetsRepaired || resized) region.inlineManifest = fb::write_binary_bundle(manifest);
            if (ebxRepaired)
                report.notes.push_back(modName + ": " + bundle.name + ": " + std::to_string(ebxRepaired) +
                    " asset(s) listed " + std::to_string(removed) + " type reference(s) on another fixup's slot, "
                    "which crash the game as it loads; taken out of the merged copies, e.g. " + example);
            if (resized)
                report.notes.push_back(modName + ": " + bundle.name + ": " + std::to_string(resized) +
                    " asset(s) listed another size than their payload decodes to; the merged copy lists the "
                    "payload's, e.g. " + resizedExample);
        }
        // Assets another mod added to the game's copy of this bundle: this copy
        // loads instead of the game's on this mod's levels, so it gets them too.
        std::vector<Asset> additions;
        if (propagate && casBacked) {
            std::vector<const AssetAddition*> take;
            std::set<const AssetAddition*> taking;
            // A copy in the TOC the adder ships itself merges with the adder's bundle and has
            // its assets already; only copies in other superbundles (maps) need them carried.
            const auto here = ascii_lower(relative);
            if (const auto found = overrides.added.find(key); found != overrides.added.end())
                for (const auto& addition : found->second) {
                    if (addition.mod == modName || addition.asset.kind == fb::AssetKind::chunk ||
                        addition.toc == here) continue;
                    take.push_back(&addition);
                    taking.insert(&addition);
                }
            // What the changes this copy took name. The game keeps a list in more
            // bundles than the one a mod added to (the music playlist is in eight),
            // and a copy of any of them takes the changed list: it needs what the
            // mod added next to that list, and what those refer to in turn.
            for (std::vector<fb::Guid> open(wanted.begin(), wanted.end()); !open.empty();) {
                const auto guid = open.back();
                open.pop_back();
                const auto [first, last] = addedByGuid.equal_range(guid);
                for (auto at = first; at != last; ++at) {
                    const auto& [from, addition] = at->second;
                    if ((*from == key && addition->toc == here) || !taking.insert(addition).second) continue;
                    take.push_back(addition);
                    for (const auto& name : addition->names)
                        if (wanted.insert(name).second) open.push_back(name);
                    // The resource added under the same name goes where the asset goes.
                    if (const auto companion = companions.find({*from, addition->mod, ascii_lower(addition->asset.name)});
                        companion != companions.end() && taking.insert(companion->second).second)
                        take.push_back(companion->second);
                }
            }
            // Expand only the selected EBX/RES dependencies, including imports
            // carried from another source bundle. Unrelated geometry stays out.
            for (std::size_t index=0;index<take.size();++index) {
                const auto* asset=take[index];
                const auto* from=additionBundles.at(asset);
                for (const auto& id:asset->chunk_names)
                    if (const auto found=bundleChunks.find({*from,asset->mod,id});found!=bundleChunks.end() &&
                        taking.insert(found->second).second) take.push_back(found->second);
            }
            if (!take.empty()) {
                std::set<std::string, std::less<>> present;
                for (const auto& asset : casManifest.ebx) present.insert(asset_key(asset).text);
                for (const auto& asset : casManifest.resources) present.insert(asset_key(asset).text);
                for (const auto& asset : casManifest.chunks) present.insert(asset_key(asset).text);
                const auto installChunk = region.files.front().location.installChunk;
                for (const auto* addition : take) {
                    if (!present.insert(asset_key(addition->asset).text).second) continue;
                    try {
                        auto placed = carriedAt.find({installChunk, addition});
                        if (placed == carriedAt.end())
                            placed = carriedAt.emplace(std::pair{installChunk, addition},
                                store.carry(installChunk, manifestArchive, addition->encoded)).first;
                        additions.push_back({addition->asset, placed->second});
                        additions.back().carried_from=addition;
                        addedFrom.insert(addition->mod);
                    } catch (const std::exception& error) {
                        report.notes.push_back(modName + ": " + bundle.name + ": " + addition->asset.name +
                            " from " + addition->mod + " could not be added (" + error.what() + ")");
                    }
                }
                if (!additions.empty())
                    report.notes.push_back(modName + ": " + bundle.name + ": " + std::to_string(additions.size()) +
                        " asset(s) added by other mods, e.g. " + additions.front().asset.name);
            }
        }
        // Nothing moved in this bundle: it passes through whole, as before.
        if (casBacked && !shared && !gridBundle && !cooperative && !itemList && !skipped && renumbered.empty() && overridden.empty() &&
            repaired.empty() && !offsetsRepaired && !resized && additions.empty())
            casBacked = false;

        for (auto& file : region.files) {
            store.shift(file.location, file.offset, placement);
            if (file.location.patch) used.emplace(file.location.installChunk, file.location.archive);
        }
        // Which of the region's files now lie in the merged patch rather than in this
        // mod's own archives, by position. Kept in step with region.files: an addition
        // below moves every later file along, and the pass over the bundle's assets
        // further down asks by where a file is then, not where it was.
        std::vector<bool> inPatch(region.files.size());
        for (const auto* moved : {&renumbered, &overridden, &repaired})
            for (const auto& [index, file] : *moved) {
                region.files[index] = file;
                inPatch[index] = true;
                used.emplace(file.location.installChunk, file.location.archive);
            }
        // Added EBX go after this copy's own EBX and added resources after its own
        // resources, ahead of its chunks; after the indexed moves above so their
        // positions still hold.
        // A map's replacement bundle can retain the game's GUID-ordered rows
        // and append its own rows. Use the actual game's baseline to interpret
        // those records; the map's whole table is not a new stock baseline.
        const auto defaults=overrides.bundle_chunk_defaults.find(key);
        const bool hasDefaults=defaults!=overrides.bundle_chunk_defaults.end();
        std::vector<std::vector<std::byte>> chunkLists;
        if (hasDefaults) chunkLists.push_back(defaults->second.metadata);
        const auto ownList=chunkLists.size();
        chunkLists.push_back(casManifest.chunkMetadata);
        std::vector<ChunkRecord> chunkRecords;
        std::vector<fb::Guid> originalChunks;
        if (hasDefaults) originalChunks=defaults->second.chunks;
        std::map<fb::Guid,std::size_t> stockChunks;
        for (std::size_t index=0;index<originalChunks.size();++index) stockChunks.emplace(originalChunks[index],index);
        for (std::size_t index=0;index<casManifest.chunks.size();++index) {
            const auto id=casManifest.chunks[index].guid;
            const auto shipped=stockChunks.find(id);
            chunkRecords.push_back({id,chunkLists[ownList].empty()?ChunkRecord::none:ownList,index,
                shipped==stockChunks.end()?ChunkRecord::none:shipped->second});
        }
        bool chunksAdded{};
        for (auto& addition : additions) {
            auto at=1+casManifest.ebx.size();
            if (addition.asset.kind==fb::AssetKind::ebx) casManifest.ebx.push_back(std::move(addition.asset));
            else if (addition.asset.kind==fb::AssetKind::resource) {
                at+=casManifest.resources.size();casManifest.resources.push_back(std::move(addition.asset));
            } else {
                at+=casManifest.resources.size()+casManifest.chunks.size();
                const auto* source=addition.carried_from;
                if (!source) throw std::runtime_error("Carried bundle chunk has no source record");
                auto copy=ChunkRecord::none;
                if (source->chunk_metadata && !source->chunk_metadata->empty()) {
                    auto found=std::find(chunkLists.begin(),chunkLists.end(),*source->chunk_metadata);
                    if (found==chunkLists.end()) found=chunkLists.insert(chunkLists.end(),*source->chunk_metadata);
                    copy=static_cast<std::size_t>(found-chunkLists.begin());
                }
                const auto shipped=stockChunks.find(addition.asset.guid);
                chunkRecords.push_back({addition.asset.guid,copy,source->chunk_index,
                    shipped==stockChunks.end()?ChunkRecord::none:shipped->second});
                casManifest.chunks.push_back(std::move(addition.asset));
                chunksAdded=true;
            }
            region.files.insert(region.files.begin() + static_cast<std::ptrdiff_t>(at), addition.file);
            inPatch.insert(inPatch.begin() + static_cast<std::ptrdiff_t>(at), true);
            used.emplace(addition.file.location.installChunk, addition.file.location.archive);
        }
        // The list written for this copy has its records by the chunks' guids, while the carried
        // chunks are listed after its own: where each chunk's record went, for the records below.
        std::vector<std::size_t> chunkRows;
        if (chunksAdded) casManifest.chunkMetadata=merge_chunk_metadata(chunkLists,chunkRecords,
            hasDefaults?0:ChunkRecord::none,originalChunks,&chunkRows);
        const auto fresh = !states.contains(key);
        if (fresh) { order.push_back(bundle.name); states.emplace(key, BundleState{}); }
        auto& state = states.at(key);

        if (region.inlineManifest.empty() && !casBacked) {
            if (cooperative) {
                report.problems[contributor->name].push_back(bundle.name + ": verified variant bundle became unreadable before merging");
                return;
            }
            // A copy whose contents cannot be read can only be passed through whole.
            // Once other providers have merged into this bundle, taking it whole
            // would throw their additions away (every map that shares the root
            // bundle would lose its level), so the unreadable copy is left out
            // instead: only its own additions to this bundle go missing.
            if (!fresh && !state.opaque && !isBase) {
                report.notes.push_back(modName + ": " + bundle.name +
                    ": left out of the merge, so this mod's additions to it are missing; "
                    "rebuild the mod with a current Studio");
                report.problems[modName].push_back(bundle.name + ": left out of the merge because " +
                    manifestFailure + "; this mod's additions to that bundle are missing");
                return;
            }
            if (fresh || !isBase) {
                // One unreadable copy replacing another: the earlier mod's
                // additions go with it.
                if (state.opaque && !state.opaqueBy.empty() && state.opaqueBy != modName)
                    report.problems[state.opaqueBy].push_back(bundle.name + ": replaced by " + modName +
                        "'s copy because " + state.opaqueWhy + "; this mod's additions to that bundle are missing");
                state.opaque = true;
                state.opaqueBy = isBase ? std::string{} : modName;
                state.opaqueWhy = manifestFailure;
                state.files = std::move(region.files);
                state.assets.clear();
                state.place_assets();
                state.metadata.clear(); state.shippedChunks.clear();
                state.gameMetadata = ChunkRecord::none;
            }
            return;
        }
        auto manifest = casBacked ? std::move(casManifest) : fb::read_binary_bundle(region.inlineManifest);
        auto flat = flatten(region, manifest, casBacked ? 1 : 0);
        if (contributor && contributor->variant_authority.contains(key)) {
            std::set<std::string> retained;
            for (const auto& asset : flat) retained.insert(asset_key(asset.asset).text);
            std::erase_if(state.assets, [&](const auto& asset) { return asset.base && !retained.contains(asset_key(asset.asset).text); });
            state.place_assets();
        }
        if (state.opaque) {
            // A named copy is more useful than an opaque one, so it takes over.
            if (isBase) return;
            if (!state.opaqueBy.empty() && state.opaqueBy != modName)
                report.problems[state.opaqueBy].push_back(bundle.name + ": replaced by " + modName +
                    "'s readable copy because " + state.opaqueWhy +
                    "; this mod's additions to that bundle are missing");
            state.opaque = false;
            state.opaqueBy.clear();
            state.opaqueWhy.clear();
            state.files.clear();
        }
        if (casBacked) state.casBacked = true;
        if (!region.files.empty()) state.manifestChunk = region.files.front().location.installChunk;
        // Each chunk remembers where this copy lists it, and with that its record
        // in this copy's chunk metadata, whichever version of the chunk is kept.
        {
            auto copy = ChunkRecord::none;
            if (!manifest.chunkMetadata.empty()) {
                auto list = std::find(state.metadata.begin(), state.metadata.end(), manifest.chunkMetadata);
                if (list == state.metadata.end()) list = state.metadata.insert(state.metadata.end(), manifest.chunkMetadata);
                copy = static_cast<std::size_t>(list - state.metadata.begin());
            }
            if (isBase) {
                state.gameMetadata = copy;
                state.shippedChunks.clear();
                for (const auto& chunk : manifest.chunks) state.shippedChunks.push_back(chunk.guid);
            }
            const auto firstChunk = manifest.ebx.size() + manifest.resources.size();
            for (std::size_t index = 0; index < manifest.chunks.size() && firstChunk + index < flat.size(); ++index) {
                auto& record = flat[firstChunk + index].record;
                record.guid = manifest.chunks[index].guid;
                record.copy = copy;
                // Where this copy's list has the chunk's record: where the chunk is listed, unless
                // other mods' chunks were carried in and the list was written again by guid. Read
                // by where the chunk is listed, every chunk after the first carried one by guid
                // took its neighbour's record, and the first mip in it.
                record.index = index < chunkRows.size() ? chunkRows[index] : index;
                if (isBase) record.shipped = index;
            }
        }
        const std::size_t firstFile = casBacked ? 1 : 0;
        const auto* owner = isBase ? nullptr : &*owners.insert(modName).first;
        // By the mod whose added assets this copy's replace: how many, and one of them.
        std::map<std::string, std::pair<std::size_t, std::string>> replaced;
        // This mod's own version of one of the game's Lua scripts: a mod lower in the load order whose
        // own version differs loses it, a conflict, as the two cannot both run. (EBX the game has is
        // combined further down, a conflict only where that cannot be done. Anything else two mods
        // both change or add under one name is content, a picture or a mesh: the higher mod's is
        // kept and both mods load, as each still works.) ConflictChecker applies the same rule before
        // the merge.
        const auto own_change = [&](BundleState::Slot& known, const Asset& asset, bool rewritten) {
            if (isBase || rewritten || asset.asset.kind != fb::AssetKind::resource || asset.asset.resourceType != luaScriptResourceType) return;
            if (!known.shipped || known.baseSha == asset.asset.sha1) return;
            auto& earlier = known.ownChange;
            for (const auto& [sha1, lost] : earlier)
                if (sha1 != asset.asset.sha1) conflict(report, modName, lost, asset.asset.name);
            earlier.emplace_back(asset.asset.sha1, modName);
        };
        // Of a mod contributing beside a variant, only the assets admitted for this bundle.
        const auto projection = contributor ? contributor->variant_projection.find(key) : decltype(contributor->variant_projection.end()){};
        const auto* admitted = contributor && projection != contributor->variant_projection.end() ? &projection->second : nullptr;
        std::ptrdiff_t ahead{};   // see BundleState::slot_of
        for (std::size_t position = 0; position < flat.size(); ++position) {
            auto& entry = flat[position];
            if (admitted && !admitted->contains(asset_key(entry.asset).text)) continue;
            if (skipped && skipped->contains(asset_key_text(entry.asset))) continue;
            entry.slot = state.slot_of(entry.asset, position, ahead);
            auto& known = state.slots[entry.slot];
            entry.base = isBase;
            entry.mod = owner;
            // A copy rewritten above (another mod's change, renumbered collision)
            // or added from another mod is not this mod's edit and does not lie in
            // this mod's archives: it is in the merged patch. Recorded as a
            // contribution it was read back from the mod's folder at the patch's
            // offset, the read failed, and the assets that really had two edits
            // (the item collections every cosmetic mod adds its items to) fell back
            // to one mod's copy.
            const bool rewritten = firstFile + position < inPatch.size() && inPatch[firstFile + position];
            // A mod's copy that is the game's adds nothing: the game's copy is recorded, first.
            const bool combinable = !rewritten && (entry.asset.kind == fb::AssetKind::ebx || entry.asset.kind == fb::AssetKind::resource);
            if (const auto original = repairedFrom.find(firstFile + position); original != repairedFrom.end()) {
                // Repaired above: what this mod changed is its copy as it ships it.
                known.history.push_back({&root, original->second.first, original->second.second,
                                             entry.asset.resourceMeta, isBase, entry.asset.resourceId, entry.asset.resourceType});
            } else if (combinable && !isBase && known.matches_game_copy(entry.asset.sha1)) {
                ++report.unchangedCopies;
            } else if (combinable) {
                // The contributor's own copy still sits at its original offset in
                // its own folder, which is where a later merge reads it from.
                auto unshifted = entry.file;
                if (placement && unshifted.location.patch)
                    if (const auto* directory = store.find_directory(unshifted.location.installChunk))
                        unshift(*placement, *directory, unshifted.location.archive, unshifted.offset);
                known.history.push_back(
                    {&root, unshifted, entry.asset.sha1, entry.asset.resourceMeta, isBase, entry.asset.resourceId, entry.asset.resourceType});
            }
            if (isBase) {
                known.shipped = true;
                known.baseSha = entry.asset.sha1;
            }
            own_change(known, entry, rewritten);
            if (known.asset == BundleState::Slot::none) {
                known.asset = state.assets.size();
                state.assets.push_back(std::move(entry));
                continue;
            }
            // A mod replacing an asset the base also ships wins over the base,
            // and the highest-priority mod wins over the mods below it.
            if (!isBase) {
                // Map mods rebuild shared bundles wholesale, so they carry the
                // base's copy of every asset they did not touch. That copy must
                // never win over a mod that actually changed the asset -- on
                // priority alone, a map mod's untouched shader tables reverted
                // a costume mod's, and its clothing rendered wrong.
                const auto& previous = state.assets[known.asset];
                if (known.shipped && entry.asset.sha1 == known.baseSha && previous.asset.sha1 != known.baseSha)
                    continue;
                // Two mods rewriting one non-EBX asset cannot both be honoured;
                // say so, because the loser silently loses whatever it shipped.
                if (entry.asset.kind == fb::AssetKind::chunk && !previous.base &&
                    previous.asset.sha1 != entry.asset.sha1) {
                    report.notes.push_back("contested chunk " + entry.asset.name +
                        ": kept the highest-priority copy");
                }
                // Two mods each adding a different asset under one name: a bundle
                // holds one asset per name, so the lower-priority mod's is gone,
                // and whatever of that mod's still names it by guid finds nothing
                // (an item list entry is dropped for that further down).
                if (entry.asset.kind != fb::AssetKind::chunk && !rewritten && previous.mod &&
                    previous.mod != owner && previous.asset.sha1 != entry.asset.sha1 &&
                    !known.shipped) {
                    // (Mesh variation databases are combined further down, not replaced.)
                    if (entry.asset.kind != fb::AssetKind::ebx || !fb::ebx::variation_database_name(entry.asset.name)) {
                        auto& [count, example] = replaced[*previous.mod];
                        if (!count++) example = entry.asset.name;
                    }
                    state.displaced.emplace_back(entry.slot, previous.asset.sha1);
                }
                // Whichever version is kept, it is still the chunk the game lists there.
                entry.record.shipped = previous.record.shipped;
                state.assets[known.asset] = std::move(entry);
            }
        }
        for (const auto& [other, clash] : replaced)
            report.notes.push_back(other + ": " + bundle.name + ": " + std::to_string(clash.first) +
                " added asset(s) share a name with ones " + modName + " adds, e.g. " + clash.second +
                "; the merged bundle keeps " + modName + "'s");
    };

    if (base) for (const auto& bundle : base->bundles) absorb(bundle, nullptr, true, baseRoot, nullptr, nullptr, nullptr, nullptr);
    const auto baseBundles = order.size();
    std::set<fb::Guid> allTocChunks;
    if (base) for (const auto& chunk : base->chunks)
        if (!chunk.removed) allTocChunks.insert(chunk.guid);
    for (const auto& source : sources)
        for (const auto& chunk : source.toc.chunks)
            if (!chunk.removed) allTocChunks.insert(chunk.guid);
    std::map<fb::Guid, fb::Guid> renamedChunks;
    // Lowest priority first, so the highest-priority mod overwrites the rest.
    for (auto source = sources.rbegin(); source != sources.rend(); ++source) {
        std::set<fb::Guid> tocChunks;
        for (const auto& chunk : source->toc.chunks)
            if (!chunk.removed) tocChunks.insert(chunk.guid);
        for (const auto& bundle : source->toc.bundles)
            absorb(bundle, source->placement, false, source->root, &tocChunks, &allTocChunks, &renamedChunks, source->mod);
    }

    for (const auto& name : order) {
        auto& state = states.at(ascii_lower(name));
        std::vector<std::byte> region;
        if (state.opaque) {
            region = fb::write_bundle_region(state.files, {});
        } else {
            // A placement that is not a patch one still lives in the
            // base install, whichever mod's copy referenced it.
            const auto decode = [&](const Contribution& from) {
                return fb::decode_cas(
                    store.read(from.file.location.patch ? *from.root : baseRoot,
                               from.file.location, from.file.offset, from.file.size),
                    {gameRoot});
            };
            HeldAssets held(state, decode);
            // The mesh variation databases mods give one name in this bundle, combined entry by
            // entry; false when it is not one or fewer than two mods changed it, for the rest of
            // the merge to treat as any other document.
            const auto combine_variations = [&](Asset& entry, const auto& copies, const Contribution* baseCopy,
                                                const auto& read) {
                // One copy per content, the last absorbed (the highest mod's) of those alike.
                std::vector<const Contribution*> mods;
                for (const auto& contribution : copies) {
                    if (contribution.base || (baseCopy && contribution.sha1 == baseCopy->sha1)) continue;
                    std::erase_if(mods, [&](const Contribution* other) { return other->sha1 == contribution.sha1; });
                    mods.push_back(&contribution);
                }
                if (mods.size() < 2) return false;
                const auto mod_of = [&](const Contribution* copy) { return catalog_name(*copy->root); };
                try {
                    std::optional<fb::ebx::Document> game;
                    if (baseCopy) game = fb::ebx::read_document(read(*baseCopy));
                    std::vector<fb::ebx::Document> documents;
                    for (const auto* copy : mods) documents.push_back(fb::ebx::read_document(read(*copy)));
                    if ((game && !fb::ebx::variation_database(*game)) ||
                        !std::ranges::all_of(documents, [](const fb::ebx::Document& document) {
                            return fb::ebx::variation_database(document); }))
                        return false;
                    std::vector<const fb::ebx::Document*> pointers;
                    for (const auto& document : documents) pointers.push_back(&document);
                    const auto merged = fb::ebx::merge_variation_databases(game ? &*game : nullptr, pointers);
                    for (const auto& left : merged.left)
                        report.notes.push_back(mod_of(mods[left.copy]) + ": " + entry.asset.name +
                            ": its mesh entries could not be put into the merged database (" + left.why +
                            "), so its props are drawn invisible");
                    // Whose props draw with another mod's materials: one entry per mesh to the game.
                    std::map<std::pair<std::size_t, std::size_t>, std::pair<std::size_t, std::string>> clashes;
                    for (const auto& clash : merged.clashes) {
                        auto& [count, example] = clashes[{clash.lost, clash.kept}];
                        if (!count++) example = clash.mesh;
                    }
                    for (const auto& [pair, clash] : clashes)
                        report.notes.push_back(mod_of(mods[pair.first]) + ": " + entry.asset.name + ": " +
                            std::to_string(clash.first) + " mesh entry(ies) that " + mod_of(mods[pair.second]) +
                            " gives other materials, e.g. the mesh " + clash.second + "; the merged database keeps " +
                            mod_of(mods[pair.second]) + "'s");
                    auto rebuilt = fb::ebx::write_document(merged.document);
                    if (auto repaired = fb::ebx::repair_type_fixups(rebuilt)) rebuilt = std::move(repaired->bytes);
                    const auto placement = store.write(state.manifestChunk, manifestArchive, fb::encode_cas(rebuilt, {gameRoot}));
                    entry.file = placement;
                    entry.asset.sha1 = sha1_of(rebuilt);
                    entry.asset.originalSize = rebuilt.size();
                    used.emplace(placement.location.installChunk, placement.location.archive);
                    std::string names;
                    for (const auto* copy : mods) names += (names.empty() ? "" : ", ") + mod_of(copy);
                    report.notes.push_back(entry.asset.name + ": combined the mesh variation databases of " +
                        std::to_string(mods.size()) + " mods (" + names + "): " + std::to_string(merged.entries) +
                        " mesh entries, " + std::to_string(merged.added) + " brought in from " +
                        (game ? "the mods" : "mods below the highest") +
                        (game ? ", " + std::to_string(merged.changed) + " of the game's changed" : std::string()) +
                        (merged.clashes.empty() ? std::string() : ", " + std::to_string(merged.clashes.size()) + " disagreed"));
                    ++report.mergedAssets;
                } catch (const std::exception& failure) {
                    report.notes.push_back(entry.asset.name + ": kept " + (entry.mod ? *entry.mod + "'s" : std::string("one mod's")) +
                        " mesh variation database whole, the others could not be combined with it (" + failure.what() +
                        "); the other mods' props are drawn invisible");
                }
                return true;
            };
            // Two mods rewriting one EBX asset is the case layering can never
            // answer: whichever copy wins, the other mod's additions are gone.
            // Combining the documents is the only shape that keeps both.
            for (auto& entry : state.assets) {
                const auto shaderTable = entry.asset.kind == fb::AssetKind::resource &&
                    (entry.asset.resourceType == fb::shader::programLookupType ||
                     entry.asset.resourceType == fb::shader::textureLookupType);
                // Cosmetic mods each register their presets in the character
                // bundle-reference table; the winning copy alone would leave the
                // other mods' items pointing at presets the game cannot find.
                const auto refTable = entry.asset.kind == fb::AssetKind::resource &&
                    fb::bundle_ref::is_table(entry.asset.name);
                // A material key resolves only when a depot of its bundle has its row: mods that
                // each add materials to one of the game's depots need every one of their rows.
                const auto depot = entry.asset.kind == fb::AssetKind::resource &&
                    entry.asset.resourceType == fb::shader_depot::resourceType;
                if (entry.asset.kind != fb::AssetKind::ebx && !shaderTable && !refTable && !depot) continue;
                const auto& copies = state.slots[entry.slot].history;
                if (copies.empty()) continue;
                const Contribution* baseCopy{};
                for (const auto& contribution : copies)
                    if (contribution.base) { baseCopy = &contribution; break; }
                // A level's mesh variation database: every prop mod adds one under the same name,
                // and a mesh without an entry in it is drawn invisible (mesh_variation_merge.h).
                if (entry.asset.kind == fb::AssetKind::ebx && fb::ebx::variation_database_name(entry.asset.name) &&
                    combine_variations(entry, copies, baseCopy, decode))
                    continue;
                if (!baseCopy) continue;
                // Both mods rebuild the whole bundle, so only the assets whose
                // content actually moved away from the base are contested.
                std::vector<const Contribution*> edits;
                for (const auto& contribution : copies)
                    if (!contribution.base && contribution.sha1 != baseCopy->sha1)
                        edits.push_back(&contribution);
                // An item list is looked at even when one mod alone changed it:
                // what its entries name has to be in the bundle either way.
                const auto named = entry.asset.kind == fb::AssetKind::ebx && item_list_name(entry.asset.name);
                if (edits.size() < 2 && !(named && edits.size() == 1)) continue;
                // How an item looks is content: the copy kept whole is no conflict (content_type).
                bool content{};
                try {
                    const auto baseBytes = decode(*baseCopy);
                    std::vector<std::vector<std::byte>> editBytes;
                    for (const auto* edit : edits) editBytes.push_back(decode(*edit));

                    std::vector<std::byte> rebuilt;
                    auto rebuiltMeta = entry.asset.resourceMeta;
                    std::string what;
                    if (refTable) {
                        std::vector<fb::bundle_ref::Table> tables;
                        for (std::size_t index = 0; index < editBytes.size(); ++index)
                            tables.push_back({editBytes[index], edits[index]->resourceMeta});
                        const auto table = fb::bundle_ref::merge({baseBytes, baseCopy->resourceMeta}, tables);
                        // A copy that could not be used leaves its mod's items without presets: that mod
                        // is left out (MergeReport::problems), not the others that changed the table.
                        for (const auto& refused : table.refused)
                            report.problems[catalog_name(*edits[refused.edit]->root)].push_back(
                                entry.asset.name + ": this mod's copy cannot be used (" + refused.why + ")");
                        if (!table.added) continue;
                        rebuilt = table.resource;
                        rebuiltMeta = table.resourceMeta;
                        what = std::to_string(table.added) + " preset(s)";
                        if (table.conflicts)
                            what += ", " + std::to_string(table.conflicts) + " disagreed";
                        // Mods number their presets alike, so two can share a leaf
                        // name the table has one row for. Both are registered; say
                        // whose name the other answers to, so an item that shows
                        // the wrong preset can be traced to its mod.
                        std::map<std::size_t, std::pair<std::size_t, std::string>> shadowed;
                        for (const auto& clash : table.shadowed) {
                            auto& [count, example] = shadowed[clash.edit];
                            if (!count++) example = clash.path + " and " + clash.holder;
                        }
                        for (const auto& [index, clash] : shadowed)
                            report.notes.push_back(catalog_name(*edits[index]->root) + ": " +
                                std::to_string(clash.first) + " preset(s) share a short name with another mod's, e.g. " +
                                clash.second + "; they are registered by their full path only");
                    } else if (depot) {
                        std::vector<fb::shader_depot::Resource> depots;
                        for (std::size_t index = 0; index < editBytes.size(); ++index)
                            depots.push_back({editBytes[index], edits[index]->resourceMeta});
                        const auto table = fb::shader_depot::merge({baseBytes, baseCopy->resourceMeta}, depots);
                        if (!table.added && !table.changed && table.clashes.empty()) continue;
                        rebuilt = table.depot.resource;
                        rebuiltMeta = table.depot.resourceMeta;
                        what = std::to_string(table.added) + " material row(s) added, " + std::to_string(table.changed) +
                               " of the game's changed";
                        if (!table.clashes.empty()) what += ", " + std::to_string(table.clashes.size()) + " disagreed";
                        const auto mod_name = [&](std::size_t index) { return catalog_name(*edits[index]->root); };
                        // Whose materials draw with another mod's parameters: the key is one key to the game.
                        std::map<std::pair<std::size_t, std::size_t>, std::pair<std::size_t, std::uint64_t>> clashes;
                        for (const auto& clash : table.clashes) {
                            auto& [count, example] = clashes[{clash.earlier, clash.later}];
                            if (!count++) example = clash.key;
                        }
                        for (const auto& [pair, clash] : clashes) {
                            char key[19]{};
                            std::snprintf(key, sizeof(key), "0x%016llx", static_cast<unsigned long long>(clash.second));
                            report.notes.push_back(mod_name(pair.first) + ": " + entry.asset.name + ": " + std::to_string(clash.first) +
                                " material key(s) that " + mod_name(pair.second) + " gives other parameters, e.g. " + key +
                                "; the merged depot keeps " + mod_name(pair.second) + "'s, and " + mod_name(pair.first) +
                                "'s materials of those keys draw with them");
                            conflict(report, mod_name(pair.second), mod_name(pair.first), entry.asset.name);
                        }
                        if (table.identityClashes)
                            report.notes.push_back(entry.asset.name + ": " + std::to_string(table.identityClashes) +
                                " parameter block(s) of different content share an identity; the game keeps the first it loads");
                    } else if (shaderTable) {
                        // Texture rows use the stock union. Program rows must
                        // address the graph already selected for this bundle.
                        std::vector<fb::shader::Table> tables;
                        for (std::size_t index = 0; index < editBytes.size(); ++index)
                            tables.push_back({editBytes[index], edits[index]->resourceMeta});
                        // Preserve the selected contributor's program graph and its
                        // bundle ownership. A base-table union would discard its
                        // custom programs; importing foreign heaps is unsafe.
                        const Contribution* retained = baseCopy;
                        for (const auto& contribution : copies)
                            if (contribution.sha1 == entry.asset.sha1) retained = &contribution;
                        const auto* selected = retained;
                        auto retainedBytes = decode(*retained);
                        const fb::shader::Table stockTable{baseBytes, baseCopy->resourceMeta};
                        // Which edits' own programs may be brought into the retained graph (below).
                        const auto importable = std::make_unique<bool[]>(edits.size());
                        if (entry.asset.resourceType == fb::shader::programLookupType) {
                            // Apply identical ownership checks to the winning and
                            // lower-priority custom graphs. Unproved custom heaps
                            // fall back to stock, keeping safe stock aliases usable.
                            // Of each mod with resources of its own in this bundle: whether the bundle
                            // keeps every one of them as that mod ships it, and whether shader bytecode
                            // is among them. Gone through once for all the mods, when first asked: the
                            // root level has a copy from every map, and going through the bundle for
                            // each of them was seconds of a merge of a hundred maps (2026-11-14).
                            struct Delivered {
                                bool retained{true}, bytecode{};
                            };
                            std::optional<std::map<const fs::path*, Delivered>> delivered;
                            const auto usable = [&](const fb::shader::Table& candidate, const Contribution* source) {
                                if (fb::shader::same_program_graph(candidate, stockTable)) return true;
                                if (!fb::shader::preserves_stock_programs(candidate, stockTable)) return false;
                                if (!delivered) {
                                    delivered.emplace();
                                    for (const auto& resource : state.assets) {
                                        if (resource.asset.kind != fb::AssetKind::resource ||
                                            resource.asset.resourceType == fb::shader::programLookupType ||
                                            resource.asset.resourceType == fb::shader::textureLookupType ||
                                            fb::bundle_ref::is_table(resource.asset.name)) continue;
                                        for (const auto& copy : state.slots[resource.slot].history) {
                                            if (copy.base) continue;
                                            auto& own = (*delivered)[copy.root];
                                            if (copy.resourceType == fb::shader::bytecodeType) own.bytecode = true;
                                            if (copy.sha1 != resource.asset.sha1 || copy.resourceMeta != resource.asset.resourceMeta ||
                                                copy.resourceId != resource.asset.resourceId || copy.resourceType != resource.asset.resourceType)
                                                own.retained = false;
                                        }
                                    }
                                }
                                const auto own = delivered->find(source->root);
                                return own != delivered->end() && own->second.retained && own->second.bytecode;
                            };
                            if (!usable({retainedBytes, retained->resourceMeta}, retained)) {
                                report.notes.push_back(entry.asset.name + ": custom graph ownership or stock preservation could not be proved; retaining stock programs");
                                retained = baseCopy;
                                retainedBytes = baseBytes;
                            }
                            if (fb::shader::only_stock_aliases({retainedBytes, retained->resourceMeta}, stockTable)) {
                                // `edits` is lowest priority first, as the copies were absorbed: the
                                // highest-priority usable graph is the one kept.
                                for (std::size_t i = edits.size(); i-- > 0;) {
                                    const fb::shader::Table candidate{editBytes[i], edits[i]->resourceMeta};
                                    if (fb::shader::same_program_graph(candidate, stockTable) || !usable(candidate, edits[i])) continue;
                                    retained = edits[i];
                                    retainedBytes = editBytes[i];
                                    break;
                                }
                            }
                            // Every other mod with programs of its own that passes the same checks
                            // (the bundle keeps its compiled programs as it ships them) has them
                            // brought into the retained graph, rather than its materials left out:
                            // a plugin's wall beside a map with shaders of its own (2026-11-16).
                            for (std::size_t i = 0; i < edits.size(); ++i) {
                                const fb::shader::Table candidate{editBytes[i], edits[i]->resourceMeta};
                                importable[i] = edits[i] != retained && !fb::shader::same_program_graph(candidate, stockTable) &&
                                                usable(candidate, edits[i]);
                            }
                        }
                        const fb::shader::Table baseTable =
                            entry.asset.resourceType == fb::shader::programLookupType
                                ? fb::shader::Table{retainedBytes, retained->resourceMeta}
                                : fb::shader::Table{baseBytes, baseCopy->resourceMeta};
                        const auto table = entry.asset.resourceType == fb::shader::programLookupType
                            ? fb::shader::merge_program_lookup(baseTable, tables, {baseBytes, baseCopy->resourceMeta},
                                                               {importable.get(), edits.size()})
                            : fb::shader::merge_texture_lookup(baseTable, tables);
                        if (table.imported)
                            report.notes.push_back(entry.asset.name + ": " + std::to_string(table.imported) +
                                " shader program(s) of other mods brought into the bundle's shader database");
                        if (table.outside) {
                            // Whose programs the bundle keeps, and whose it could not take: a material
                            // left out is drawn by nothing, and this is the one line that says why
                            // (a plugin's wall that never showed, 2026-11-16).
                            std::string whose = retained->base ? "the game's own" : catalog_name(*retained->root) + "'s";
                            std::string others;
                            if (entry.asset.resourceType == fb::shader::programLookupType)
                                for (std::size_t i = 0; i < edits.size(); ++i)
                                    if (edits[i] != retained && !fb::shader::same_program_graph({editBytes[i], edits[i]->resourceMeta}, baseTable) &&
                                        !fb::shader::same_program_graph({editBytes[i], edits[i]->resourceMeta}, stockTable))
                                        others += (others.empty() ? "" : ", ") + catalog_name(*edits[i]->root);
                            report.notes.push_back(entry.asset.name + ": " + std::to_string(table.outside) +
                                " material row(s) left out: their graph or indices do not match the retained "
                                "bundle shader database (it keeps " + whose + " shader programs" +
                                (others.empty() ? "" : "; with programs of their own and not kept: " + others) + ")");
                        }
                        if (!table.added && !table.removed && !table.imported && retained == selected) {
                            if (table.conflicts) report.notes.push_back(entry.asset.name + ": " + std::to_string(table.conflicts) +
                                " material row(s) disagreed; retained graph rows win");
                            continue;
                        }
                        rebuilt = table.resource;
                        rebuiltMeta = table.resourceMeta;
                        what = std::to_string(table.added) + " material row(s)";
                        if (table.conflicts)
                            what += ", " + std::to_string(table.conflicts) + " disagreed";
                    } else {
                        const auto baseDocument = fb::ebx::read_document(baseBytes);
                        content = content_type(baseDocument.rootType);
                        const auto itemList = ascii_lower(baseDocument.rootType) == item_list_type;
                        if (edits.size() < 2 && !itemList) continue;
                        // A material grid is a square interaction matrix whose rows are
                        // addressed by slot numbers baked into each map's collision.
                        // Two mods that each appended surfaces both claim the same
                        // slots, so a plain merge would hand one map's triangles the
                        // other map's materials. The grid plan combines them instead
                        // and renumbers the collision (mod_merge_grid.cpp).
                        if (ascii_lower(baseDocument.rootType).find("materialgrid") != std::string::npos) {
                            if (grid.payload.empty())
                                report.notes.push_back(entry.asset.name + ": " + std::to_string(edits.size()) +
                                    " mods edit the shared material grid; kept the highest-priority copy");
                            continue;
                        }
                        std::vector<fb::ebx::Document> editDocuments;
                        for (const auto& bytes : editBytes)
                            editDocuments.push_back(fb::ebx::read_document(bytes));
                        std::vector<const fb::ebx::Document*> pointers;
                        for (const auto& document : editDocuments) pointers.push_back(&document);
                        // An item a mod lists is an asset that mod adds to this bundle.
                        // When it is not here (another mod added a different asset
                        // under its name, or the mod was built on top of a mod that
                        // is not installed) the entry goes: the mod loses that item,
                        // which it had already lost, and the game still starts.
                        // An item the player left out of its mod goes the same way: its
                        // asset was not merged from that mod's copy, so its entry stays
                        // only where another mod's copy of the item is in the bundle.
                        const fb::ebx::CarryImport inBundle = [&](const fb::ebx::ImportReference& item) {
                            // What the game's own list names is the game's to answer for.
                            if (std::ranges::any_of(baseDocument.imports, [&](const fb::ebx::ImportReference& known) {
                                    return known.fileGuid == item.fileGuid; }))
                                return true;
                            if (overrides.left_out_documents.contains(item.fileGuid)) return held.added(item.fileGuid);
                            return held.holds(item.fileGuid);
                        };
                        // Any other list loses an entry only when what it names was in
                        // this bundle and another mod's asset of the same name took its
                        // place: nothing else is known about where its entries live.
                        const fb::ebx::CarryImport notReplaced = [&](const fb::ebx::ImportReference& named) {
                            return !held.replacement(named.fileGuid) || held.holds(named.fileGuid);
                        };
                        fb::ebx::MergeSummary summary;
                        auto combined = fb::ebx::merge_documents(baseDocument, pointers, &summary,
                                                                 itemList ? inBundle : notReplaced);
                        const auto mod_of = [&](std::size_t edit) { return catalog_name(*edits[edit]->root); };
                        if (summary.dropped.empty() && !summary.instances && !summary.arrayEntries) {
                            // One mod's copy with nothing to leave out stays as that mod wrote it.
                            if (edits.size() < 2) continue;
                            // The same change from each of them is one change.
                            if (std::ranges::all_of(edits, [&](const Contribution* edit) {
                                    return edit->sha1 == edits.front()->sha1; })) continue;
                            // Nothing was added to it, so each mod changed what was there.
                            // Values changed in place combine; when that is not all of
                            // some mod's change, the copy already kept stays whole, and
                            // the others' changes to it are not in the game.
                            if (!summary.changed() || !summary.exact()) {
                                std::set<std::string> others;
                                for (std::size_t index = 0; index < edits.size(); ++index)
                                    if (edits[index]->sha1 != entry.asset.sha1) others.insert(mod_of(index));
                                if (entry.mod) others.erase(*entry.mod);
                                std::string names;
                                for (const auto& other : others) names += (names.empty() ? "" : ", ") + other;
                                if (entry.mod && !content)
                                    for (const auto& other : others) conflict(report, *entry.mod, other, entry.asset.name);
                                if (!others.empty())
                                    report.notes.push_back(entry.asset.name + ": kept " +
                                        (entry.mod ? *entry.mod + "'s copy" : std::string("the highest-priority copy")) +
                                        " whole; the changes " + names + " made to it are of a kind that cannot be "
                                        "combined with it and are not in the game");
                                continue;
                            }
                        }
                        rebuilt = fb::ebx::write_document(combined);
                        what = std::to_string(summary.instances) + " instance(s), " +
                               std::to_string(summary.arrayEntries) + " list entries";
                        if (summary.values) what += ", " + std::to_string(summary.values) + " changed value(s)";
                        if (summary.entries) what += ", " + std::to_string(summary.entries) + " entries put into or taken out of inner lists";
                        if (summary.taken) what += ", " + std::to_string(summary.taken) + " instance(s) taken whole";
                        if (summary.contested) what += ", " + std::to_string(summary.contested) + " disagreed";
                        if (summary.repeated)
                            what += ", " + std::to_string(summary.repeated) + " repeated entry(ies) listed once";
                        // The merged copy is the game's with what the mods added: a mod's
                        // change to what was already there is in it only when it is one
                        // that could be taken.
                        for (const auto index : summary.uncarried)
                            report.notes.push_back(mod_of(index) + ": " + entry.asset.name +
                                ": the merged copy has what this mod added to it, but not its changes to what "
                                "the game's copy already held");
                        std::map<std::size_t, std::vector<fb::Guid>> left;   // by edit
                        std::map<std::size_t, std::size_t> chosen;           // by edit: the items the player left out
                        for (const auto& gone : summary.dropped) {
                            if (overrides.left_out_documents.contains(gone.target.fileGuid)) ++chosen[gone.edit];
                            else left[gone.edit].push_back(gone.target.fileGuid);
                        }
                        for (const auto& [index, count] : chosen)
                            report.notes.push_back(mod_of(index) + ": " + entry.asset.name + ": " + std::to_string(count) +
                                " item(s) the player left out are not in the list");
                        for (const auto& [index, guids] : left) {
                            // Name the mod whose asset took the item's name, when that is why.
                            const Asset* taken{};
                            for (const auto& guid : guids) {
                                taken = held.replacement(guid);
                                if (taken) break;
                            }
                            report.notes.push_back(mod_of(index) + ": " + entry.asset.name +
                                ": " + std::to_string(guids.size()) + (itemList ? " item(s)" : " entry(ies)") +
                                " left out of the list because the merged "
                                "bundle does not hold them, e.g. " +
                                (taken ? taken->asset.name + ", replaced by " + (taken->mod ? *taken->mod : "another mod") +
                                             "'s asset of the same name"
                                       : "the asset with guid " + guids.front().string() +
                                             ", which no enabled mod adds to the bundle"));
                        }
                    }
                    if (entry.asset.kind == fb::AssetKind::ebx)
                        if (auto repaired = fb::ebx::repair_type_fixups(rebuilt)) {
                            rebuilt = std::move(repaired->bytes);
                            report.notes.push_back(entry.asset.name + ": " + std::to_string(repaired->removed) +
                                " type reference(s) on another fixup's slot taken out of the merged copy");
                        }
                    const auto placement = store.write(state.manifestChunk, manifestArchive,
                                                       fb::encode_cas(rebuilt, {gameRoot}));
                    entry.file = placement;
                    entry.asset.resourceMeta = std::move(rebuiltMeta);
                    entry.asset.sha1 = sha1_of(rebuilt);
                    entry.asset.originalSize = rebuilt.size();
                    used.emplace(placement.location.installChunk, placement.location.archive);
                    if (edits.size() < 2) continue;
                    report.notes.push_back(entry.asset.name + ": combined " +
                        std::to_string(edits.size()) + " edits (" + what + ")");
                    ++report.mergedAssets;
                } catch (const std::exception& failure) {
                    report.notes.push_back(entry.asset.name +
                        ": kept the highest-priority copy, the edits could not be combined (" +
                        failure.what() + ")");
                    if (entry.mod && !content)
                        for (const auto& contribution : copies)
                            if (!contribution.base && contribution.sha1 != baseCopy->sha1 && contribution.sha1 != entry.asset.sha1)
                                conflict(report, *entry.mod, catalog_name(*contribution.root), entry.asset.name);
                }
            }

            if (!grid.payload.empty() && ascii_lower(name) == grid.bundle) {
                const auto found = state.slotAt.find(AssetKey(std::to_string(static_cast<int>(fb::AssetKind::ebx)) + ':' + grid.asset));
                if (found == state.slotAt.end() || state.slots[found->second].asset == BundleState::Slot::none) {
                    report.notes.push_back("material grid: " + grid.asset + " is not in " + name +
                        "; the combined grid was not published");
                } else {
                    auto& entry = state.assets[state.slots[found->second].asset];
                    entry.file = store.write(state.manifestChunk, manifestArchive,
                                             fb::encode_cas(grid.payload, {gameRoot}));
                    entry.asset.sha1 = sha1_of(grid.payload);
                    entry.asset.originalSize = grid.payload.size();
                    used.emplace(entry.file.location.installChunk, entry.file.location.archive);
                    ++report.mergedAssets;
                }
            }

            // The merged bundle holds every mod's chunks, so its chunk metadata has
            // to describe them all, and in the game's own form: a record for each
            // chunk, in the order of the chunks' guids. With the game's list alone,
            // or with the lists the mods ship (which are not in that order, and
            // have lost the records their tools wrote over), the meshes and textures
            // of costumes built on one game costume never stream in.
            std::vector<std::byte> metadata;
            {
                std::vector<ChunkRecord> records;
                std::size_t fromMods{};
                for (const auto& entry : state.assets) {
                    if (entry.asset.kind != fb::AssetKind::chunk) continue;
                    records.push_back(entry.record);
                    fromMods += entry.record.shipped == ChunkRecord::none || entry.record.copy != state.gameMetadata;
                }
                try {
                    metadata = merge_chunk_metadata(state.metadata, records, state.gameMetadata, state.shippedChunks);
                    if (fromMods && state.gameMetadata != ChunkRecord::none &&
                        metadata != state.metadata[state.gameMetadata])
                        report.notes.push_back(name + ": chunk metadata written again for " + std::to_string(records.size()) +
                            " chunks, " + std::to_string(fromMods) + " of them added, changed or carried by mods");
                } catch (const std::exception& failure) {
                    if (!state.metadata.empty()) metadata = state.metadata.front();
                    report.notes.push_back(name + ": the copies' chunk metadata could not be put together (" + failure.what() +
                        "); kept the first copy's, so chunks mods add to this bundle may not load");
                }
            }
            fb::BinaryBundle manifest;
            std::vector<fb::BundleFileInfo> files;
            build_manifest(state.assets, metadata, manifest, files);
            if (!state.casBacked) {
                region = fb::write_bundle_region(files, fb::write_binary_bundle(manifest));
            } else {
                // The merged manifest goes back into the patch's own archive,
                // stored raw like the ones it replaces, and becomes the region's
                // first placement again.
                const auto placement = store.write(state.manifestChunk, manifestArchive,
                                                   fb::write_binary_bundle(manifest));
                used.emplace(placement.location.installChunk, placement.location.archive);
                files.insert(files.begin(), placement);
                region = fb::write_bundle_region(files, {});
                ++report.mergedBundles;
            }
        }
        merged.bundles.push_back({name, std::move(region), 1});
    }

    std::map<fb::Guid, std::size_t> chunkAt;
    // A chunk entry identical to the base's is a mod carrying it unchanged.
    std::map<fb::Guid, fb::TocChunk> baseChunk;
    if (base) for (const auto& chunk : base->chunks) {
        baseChunk.emplace(chunk.guid, chunk);
        if (chunkAt.emplace(chunk.guid, merged.chunks.size()).second) merged.chunks.push_back(chunk);
    }
    const auto same = [](const fb::TocChunk& left, const fb::TocChunk& right) {
        return left.location == right.location && left.offset == right.offset &&
               left.size == right.size && left.removed == right.removed;
    };
    for (auto source = sources.rbegin(); source != sources.rend(); ++source) {
        for (auto chunk : source->toc.chunks) {
            store.shift(chunk.location, chunk.offset, source->placement);
            if (chunk.location.patch && !chunk.removed)
                used.emplace(chunk.location.installChunk, chunk.location.archive);
            const auto at = chunkAt.find(chunk.guid);
            if (at != chunkAt.end()) {
                const auto shipped = baseChunk.find(chunk.guid);
                const auto carried = shipped != baseChunk.end() && same(chunk, shipped->second);
                const auto changed = shipped != baseChunk.end() && !same(merged.chunks[at->second], shipped->second);
                if (!(carried && changed)) merged.chunks[at->second] = chunk;
                continue;
            }
            chunkAt.emplace(chunk.guid, merged.chunks.size());
            merged.chunks.push_back(chunk);
        }
    }
    // This superbundle resolves chunks from its own TOC: the audio of a song another
    // mod added to a bundle copied here has to be listed here as well.
    for (const auto& name : addedFrom) {
        const auto found = overrides.chunks.find(name);
        if (found == overrides.chunks.end()) continue;
        std::size_t listed{};
        for (const auto& chunk : found->second) {
            if (!chunkAt.emplace(chunk.guid, merged.chunks.size()).second) continue;
            merged.chunks.push_back(chunk);
            used.emplace(chunk.location.installChunk, chunk.location.archive);
            ++listed;
        }
        if (listed) report.notes.push_back(relative + ": " + std::to_string(listed) + " chunk(s) from " + name);
    }
    for (const auto& [oldGuid, newGuid] : renamedChunks) {
        if (chunkAt.contains(newGuid)) continue;
        const auto found = chunkAt.find(oldGuid);
        if (found == chunkAt.end()) continue;
        auto chunk = merged.chunks[found->second];
        if (chunk.removed) continue;
        chunk.guid = newGuid;
        chunkAt.emplace(newGuid, merged.chunks.size());
        merged.chunks.push_back(chunk);
        if (chunk.location.patch) used.emplace(chunk.location.installChunk, chunk.location.archive);
    }

    if (sources.size() > 1) {
        report.notes.push_back(relative + ": combined " + std::to_string(sources.size()) +
            " mods over " + std::to_string(baseBundles) + " base bundle(s)");
    }
    for (const auto& [modName, fault] : archiveFaults) {
        std::string text = relative + ": " + std::to_string(fault.bundles) + " bundle(s) point outside the "
            "archives this mod ships (" + std::to_string(fault.missing) + " file(s) in archives that are not "
            "there, " + std::to_string(fault.overrun) + " past the end of one); e.g. " + fault.example +
            ". The mod folder is incomplete or from a different build: reinstall it whole";
        report.notes.push_back(modName + ": " + text);
        report.problems[modName].push_back(std::move(text));
    }
    return merged;
}

} // namespace dingosdk::mods::detail
