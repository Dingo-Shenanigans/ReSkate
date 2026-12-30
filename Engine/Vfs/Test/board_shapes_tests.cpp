// Board shapes (Engine/Vfs/board_shapes.h): what is made of a variant that brings its own deck, on a small made-up game;
// which one the player's board has; and what the list of mods does with them. No game files are needed.
//
// The made-up game has a deck (a blueprint that names a mesh), the texture of the plain grip cutout, the item that wears
// it, the list the item is in and the table that says where the game finds each. The variant has a mesh of its own in
// place of the deck's, and a mask of its own that only a material names.
#include "Engine/Core/Text/ascii.h"
#include "Engine/Resource/binary_bundle.h"
#include "Engine/Resource/bundle_ref_table.h"
#include "Engine/Resource/cas_codec.h"
#include "Engine/Resource/ebx_carry.h"
#include "Engine/Resource/ebx_document.h"
#include "Engine/Resource/mesh_set.h"
#include "Engine/Resource/texture.h"
#include "Engine/Resource/toc.h"
#include "Engine/Vfs/Test/bundle_ref_test_tables.h"
#include "Engine/Vfs/board_shape_maker.h"
#include "Engine/Vfs/board_shape_names.h"
#include "Engine/Vfs/board_shapes.h"
#include "Engine/Vfs/mod_catalog.h"
#include "Engine/Vfs/mod_item_sources.h"
#include "Engine/Vfs/mod_materials.h"
#include "Engine/Vfs/mod_merge.h"
#include "Engine/Vfs/mod_merge_internal.h"
#include "Engine/Vfs/native_db.h"
#include "Engine/Game/Build/supported_build.h"

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace fb = dingosdk::frostbite;
namespace ebx = dingosdk::frostbite::ebx;
namespace db = dingosdk::native_db;
using namespace dingosdk;

namespace {
using Bytes = std::vector<std::byte>;
using fb::AssetKind;

constexpr std::uint32_t package = 0x1234, mesh_set_type = 0x49b156d4, depot_type = 0x73312045;
constexpr char shared_bundle[] = "win32/characters/customization/configs/cas_main_sharedbundle";
constexpr char board_bundle[] = "win32/characters/customization/presets";   // as the test tables call every bundle
constexpr char preset_table[] = "characters/customization/configs/cas_main_bundlereftable";
constexpr char variation_database[] = "win32/characters/customization/presets/meshvariationdb_win32";
constexpr char deck[] = "characters/skateboard/deck", deck_mesh[] = "characters/skateboard/deck_mesh", deck_mask[] = "characters/skateboard/deck_msk";
constexpr char cutout[] = "characters/skateboard/gripcutout_plain";
constexpr char jacket[] = "characters/customization/tops/jacket", jacket_mesh[] = "characters/customization/tops/jacket_mesh", jacket_color[] = "characters/customization/tops/jacket_c";
constexpr char item_list[] = "items/itemmastercollection";
constexpr char plain_item[] = "items/boardtapetextures/own_deckgripcutout_gen_popsicle_00001";
constexpr char plain_key[] = "Own_DeckGripCutout_Gen_Popsicle_00001";

int failures = 0;
void expect(bool ok, const std::string& what) {
    if (ok) return;
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
}

fb::Guid guid(unsigned seed) {
    fb::Guid value;
    value.bytes.fill(static_cast<std::byte>(seed));
    return value;
}
std::uint32_t hash_of(std::string_view name) {
    std::uint32_t value = 5381;
    for (const char c : name) value = value * 33U ^ static_cast<unsigned char>(c);
    return value;
}
template <class T> void put(Bytes& bytes, std::size_t at, T value) { std::memcpy(bytes.data() + at, &value, sizeof(value)); }
void write(const fs::path& path, std::span<const std::byte> bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}
void write(const fs::path& path, const std::string& text) { write(path, std::as_bytes(std::span(text))); }
std::vector<std::string> lines_of(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::vector<std::string> lines;
    for (std::string line; std::getline(file, line);) lines.push_back(line);
    return lines;
}

// ---- Documents: kept here, and in the made-up files as a number ------------------------------------------------------
std::vector<ebx::Document>& kept() {
    static std::vector<ebx::Document> documents;
    return documents;
}
Bytes write_kept(const ebx::Document& document) {
    kept().push_back(ebx::detail::clone_document(document));
    Bytes bytes(8);
    put(bytes, 0, 0x5450454BU);
    put(bytes, 4, static_cast<std::uint32_t>(kept().size() - 1));
    return bytes;
}
ebx::Document read_kept(std::span<const std::byte> bytes) {
    if (bytes.size() != 8) throw std::runtime_error("not one of the made-up documents");
    std::uint32_t at{};
    std::memcpy(&at, bytes.data() + 4, sizeof(at));
    return ebx::detail::clone_document(kept().at(at));
}
constexpr mods::DocumentCodec made_up{read_kept, write_kept};

template <class T> ebx::Value value_of(T data) {
    ebx::Value value;
    value.data = std::move(data);
    return value;
}
ebx::Value outside(std::int32_t import) { return value_of(ebx::PointerReference{ebx::PointerKind::external, import}); }
ebx::Value boxed(std::string text) {
    ebx::BoxedReference box;
    box.content = std::make_shared<ebx::BoxedValue>();
    box.content->value = value_of(std::move(text));
    return value_of(std::move(box));
}
using Fields = std::vector<std::pair<std::string, ebx::Value>>;
std::shared_ptr<ebx::Object> object(std::int32_t type, Fields fields) {
    auto result = std::make_shared<ebx::Object>();
    result->descriptor = type;
    for (auto& [name, value] : fields) result->fields.push_back({result->fields.size(), std::move(name), std::move(value)});
    return result;
}
// A document with one object, whose guid is the document's with the first byte changed.
fb::Guid root_of(const fb::Guid& file) {
    auto value = file;
    value.bytes[0] = std::byte{0xCC};
    return value;
}
ebx::Document document(unsigned seed, std::string type, Fields fields, std::vector<ebx::ImportReference> imports = {}) {
    ebx::Document made;
    made.fileGuid = guid(seed);
    made.rootType = type;
    made.types.resize(2);
    made.types[0].name = std::move(type);
    made.types[1].name = "Entry";
    made.imports = std::move(imports);
    ebx::InstanceRecord root;
    root.descriptor = 0;
    root.exported = true;
    root.instanceGuid = root_of(made.fileGuid);
    root.object = object(0, std::move(fields));
    made.instances.push_back(std::move(root));
    return made;
}
template <class T> T field(const ebx::Object& from, std::string_view name) {
    const auto* found = from.find(name);
    const auto* value = found ? std::get_if<T>(&found->value.data) : nullptr;
    if (!value) throw std::runtime_error("no field " + std::string(name));
    return *value;
}
const ebx::Object& root(const ebx::Document& from) { return *from.root()->object; }

// ---- Resources -------------------------------------------------------------------------------------------------------
// A mesh set with one level of detail, no sections and its geometry in `chunk`.
Bytes mesh_set(const fb::Guid& chunk, std::uint32_t geometry) {
    constexpr std::size_t lod = 208;
    Bytes bytes(lod + 144);
    put(bytes, 0, 192U);
    put(bytes, 4, 176U);
    put(bytes, 8, 384U);
    put(bytes, 48, std::uint64_t{lod - 16});
    put(bytes, 180, std::uint16_t{1});
    put(bytes, lod, 1U);
    put(bytes, lod + 84, 33U);
    put(bytes, lod + 92, geometry);
    std::ranges::copy(chunk.bytes, bytes.begin() + lod + 116);
    return bytes;
}
Bytes texture(const fb::Guid& chunk, std::uint8_t format) {
    Bytes bytes(144);
    put(bytes, 12, std::uint32_t{format});
    put(bytes, 22, std::uint16_t{4});
    put(bytes, 24, std::uint16_t{4});
    put(bytes, 30, std::uint8_t{1});
    std::ranges::copy(chunk.bytes, bytes.begin() + 36);
    return bytes;
}
Bytes texture_meta() {
    Bytes meta(16);
    put(meta, 0, 13U);
    return meta;
}
Bytes pixels(unsigned seed, std::size_t size = 32) { return Bytes(size, static_cast<std::byte>(seed)); }

// ---- Files -----------------------------------------------------------------------------------------------------------
struct Asset {
    AssetKind kind{};
    std::string name;            // of a chunk: the resource it belongs to
    Bytes payload;
    std::uint32_t type{};
    std::uint64_t id{};
    Bytes meta;
    fb::Guid guid;
};
Asset ebx_asset(std::string name, const ebx::Document& from) { return {AssetKind::ebx, std::move(name), write_kept(from), 0, 0, {}, {}}; }
Asset resource(std::string name, std::uint32_t type, std::uint64_t id, Bytes payload, Bytes meta = Bytes(16)) {
    return {AssetKind::resource, std::move(name), std::move(payload), type, id, std::move(meta), {}};
}
Asset chunk(const fb::Guid& id, std::string owner, Bytes payload) { return {AssetKind::chunk, std::move(owner), std::move(payload), 0, 0, {}, id}; }

db::Node number(unsigned type, const char* name, std::uint64_t value, std::size_t size) {
    db::Node node;
    node.type = type;
    node.named = true;
    node.name = name;
    for (std::size_t byte = 0; byte < size; ++byte) node.owned.push_back(static_cast<unsigned char>(value >> (8 * byte)));
    return node;
}
db::Node container(unsigned type, const char* name, std::vector<db::Node> children) {
    db::Node node;
    node.type = type;
    node.named = *name != '\0';
    node.name = name;
    node.terminated = true;
    node.children = std::move(children);
    return node;
}
// The record a bundle has for a chunk: whose it is, and a texture's first level that is always there. (Here each chunk has
// a level of its own, so that no record passes for another's.)
struct Record {
    std::uint64_t owner{};
    std::uint32_t first_mip{};
    bool operator==(const Record&) const = default;
};
std::uint32_t mip_of(const fb::Guid& chunk) { return std::to_integer<std::uint32_t>(chunk.bytes[0]); }
// A bundle's list, by the guids of its chunks, which is the order the game has it in wherever it lists the chunks.
Bytes chunk_list(const std::map<fb::Guid, std::string>& owners) {
    std::vector<db::Node> rows;
    for (const auto& [chunk, owner] : owners)
        rows.push_back(container(2, "", {number(9, "h64", mods::detail::owner_hash(owner), 8), container(2, "meta", {number(8, "firstMip", mip_of(chunk), 4)})}));
    const auto written = db::write(container(1, "chunkMeta", std::move(rows)));
    const auto* bytes = reinterpret_cast<const std::byte*>(written.data());
    return {bytes, bytes + written.size()};
}
// Each chunk's record the way the game finds it: at the place of the chunk's guid among the others'.
std::map<fb::Guid, Record> records_in(const fb::BinaryBundle& bundle) {
    const auto& list = bundle.chunkMetadata;
    const std::span<const unsigned char> bytes(reinterpret_cast<const unsigned char*>(list.data()), list.size());
    const auto rows = db::read(bytes, "chunk metadata", nullptr, {.unique_fields = false, .max_entries = bytes.size()});
    std::map<fb::Guid, Record> records;
    for (const auto& chunk : bundle.chunks) records.emplace(chunk.guid, Record{});
    if (rows.children.size() != records.size()) return {};
    std::size_t at{};
    for (auto& [chunk, record] : records) {
        const auto& row = rows.children[at++];
        if (const auto* held = row.field("h64"); held && held->payload().size() == sizeof(record.owner))
            std::memcpy(&record.owner, held->payload().data(), sizeof(record.owner));
        const auto* meta = row.field("meta");
        if (const auto* held = meta ? meta->field("firstMip") : nullptr; held && held->payload().size() == sizeof(record.first_mip))
            std::memcpy(&record.first_mip, held->payload().data(), sizeof(record.first_mip));
    }
    return records;
}
// layout.toc with one install chunk, `package`, whose archives are in Win32/pkg.
// `build`: the game build it says it is from, when it says one.
Bytes layout_toc(const char* build = nullptr) {
    const auto low = static_cast<unsigned char>(package & 0xFF), high = static_cast<unsigned char>(package >> 8);
    db::Node files = number(19, "layeredInstallChunkFiles", 0, 0);
    files.owned = {1, 0, low, high, 0, 0, 0, 0};
    std::vector<db::Node> manifest{container(1, "installChunks", {
        container(2, "", {db::make_named_record("name", "pkg").children.front(), number(8, "persistentIndex", package, 4), container(1, "superbundles", {})})})};
    if (build) manifest.push_back(db::make_named_record("pipelineCodeChangelists", build).children.front());
    const auto tree = db::write(container(2, "", {
        container(1, "superBundles", {db::make_named_record("name", "Win32/items")}),
        container(2, "installManifest", std::move(manifest)),
        std::move(files)}));
    Bytes file(db::envelope_size + tree.size());
    std::memcpy(file.data(), db::magic, sizeof(db::magic));
    std::memcpy(file.data() + db::envelope_size, tree.data(), tree.size());
    return file;
}

using Bundles = std::map<std::string, std::vector<Asset>>;
// One layer's files: the game's, or a variant's, which leaves in the game's archive what it does not change.
struct Layer {
    bool patch{};
    Bytes archive;
    std::map<Bytes, fb::BundleFileInfo> placed;

    fb::BundleFileInfo store(const Bytes& bytes) {
        const fb::BundleFileInfo file{{patch, package, 1}, static_cast<std::uint32_t>(archive.size()), static_cast<std::uint32_t>(bytes.size())};
        archive.insert(archive.end(), bytes.begin(), bytes.end());
        return file;
    }
    fb::BundleFileInfo place(const Bytes& payload, const Layer* game) {
        if (game)
            if (const auto held = game->placed.find(payload); held != game->placed.end()) return held->second;
        if (const auto held = placed.find(payload); held != placed.end()) return held->second;
        const auto file = store(fb::encode_cas(payload, {.compression = fb::CasCompression::raw}));
        placed.emplace(payload, file);
        return file;
    }
};
Layer write_layer(const fs::path& directory, const Bundles& bundles, const std::vector<Asset>& loose, const Layer* game) {
    Layer layer;
    layer.patch = game != nullptr;
    std::vector<fb::TocBundle> listed;
    for (auto [name, assets] : bundles) {
        // ReSkate Studio lists a bundle's chunks by their guids as well, the game does not.
        if (game) std::ranges::stable_sort(assets, {}, &Asset::guid);
        fb::BinaryBundle manifest;
        std::vector<fb::BundleFileInfo> files;
        std::map<fb::Guid, std::string> owners;
        for (const auto kind : {AssetKind::ebx, AssetKind::resource, AssetKind::chunk})
            for (const auto& asset : assets) {
                if (asset.kind != kind) continue;
                fb::BundleAsset entry;
                entry.kind = kind;
                entry.sha1 = mods::detail::sha1_of(asset.payload);
                entry.originalSize = asset.payload.size();
                entry.guid = asset.guid;
                if (kind == AssetKind::chunk) {
                    entry.logicalSize = static_cast<std::uint32_t>(asset.payload.size());
                    owners.emplace(asset.guid, asset.name);
                } else {
                    entry.name = asset.name;
                }
                if (kind == AssetKind::resource) {
                    entry.resourceId = asset.id;
                    entry.resourceType = asset.type;
                    entry.resourceMeta = asset.meta;
                }
                (kind == AssetKind::ebx ? manifest.ebx : kind == AssetKind::resource ? manifest.resources : manifest.chunks).push_back(std::move(entry));
                files.push_back(layer.place(asset.payload, game));
            }
        if (!owners.empty()) manifest.chunkMetadata = chunk_list(owners);
        files.insert(files.begin(), layer.store(fb::write_binary_bundle(manifest)));
        listed.push_back({name, fb::write_bundle_region(files), 1});
    }
    std::vector<fb::TocChunk> chunks;
    for (const auto& one : loose) {
        const auto file = layer.place(one.payload, game);
        chunks.push_back({one.guid, file.location, file.offset, file.size, false});
    }
    write(directory / "layout.toc", layout_toc());
    write(directory / "Win32" / "items.toc", fb::write_patch_toc(listed, chunks));
    write(directory / "Win32" / "pkg" / "cas_01.cas", layer.archive);
    return layer;
}

Asset& asset(Bundles& bundles, const char* bundle, AssetKind kind, std::string_view name) {
    for (auto& one : bundles.at(bundle))
        if (one.kind == kind && one.name == name) return one;
    throw std::runtime_error("no asset " + std::string(name));
}

const auto mesh_file = 0x12U, deck_file = 0x11U, item_file = 0x14U;
Bundles made_up_game() {
    const auto mesh = document(mesh_file, "SkinnedMeshAsset", {{"Name", value_of(std::string("Characters/Skateboard/Deck_Mesh"))},
        {"NameHash", value_of(std::uint64_t{hash_of(deck_mesh)})}, {"MeshSetResource", value_of(ebx::ResourceReference{0x1111})}});
    const auto blueprint = document(deck_file, "ObjectBlueprint", {{"Name", value_of(std::string(deck))}, {"Mesh", outside(0)}, {"Shown", boxed(deck_mesh)}},
                                    {{guid(mesh_file), root_of(guid(mesh_file))}});
    const auto variations = document(0x13, "MeshVariationDatabase", {{"Entries", value_of(ebx::Value::Array{value_of(object(1, {
        {"Mesh", outside(0)}, {"VariationAssetNameHash", value_of(std::uint64_t{0})}, {"SubVariationNameHash", value_of(std::uint64_t{0})}}))})}},
                                     {{guid(mesh_file), root_of(guid(mesh_file))}});
    const auto item = document(item_file, "BoardTapeTexture", {{"Name", value_of(std::string(plain_item))}, {"Key", value_of(std::string(plain_key))},
        {"HashedAssetKey", value_of(std::uint64_t{hash_of(plain_key)})}, {"TextureName", value_of(std::string("gripcutout_plain"))}});
    const auto list = document(0x15, "ItemCollection", {{"Items", value_of(ebx::Value::Array{outside(0)})}},
                               {{guid(item_file), root_of(guid(item_file))}});
    const auto plain_texture = document(0x16, "TextureAsset", {{"Name", value_of(std::string(cutout))}, {"Resource", value_of(ebx::ResourceReference{0x2221})}});
    // What a player wears is in the same table of presets.
    const auto worn_mesh = document(0x17, "SkinnedMeshAsset", {{"Name", value_of(std::string(jacket_mesh))},
        {"NameHash", value_of(std::uint64_t{hash_of(jacket_mesh)})}, {"MeshSetResource", value_of(ebx::ResourceReference{0x6661})}});
    const auto worn = document(0x18, "ObjectBlueprint", {{"Name", value_of(std::string(jacket))}, {"Mesh", outside(0)}}, {{guid(0x17), root_of(guid(0x17))}});
    const auto table = ref_table_test::make_table({{deck, 1}, {cutout, 2}, {jacket, 3}});
    return {{board_bundle, {ebx_asset(deck, blueprint), ebx_asset(deck_mesh, mesh), ebx_asset(cutout, plain_texture), ebx_asset(variation_database, variations),
                            resource(deck_mesh, mesh_set_type, 0x1111, mesh_set(guid(0x51), 32)),
                            resource(deck_mask, fb::texture_resource_type, 0x3331, texture(guid(0x52), 1), texture_meta()),
                            resource(cutout, fb::texture_resource_type, 0x2221, texture(guid(0x53), 2), texture_meta()),
                            resource("characters/skateboard/depot", depot_type, 0x4441, pixels(9)),
                            ebx_asset(jacket, worn), ebx_asset(jacket_mesh, worn_mesh), resource(jacket_mesh, mesh_set_type, 0x6661, mesh_set(guid(0x57), 32)),
                            resource(jacket_color, fb::texture_resource_type, 0x6671, texture(guid(0x58), 1), texture_meta()),
                            chunk(guid(0x58), jacket_color, pixels(8)), chunk(guid(0x51), deck_mesh, pixels(1)),
                            chunk(guid(0x57), jacket_mesh, pixels(7)), chunk(guid(0x52), deck_mask, pixels(2))}},
            {shared_bundle, {ebx_asset(item_list, list), ebx_asset(plain_item, item), resource(preset_table, 0xb2c465f6, 0x5551, table.bytes, table.meta)}}};
}
// The variant: another mesh for the deck, the geometry in its bundle and in its own list of chunks, and another mask.
Bundles wide(const Bundles& game, unsigned seed) {
    Bundles own{{board_bundle, game.at(board_bundle)}};
    asset(own, board_bundle, AssetKind::resource, deck_mesh).payload = mesh_set(guid(seed), 48);
    asset(own, board_bundle, AssetKind::resource, deck_mask).payload = texture(guid(seed + 1), 1);
    own.at(board_bundle).push_back(chunk(guid(seed), deck_mesh, pixels(seed, 48)));
    own.at(board_bundle).push_back(chunk(guid(seed + 1), deck_mask, pixels(seed + 1)));
    return own;
}

// ---- What is made of it ----------------------------------------------------------------------------------------------
class Folder {
public:
    Folder() {
        wchar_t temp[MAX_PATH]{};
        GetTempPathW(MAX_PATH, temp);
        path = fs::path(temp) / ("reskate-board-shapes-" + std::to_string(GetCurrentProcessId()));
        fs::remove_all(path);
    }
    ~Folder() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    fs::path path;
};

std::string refusal(const fs::path& game, const fs::path& source, const fs::path& target) {
    try {
        (void)mods::make_board_shape(game, source, target, made_up);
    } catch (const std::exception& failure) {
        return failure.what();
    }
    return {};
}
// A bundle of a shape that was made.
mods::detail::Listing made_bundle(const fs::path& game, const fs::path& made, std::string_view name) {
    const mods::detail::CasStore store(game / "Data", made / "nothing", vfs::read_layout(made / "layout.toc").root);
    const auto toc = fb::read_toc(mods::detail::read_file(made / "Win32" / "items.toc"));
    const auto held = std::ranges::find(toc.bundles, name, &fb::TocBundle::name);
    if (held == toc.bundles.end()) throw std::runtime_error("no bundle " + std::string(name) + " was made");
    return mods::detail::list_bundle(store, made, game / "Data", *held, game).value();
}

void made(const fs::path& folder) {
    const auto game = folder / "game", source = folder / "wide", target = folder / "made";
    const auto shipped = made_up_game();
    const std::vector<Asset> loose{chunk(guid(0x53), cutout, pixels(3))};
    const auto layer = write_layer(game / "Data", shipped, loose, nullptr);
    write_layer(source, wide(shipped, 0x61), {chunk(guid(0x61), deck_mesh, pixels(0x61, 48))}, &layer);

    const auto shape = mods::make_board_shape(game, source, target, made_up);
    expect(shape.id.size() == 16 && shape.id.find_first_not_of("0123456789abcdef") == std::string::npos, "a shape's id is 16 digits: " + shape.id);
    expect(std::ranges::any_of(shape.notes, [](const auto& note) { return note.find("deck_msk") != std::string::npos; }), "the mask that is not copied is not told");
    for (const auto& note : shape.notes) expect(note.find("level of detail") == std::string::npos, "a copied mesh is not whole: " + note);

    const auto layout = vfs::read_layout(target / "layout.toc");
    const auto base = game / "Data";
    const mods::detail::CasStore store(base, folder / "nothing", layout.root);
    const auto toc = fb::read_toc(mods::detail::read_file(target / "Win32" / "items.toc"));
    std::map<std::string, mods::detail::Listing> bundles;
    for (const auto& bundle : toc.bundles) {
        auto listing = mods::detail::list_bundle(store, target, base, bundle, game);
        expect(listing.has_value(), bundle.name + " cannot be read");
        if (listing) bundles.emplace(bundle.name, std::move(*listing));
    }
    if (bundles.size() != 2 || !bundles.contains(board_bundle) || !bundles.contains(shared_bundle)) {
        expect(false, "the bundles made are not the board's and the shared one");
        return;
    }
    const auto& board = bundles.at(board_bundle);
    const auto& shared = bundles.at(shared_bundle);
    const auto bytes = [&](const mods::detail::Listing& in, std::size_t place) { return mods::detail::read_asset(store, target, base, in, place, game); };
    const auto ebx_named = [&](const mods::detail::Listing& in, const std::string& name) {
        const auto held = std::ranges::find(in.manifest.ebx, name, &fb::BundleAsset::name);
        if (held == in.manifest.ebx.end()) throw std::runtime_error("no document " + name);
        return read_kept(bytes(in, static_cast<std::size_t>(held - in.manifest.ebx.begin())));
    };

    // The game's own are all there, where they were, and only the lists have changed.
    const auto& theirs = shipped.at(board_bundle);
    for (const auto& one : theirs) {
        const auto& list = one.kind == AssetKind::ebx ? board.manifest.ebx : one.kind == AssetKind::resource ? board.manifest.resources : board.manifest.chunks;
        const auto held = std::ranges::find_if(list, [&](const auto& entry) { return one.kind == AssetKind::chunk ? entry.guid == one.guid : entry.name == one.name; });
        expect(held != list.end(), one.name + " of the game's is gone");
        if (held == list.end() || one.name == variation_database) continue;
        expect(held->sha1 == mods::detail::sha1_of(one.payload), one.name + " of the game's is changed");
    }

    // The mesh and what leads to it have names and numbers of their own.
    const auto folder_name = std::string(mods::board_shape_folder);
    const auto deck_copy = folder_name + mods::board_shape_asset(shape.id, "deck"), mesh_copy = folder_name + mods::board_shape_asset(shape.id, "deck_mesh");
    const auto cutout_copy = folder_name + mods::board_shape_cutout(shape.id);
    const auto blueprint = ebx_named(board, deck_copy), mesh = ebx_named(board, mesh_copy), pattern = ebx_named(board, cutout_copy);
    expect(field<std::string>(root(blueprint), "Name") == deck_copy && field<std::string>(root(mesh), "Name") == mesh_copy, "a copy has the original's name");
    expect(blueprint.fileGuid != guid(deck_file) && mesh.fileGuid != guid(mesh_file), "a copy has the original's guid");
    expect(blueprint.imports.size() == 1 && blueprint.imports[0].fileGuid == mesh.fileGuid && blueprint.imports[0].classGuid == mesh.root()->instanceGuid,
           "the deck's copy does not name the mesh's");
    expect(field<std::uint64_t>(root(mesh), "NameHash") == hash_of(mesh_copy), "the mesh's copy has not the hash of its own name");
    const auto box = field<ebx::BoxedReference>(root(blueprint), "Shown");
    expect(box.content && box.rewritten && std::get<std::string>(box.content->value.data) == mesh_copy, "a name in a box is still the original's");

    const auto model = std::ranges::find(board.manifest.resources, mesh_copy, &fb::BundleAsset::name);
    expect(model != board.manifest.resources.end(), "the mesh set was not copied");
    if (model == board.manifest.resources.end()) return;
    expect(model->resourceType == mesh_set_type && model->resourceId != 0x1111 && field<ebx::ResourceReference>(root(mesh), "MeshSetResource").id == model->resourceId,
           "the mesh's copy does not name its own mesh set");
    const auto set = bytes(board, board.manifest.ebx.size() + static_cast<std::size_t>(model - board.manifest.resources.begin()));
    const auto geometry = fb::any_mesh_lod_geometry(set, 0, nullptr);
    expect(geometry.vertex_bytes == 48 && geometry.chunk != guid(0x61) && geometry.chunk != guid(0x51), "the mesh set's copy is not the variant's, or names its chunk");
    const auto listed = std::ranges::find(board.manifest.chunks, geometry.chunk, &fb::BundleAsset::guid);
    expect(listed != board.manifest.chunks.end() && std::ranges::any_of(toc.chunks, [&](const auto& one) { return one.guid == geometry.chunk; }),
           "the geometry is not in both lists the variant has it in");
    // Every chunk has its own record where the game looks for it, and is listed at the same place, where the merge does.
    const auto records = records_in(board.manifest);
    const auto recorded = [&](const fb::Guid& chunk, const std::string& owner, const fb::Guid& original) {
        const auto held = records.find(chunk);
        return held != records.end() && held->second == Record{mods::detail::owner_hash(owner), mip_of(original)};
    };
    expect(records.size() == board.manifest.chunks.size(), "a chunk has no record");
    expect(std::ranges::is_sorted(board.manifest.chunks, {}, &fb::BundleAsset::guid), "the chunks are not listed in the order of their records");
    for (const auto& one : theirs)
        if (one.kind == AssetKind::chunk) expect(recorded(one.guid, one.name, one.guid), "the game's chunk of " + one.name + " has another's record");
    expect(recorded(geometry.chunk, mesh_copy, guid(0x61)), "the geometry's record does not name the copy");
    expect(std::ranges::none_of(board.manifest.resources, [](const auto& one) { return one.name.ends_with("_deck_msk") && one.name != deck_mask; }),
           "a mask that nothing can name was copied");

    // The copy of the mesh is listed beside the original, or it would not be drawn.
    const auto variations = ebx_named(board, variation_database);
    expect(field<ebx::Value::Array>(root(variations), "Entries").size() == 2 &&
               std::ranges::any_of(variations.imports, [&](const auto& one) { return one.fileGuid == mesh.fileGuid; }) &&
               std::ranges::any_of(variations.imports, [&](const auto& one) { return one.fileGuid == guid(mesh_file); }),
           "the variation database does not list both meshes");

    // The item that has it: like the plain grip, under a key and with a texture of its own.
    const auto item_name = std::string("items/boardtapetextures/") + mods::board_shape_item(shape.id);
    const auto item = ebx_named(shared, item_name);
    expect(field<std::string>(root(item), "Key") == mods::board_shape_item(shape.id) &&
               field<std::uint64_t>(root(item), "HashedAssetKey") == hash_of(mods::board_shape_item(shape.id)), "the item's key is not its own");
    expect(field<std::string>(root(item), "TextureName") == mods::board_shape_cutout(shape.id), "the item does not wear its own texture");
    const auto list = ebx_named(shared, item_list);
    expect(field<ebx::Value::Array>(root(list), "Items").size() == 2 && list.imports.size() == 2 && list.imports[1].fileGuid == item.fileGuid &&
               list.imports[1].classGuid == item.root()->instanceGuid, "the item is in no list");
    const auto grip = std::ranges::find(board.manifest.resources, cutout_copy, &fb::BundleAsset::name);
    expect(grip != board.manifest.resources.end() && field<ebx::ResourceReference>(root(pattern), "Resource").id == grip->resourceId, "the item's texture was not copied");
    if (grip != board.manifest.resources.end()) {
        const auto header = bytes(board, board.manifest.ebx.size() + static_cast<std::size_t>(grip - board.manifest.resources.begin()));
        const auto plain = fb::read_texture_header(header, grip->resourceMeta).chunk;
        const auto held = std::ranges::find(toc.chunks, plain, &fb::TocChunk::guid);
        expect(plain != guid(0x53) && held != toc.chunks.end() && !held->location.patch, "the item's texture does not read the plain grip's pixels");
    }

    // The game finds them by name.
    const auto table = std::ranges::find(shared.manifest.resources, std::string(preset_table), &fb::BundleAsset::name);
    const auto table_bytes = bytes(shared, shared.manifest.ebx.size() + static_cast<std::size_t>(table - shared.manifest.resources.begin()));
    const auto presets = fb::bundle_ref::presets({table_bytes, table->resourceMeta});
    const auto named = [&](const std::string& path) {
        return std::ranges::any_of(presets, [&](const auto& preset) { return preset.path == path && preset.bundle == board_bundle; });
    };
    expect(presets.size() == 5 && named(deck) && named(cutout) && named(deck_copy) && named(cutout_copy), "the table does not name the copies");

    // The same models are the same shape wherever they are, and others are another.
    write_layer(folder / "again", wide(shipped, 0x61), {chunk(guid(0x61), deck_mesh, pixels(0x61, 48))}, &layer);
    write_layer(folder / "other", wide(shipped, 0x71), {}, &layer);
    expect(mods::make_board_shape(game, folder / "again", folder / "made-again", made_up).id == shape.id, "the same models have another id");
    expect(mods::make_board_shape(game, folder / "other", folder / "made-other", made_up).id != shape.id, "other models have the same id");
    auto set_up = wide(shipped, 0x61);
    asset(set_up, board_bundle, AssetKind::ebx, deck).payload = write_kept(
        document(deck_file, "ObjectBlueprint", {{"Name", value_of(std::string(deck))}, {"Mesh", outside(0)}, {"Grip", value_of(2.0)}}, {{guid(mesh_file), root_of(guid(mesh_file))}}));
    write_layer(folder / "set-up", set_up, {chunk(guid(0x61), deck_mesh, pixels(0x61, 48))}, &layer);
    expect(mods::make_board_shape(game, folder / "set-up", folder / "made-set-up", made_up).id != shape.id, "the same models set up in another way have the same id");
    write_layer(folder / "loose", wide(shipped, 0x61), {chunk(guid(0x61), deck_mesh, pixels(0x62, 48))}, &layer);
    expect(mods::make_board_shape(game, folder / "loose", folder / "made-loose", made_up).id != shape.id, "another geometry of the same size has the same id");

    // What a variant adds of its own goes along under its own name, and what names the deck names the copy. Which it is is
    // told, with what each is.
    expect(shape.added.empty(), "a variant that adds nothing has something of its own");
    const auto graphic = [&](unsigned seed) {
        auto own = wide(shipped, 0x61);
        const auto look = document(0x21, "DeckLook", {{"Name", value_of(std::string("mods/pack/look"))}, {"Deck", outside(0)}}, {{guid(deck_file), root_of(guid(deck_file))}});
        own.at(board_bundle).push_back(ebx_asset("mods/pack/look", look));
        own.at(board_bundle).push_back(resource("mods/pack/graphic_c", fb::texture_resource_type, 0x7771, texture(guid(0x91), 1), texture_meta()));
        own.at(board_bundle).push_back(chunk(guid(0x91), "mods/pack/graphic_c", pixels(seed)));
        return own;
    };
    write_layer(folder / "graphic", graphic(0x91), {chunk(guid(0x92), "mods/pack/graphic_c", pixels(0x92))}, &layer);
    const auto with_graphic = mods::make_board_shape(game, folder / "graphic", folder / "made-graphic", made_up);
    std::set<std::string> names;
    for (const auto& [name, hash] : with_graphic.added) names.insert(name);
    expect(names == std::set<std::string>{"document mods/pack/look", "resource mods/pack/graphic_c", "chunk " + guid(0x91).string(), "listed chunk " + guid(0x92).string()},
           "what a variant adds is not told");
    const auto with = made_bundle(game, folder / "made-graphic", board_bundle);
    expect(std::ranges::any_of(with.manifest.resources, [](const auto& one) { return one.name == "mods/pack/graphic_c" && one.resourceId == 0x7771; }) &&
               std::ranges::any_of(with.manifest.chunks, [](const auto& one) { return one.guid == guid(0x91); }), "a graphic of the variant's own is gone");
    const auto look = std::ranges::find(with.manifest.ebx, "mods/pack/look", &fb::BundleAsset::name);
    expect(look != with.manifest.ebx.end(), "a document of the variant's own is gone");
    if (look != with.manifest.ebx.end()) {
        const auto place = static_cast<std::size_t>(look - with.manifest.ebx.begin());
        const auto held = read_kept(mods::detail::read_asset(store, folder / "made-graphic", base, with, place, game));
        const auto copy = std::ranges::find(with.manifest.ebx, folder_name + mods::board_shape_asset(with_graphic.id, "deck"), &fb::BundleAsset::name);
        expect(copy != with.manifest.ebx.end() && held.fileGuid == guid(0x21) && held.imports.at(0).fileGuid ==
                   read_kept(mods::detail::read_asset(store, folder / "made-graphic", base, with, static_cast<std::size_t>(copy - with.manifest.ebx.begin()), game)).fileGuid,
               "what the variant adds for its deck names the game's deck");
    }
    write_layer(folder / "graphic-other", graphic(0x93), {chunk(guid(0x92), "mods/pack/graphic_c", pixels(0x92))}, &layer);
    const auto other_graphic = mods::make_board_shape(game, folder / "graphic-other", folder / "made-graphic-other", made_up);
    const auto same = [&](const std::string& name) { return other_graphic.added.at(name) == with_graphic.added.at(name); };
    expect(other_graphic.id != with_graphic.id && !same("chunk " + guid(0x91).string()), "another graphic is told as the same");
    expect(same("resource mods/pack/graphic_c") && same("listed chunk " + guid(0x92).string()), "the same additions are told as others");

    // A mesh that is changed but still reads the game's own geometry has that chunk's record, though the variant lists a
    // chunk of its own before it.
    auto same_geometry = Bundles{{board_bundle, shipped.at(board_bundle)}};
    asset(same_geometry, board_bundle, AssetKind::resource, deck_mesh).payload = mesh_set(guid(0x51), 16);
    asset(same_geometry, board_bundle, AssetKind::resource, deck_mask).payload = texture(guid(0x41), 1);
    same_geometry.at(board_bundle).push_back(chunk(guid(0x41), deck_mask, pixels(0x41)));
    write_layer(folder / "same", same_geometry, {}, &layer);
    const auto same_mesh = folder_name + mods::board_shape_asset(mods::make_board_shape(game, folder / "same", folder / "made-same", made_up).id, "deck_mesh");
    const auto same_records = records_in(made_bundle(game, folder / "made-same", board_bundle).manifest);
    expect(std::ranges::count_if(same_records, [&](const auto& one) {
               return one.second == Record{mods::detail::owner_hash(same_mesh), mip_of(guid(0x51))};
           }) == 1, "the game's geometry has another chunk's record in the copy");

    // What is more than a board's models is refused, and what is nothing is the game's board.
    auto depot = wide(shipped, 0x61);
    asset(depot, board_bundle, AssetKind::resource, "characters/skateboard/depot").payload = pixels(10);
    write_layer(folder / "depot", depot, {}, &layer);
    expect(refusal(game, folder / "depot", folder / "made-depot").find("characters/skateboard/depot") != std::string::npos, "a changed depot is not refused");
    auto theirs_changed = wide(shipped, 0x61);
    asset(theirs_changed, board_bundle, AssetKind::chunk, deck_mesh).payload = pixels(11);   // the game's own geometry, which nothing of the variant's reads
    write_layer(folder / "chunk", theirs_changed, {}, &layer);
    expect(refusal(game, folder / "chunk", folder / "made-chunk").find("changes the game's chunk") != std::string::npos, "a changed chunk of the game's is not refused");
    auto mask_only = Bundles{{board_bundle, shipped.at(board_bundle)}};
    asset(mask_only, board_bundle, AssetKind::resource, deck_mask).payload = texture(guid(0x52), 3);
    write_layer(folder / "mask", mask_only, {}, &layer);
    expect(!refusal(game, folder / "mask", folder / "made-mask").empty(), "a variant of which nothing can be copied is a shape");
    auto jackets = Bundles{{board_bundle, shipped.at(board_bundle)}};
    asset(jackets, board_bundle, AssetKind::resource, jacket_mesh).payload = mesh_set(guid(0x81), 48);
    jackets.at(board_bundle).push_back(chunk(guid(0x81), jacket_mesh, pixels(0x81, 48)));
    write_layer(folder / "jacket", jackets, {}, &layer);
    expect(refusal(game, folder / "jacket", folder / "made-jacket").find("no part of a board") != std::string::npos, "a jacket is taken for a board");
    auto outfit = wide(shipped, 0x61);
    asset(outfit, board_bundle, AssetKind::resource, jacket_color).payload = texture(guid(0x58), 3);
    write_layer(folder / "outfit", outfit, {}, &layer);
    expect(refusal(game, folder / "outfit", folder / "made-outfit").find("no part of a board") != std::string::npos, "a jacket's texture that comes with a deck is lost");
    write(folder / "plain" / "layout.toc", layout_toc());
    expect(mods::make_board_shape(game, folder / "plain", folder / "made-plain", made_up).id.empty(), "a variant with no data is a shape");
}

// ---- What is kept of it ----------------------------------------------------------------------------------------------
// A file as another program has it open.
class Held {
public:
    Held(const fs::path& path, DWORD shared) : file_(CreateFileW(path.wstring().c_str(), GENERIC_READ, shared, nullptr, OPEN_EXISTING, 0, nullptr)) {
        expect(file_ != INVALID_HANDLE_VALUE, "a file of the test's cannot be opened");
    }
    ~Held() { CloseHandle(file_); }
    Held(const Held&) = delete;
    Held& operator=(const Held&) = delete;

private:
    HANDLE file_;
};
void remembered(const fs::path& root) {
    const auto shipped = made_up_game();
    const auto layer = write_layer(root / "Data", shipped, {chunk(guid(0x53), cutout, pixels(3))}, nullptr);
    mods::Mod owner;
    owner.name = "Pack";
    std::vector<mods::Mod> variants;
    const auto decks = root / "Mods" / "Pack" / "decks";
    int puts{};
    const auto put = [&](const std::string& name, const Bundles& bundles) {
        write_layer(decks / name, bundles, {}, &layer);
        // (A mod that changes has other sizes or other write times. Here the sizes are the same, and it is all in one moment.)
        fs::last_write_time(decks / name / "layout.toc", fs::file_time_type::clock::now() + std::chrono::minutes(++puts));
        if (std::ranges::any_of(variants, [&](const auto& mod) { return mod.name == "Pack#" + name; })) return;
        mods::Mod mod;
        mod.name = "Pack#" + name;
        mod.directory = decks / name;
        variants.push_back(std::move(mod));
    };
    std::vector<std::string> notes;
    const auto shapes = [&] {
        notes.clear();
        return mods::make_board_shapes(root, owner, variants, notes, made_up);
    };
    const auto noted = [&](std::string_view text) { return std::ranges::any_of(notes, [&](const auto& note) { return note.find(text) != std::string::npos; }); };
    const auto made_now = [&] { return std::ranges::count_if(notes, [](const auto& note) { return note.starts_with("Board shapes: made "); }); };

    put("wide", wide(shipped, 0x61));
    put("long", wide(shipped, 0x71));
    expect(mods::kept_board_shapes(root, owner, variants).empty(), "there are shapes before any was made");
    const auto first = shapes();
    expect(first.size() == 2 && first[0].variant == "wide" && !first[0].id.empty() && first[0].id != first[1].id && made_now() == 2, "two decks are not two shapes");
    if (first.size() != 2) return;
    expect(shapes() == first && made_now() == 0, "what was made is made again");
    expect(mods::kept_board_shapes(root, owner, variants) == std::vector<fs::path>{first[0].directory, first[1].directory}, "the shapes that are kept are not found");

    // One of which a file is gone or cut short is made again.
    fs::remove(first[0].directory / "Win32" / "items.toc");
    expect(mods::kept_board_shapes(root, owner, variants).empty(), "a shape without its files is taken for a whole one");
    expect(shapes() == first && made_now() == 1 && fs::exists(first[0].directory / "Win32" / "items.toc"), "a shape without its files is not made again");
    fs::resize_file(first[1].directory / "Win32" / "pkg" / "cas_01.cas", 10);
    expect(shapes() == first && made_now() == 1 && fs::file_size(first[1].directory / "Win32" / "pkg" / "cas_01.cas") > 10, "a shape that is cut short is not made again");

    // The deck is another one now, and the game has what was made before open: the new one is there at once, and what was
    // made before goes when it can.
    {
        const Held open(first[0].directory / "Win32" / "pkg" / "cas_01.cas", FILE_SHARE_READ);
        put("wide", wide(shipped, 0x65));
        const auto now = shapes();
        expect(now.size() == 2 && now[0].id != first[0].id && now[0].directory != first[0].directory && now[1] == first[1] && made_now() == 1,
               "a deck that has changed is not made again while the one before is in use");
        mods::tidy_board_shapes(root, variants);
        expect(shapes() == now && made_now() == 0, "tidying took a shape that is wanted");
    }
    mods::tidy_board_shapes(root, variants);
    expect(!fs::exists(first[0].directory) && fs::exists(first[1].directory), "what was made of a deck before it changed stays");

    // What can be over the next time is not held against a deck.
    put("long", wide(shipped, 0x75));
    {
        const Held open(decks / "long" / "Win32" / "items.toc", 0);
        expect(shapes().empty() && noted("could not be made this time"), "a deck that cannot be read is a shape");
    }
    expect(shapes().size() == 2, "a deck that could not be read once is no shape from then on");

    // One that is more than a deck is: that is kept, and the others wait for it.
    auto depot = wide(shipped, 0x61);
    asset(depot, board_bundle, AssetKind::resource, "characters/skateboard/depot").payload = pixels(10);
    put("depot", depot);
    expect(shapes().empty() && noted("because of depot: it changes characters/skateboard/depot"), "a deck that changes more is a shape, or why it is not is not told");
    expect(shapes().empty() && noted("because of depot: it changes characters/skateboard/depot") && made_now() == 0, "what was found of a deck is not kept");
    variants.pop_back();

    // Two that add something of their own under one name can be together when it is the same.
    const auto graphic = [&](unsigned seed, unsigned pattern) {
        auto own = wide(shipped, seed);
        own.at(board_bundle).push_back(resource("mods/pack/graphic_c", fb::texture_resource_type, 0x7771, texture(guid(0x91), 1), texture_meta()));
        own.at(board_bundle).push_back(chunk(guid(0x91), "mods/pack/graphic_c", pixels(pattern)));
        return own;
    };
    put("wide", graphic(0x61, 1));
    put("long", graphic(0x71, 1));
    expect(shapes().size() == 2, "two decks with the same graphic of the mod's cannot be together");
    put("long", graphic(0x71, 2));
    expect(shapes().empty() && noted("because wide and long each have another chunk " + guid(0x91).string()), "two graphics under one name are both in the game");
    expect(mods::kept_board_shapes(root, owner, variants).empty(), "shapes that cannot be together are taken for ones in the game");
}

// ---- The player's own ------------------------------------------------------------------------------------------------
void chosen() {
    const std::string first = "00000000000000a1", second = "00000000000000a2";
    mods::Catalog in_game;
    in_game.board_shapes = {{"Pack", "standard", "", {}}, {"Pack", "wide", first, "a"}, {"Pack", "long", second, "b"}};
    in_game.variants_in_play["Pack"] = "wide";
    in_game.mods.resize(2);
    in_game.mods[0].name = mods::board_shape_mod(first);
    in_game.mods[1].name = mods::board_shape_mod(second);
    mods::variants_applied({});   // (or the first question about a variant would read this folder's own mods)
    expect(!mods::board_shapes_in_game() && !mods::board_shape_in_play("Pack") && mods::board_shape_to_wear().empty(), "there is a shape before any mod");
    mods::board_shapes_are(in_game);
    expect(mods::board_shapes_in_game() && mods::board_shape_in_play("pack") == "wide" && mods::board_shape_to_wear() == mods::board_shape_item(first),
           "the board has not the shape chosen before");
    // Which boards a list of a plugin's is for (Extension/Skater/board_pose.h), and which shape a board has.
    using Which = mods::BoardsWith::Which;
    expect(mods::boards_with("Pack").which == Which::shape && mods::boards_with("Pack").shape == 0xa1 && mods::boards_with("pack", "long").shape == 0xa2,
           "a variant's boards are not those with its shape");
    expect(mods::boards_with("Pack", "standard") == mods::BoardsWith{Which::shape, 0} && mods::boards_with("Pack", "gone").which == Which::none,
           "the game's own boards, or a variant that is not there, are taken for others");
    expect(mods::boards_with("Other").which == Which::every && mods::boards_with("Other", "wide").which == Which::none, "a mod without shapes is not about every board");
    mods::board_wears(0x1000, mods::board_shape_item(second));
    mods::board_wears(0x2000, "Own_DeckGripCutout_Gen_Popsicle_00001");
    expect(mods::worn_board_shape(0x1000) == 0xa2 && mods::worn_board_shape(0x2000) == 0 && mods::worn_board_shape(0x3000) == 0, "a board has not the shape it wears");
    mods::board_wears(0x1000, plain_key);
    expect(mods::worn_board_shape(0x1000) == 0, "a board keeps a shape it has taken off");
    const auto before = mods::board_shapes_revision();
    expect(mods::choose_board_shape("Pack", "long") && mods::board_shape_in_play("Pack") == "long" &&
               mods::board_shape_to_wear() == mods::board_shape_item(second) && mods::board_shapes_revision() != before, "another shape is not on the board at once");
    // Other mods applied while playing: the saved choice may be for the next launch, and the board stays as it is.
    mods::board_shapes_are(in_game);
    expect(mods::board_shape_in_play("Pack") == "long", "the board changed because other mods were applied");
    expect(mods::choose_board_shape("Pack", "standard") && mods::board_shape_to_wear().empty(), "the game's own board cannot be chosen");
    expect(!mods::choose_board_shape("Pack", "gone") && !mods::choose_board_shape("Other", "wide"), "a shape that is not there was chosen");
    in_game.mods.pop_back();
    mods::board_shapes_are(in_game);
    expect(!mods::choose_board_shape("Pack", "long") && mods::choose_board_shape("Pack", "wide"), "a shape the merge left out can be chosen");
    // A new variant can be on disk before its shape is in the game. Only an immediate request
    // that made it through this merge should replace the existing deck.
    in_game.variants_in_play["Pack"] = "long";
    in_game.requested_variant = {"Pack", "long"};
    mods::variants_applied(in_game);
    expect(mods::variant_in_play("Pack") == "wide", "a requested deck left out of the merge displaced the old deck");
    in_game.mods.emplace_back().name = mods::board_shape_mod(second);
    in_game.requested_variant = {};
    mods::variants_applied(in_game);
    expect(mods::variant_in_play("Pack") == "wide", "a choice saved for next launch took effect during an unrelated apply");
    in_game.requested_variant = {"SomeoneElse", "long"};
    mods::variants_applied(in_game);
    expect(mods::variant_in_play("Pack") == "wide", "another mod's choice changed the deck");
    in_game.requested_variant = {"pack", "long"};
    mods::variants_applied(in_game);
    expect(mods::variant_in_play("Pack") == "long" && mods::board_shape_to_wear() == mods::board_shape_item(second),
           "a newly installed deck needed a second choice after a successful apply");
    in_game.requested_variant = {};
    in_game.variants_in_play["Pack"] = "wide";
    mods::board_shapes_are({});
    expect(!mods::board_shapes_in_game() && !mods::board_shape_in_play("Pack"), "a shape outlives its mod");

    // Two mods with decks: the board has the one chosen last, of whichever mod, and each mod keeps its own choice.
    const std::string third = "00000000000000a3";
    in_game.mods.resize(3);
    in_game.mods[1].name = mods::board_shape_mod(second);
    in_game.mods[2].name = mods::board_shape_mod(third);
    in_game.board_shapes.push_back({"Other", "tall", third, "c"});
    in_game.variants_in_play["Other"] = "tall";
    in_game.variant_last_chosen = "other";
    mods::board_shapes_are(in_game);
    expect(mods::board_shape_to_wear() == mods::board_shape_item(third), "after a launch the board has not the deck of the mod chosen from last");
    expect(mods::choose_board_shape("Pack", "wide") && mods::board_shape_to_wear() == mods::board_shape_item(first), "the deck of the other mod is not on the board");
    expect(mods::choose_board_shape("Other", "tall") && mods::board_shape_to_wear() == mods::board_shape_item(third) &&
               mods::board_shape_in_play("Pack") == "wide" && mods::board_shape_in_play("Other") == "tall", "a mod with one deck cannot have its turn again");
    in_game.variant_last_chosen = "pack";
    mods::board_shapes_are(in_game);
    expect(mods::board_shape_to_wear() == mods::board_shape_item(third), "the board changed to another mod's deck because mods were applied");
    // The one chosen before may not have made it into the merge: another of its mod's is there.
    in_game.variants_in_play["Pack"] = "long";
    std::erase_if(in_game.mods, [&](const auto& mod) { return mod.name == mods::board_shape_mod(second); });
    mods::board_shapes_are({});
    mods::board_shapes_are(in_game);
    expect(mods::board_shape_in_play("Pack") == "standard" && !mods::choose_board_shape("Pack", "long"), "a deck the merge left out is in play");
    mods::board_shapes_are({});
}

// ---- The list of mods ------------------------------------------------------------------------------------------------
bool listed(const std::vector<mods::Mod>& in, std::string_view name) {
    return std::ranges::any_of(in, [&](const auto& mod) { return mod.name == name; });
}
void catalogue(const fs::path& root) {
    SetEnvironmentVariableW(L"RESKATE_DATA_ROOT", nullptr);
    SetEnvironmentVariableW(L"LOCALAPPDATA", (root / "appdata").wstring().c_str());
    const auto folder = root / "Mods", kept_in = folder / fs::path(mods::board_shapes_folder);
    const auto stamp = "ReSkate Studio native Patch v1\nskate_sha256=" + std::string(supported_build::game_sha256) + "\n";
    const auto pack = [&](const std::string& more = {}) {
        write(folder / "Pack" / "reskate-plugin.json",
              R"({"api":1,"entry":"plugin/main.lua","variants":{"folder":"decks","order":["wide"],"displaces":["deck_bundle"]})" + more + "}");
    };
    write(root / "Data" / "layout.toc", layout_toc("1"));
    write(folder / "Pack" / ".reskate-studio-patch", stamp);
    write(folder / "Pack" / "manifest.json", std::string(R"({"name":"Pack","author":"Someone","version_number":"1.2.3"})"));
    pack();
    for (const auto* deck_name : {"standard", "wide"}) {
        write(folder / "Pack" / "decks" / deck_name / "layout.toc", layout_toc("1"));
        write(folder / "Pack" / "decks" / deck_name / "Win32" / "other.toc", std::string(deck_name));   // (more than a deck has)
    }
    write(folder / "OtherDeck" / "layout.toc", std::string("superbundles deck_bundle"));
    write(folder / "OtherDeck" / ".reskate-studio-patch", stamp);

    // Variants nothing can be made of are merged in place, one of them, and what was found is kept.
    auto catalog = mods::load_catalog(root, {}, false);
    expect(catalog.board_shapes.empty() && !catalog.mods.empty() && catalog.mods.front().name == "Pack#wide" && !listed(catalog.mods, "OtherDeck"),
           "variants that are no shapes are not merged in place");
    expect(std::ranges::any_of(catalog.notes, [](const auto& note) { return note.starts_with("Board shapes: ") && note.find("Win32/other.toc") != std::string::npos; }),
           "why there is no shape is not told");

    // As if both had been made: each load tries the next one.
    unsigned made_ids{};
    const auto as_if_made = [&](const fs::path& record, const std::string& from, unsigned id) {
        write(record.parent_path() / "layout.toc", layout_toc());
        write(record, from + "\nshape\n00000000000000b" + std::to_string(id) + "\nfile " + std::to_string(layout_toc().size()) + " layout.toc\n");
    };
    for (int round = 0; round < 3 && catalog.board_shapes.empty(); ++round) {
        for (const auto& entry : fs::directory_iterator(kept_in)) {
            const auto record = entry.path() / "shape.txt";
            const auto lines = lines_of(record);
            expect(lines.size() >= 3, "a record has not its three lines");
            if (lines.size() == 3 && lines[1] == "refused") as_if_made(record, lines[0], ++made_ids);
        }
        catalog = mods::load_catalog(root, {}, false);
    }
    expect(catalog.board_shapes.size() == 2 && made_ids == 2, "what was made is not used again");
    expect(!listed(catalog.mods, "Pack#wide") && !listed(catalog.mods, "Pack#standard") && listed(catalog.mods, "OtherDeck"),
           "a variant is still merged in place, or another mod is set aside for it");
    const auto shape_mods = [&] { return std::ranges::count_if(catalog.mods, [](const auto& mod) { return mods::is_board_shape_mod(mod.name); }); };
    expect(shape_mods() == 2 && mods::is_board_shape_mod(catalog.mods.back().name) && mods::is_board_shape_mod(catalog.mods[catalog.mods.size() - 2].name),
           "the shapes are not mods of their own below the others");
    expect(std::ranges::all_of(catalog.mods, [](const auto& mod) { return !mods::is_board_shape_mod(mod.name) || (mod.author == "Someone" && mod.version == "1.2.3"); }),
           "a shape's items do not say whose they are and which version");
    expect(std::ranges::find(catalog.set_aside, std::string("Pack#wide")) != catalog.set_aside.end(), "a variant that is a shape waits to be applied");
    expect(catalog.variants_in_play["Pack"] == "wide", "with nothing chosen, the board has not the first of the order");

    // A pack can be left out after its decks have been made. Its own layout is for another
    // build here, even though both variants are for the installed game.
    write(folder / "Pack" / "layout.toc", layout_toc("2"));
    catalog = mods::load_catalog(root, {}, false);
    mods::variants_applied(catalog);
    expect(listed(catalog.excluded, "Pack") && !listed(catalog.mods, "Pack") && shape_mods() == 0 &&
               catalog.board_shapes.empty() && mods::variant_in_play("Pack").empty() && mods::board_shape_to_wear().empty(),
           "the decks of a pack for another build still load");
    fs::remove(folder / "Pack" / "layout.toc");

    expect(mods::save_variant("Pack", "standard"), "a choice was not kept");
    // The items a player left out of the mod are left out of its shapes.
    expect(mods::save_items_left_out("Pack", {"own_pack_wheels"}), "what is left out was not kept");
    catalog = mods::load_catalog(root, {}, false);
    expect(catalog.variants_in_play["Pack"] == "standard" && catalog.board_shapes.size() == 2, "the choice is not the board's");
    expect(shape_mods() == 2 && std::ranges::all_of(catalog.mods, [](const auto& mod) { return mod.items_off.empty() == (mod.name == "OtherDeck"); }),
           "an item left out of a mod is still in its shapes, or is out of another mod");

    // Two names for the same shape, both selectable, take up one shape's worth of video memory.
    const auto pack_entry = std::ranges::find(catalog.mods, "Pack", &mods::Mod::name);
    expect(pack_entry != catalog.mods.end(), "the owner of the shapes is missing");
    if (pack_entry == catalog.mods.end() || catalog.board_shapes.size() != 2) return;
    const auto owner = *pack_entry;
    const auto parts = catalog.inactive;
    const auto alias = catalog.board_shapes[1].directory / "shape.txt";
    const auto original = lines_of(alias);
    const auto first_id = catalog.board_shapes[0].id;
    // A live merge can lose the owner on a retry. One shape also belongs to another pack.
    {
        auto retry = catalog;
        retry.board_shapes.push_back({"Pack", "plain", "", {}});
        retry.board_shapes.push_back({"OtherDeck", "shared", first_id, "other"});
        retry.variants_in_play["OtherDeck"] = "shared";
        retry.excluded.push_back(owner);
        std::erase_if(retry.mods, [](const auto& mod) { return mod.name == "Pack"; });
        mods::reconcile_variant_additions(retry);
        mods::variants_applied(retry);
        const auto shared = std::ranges::find(retry.mods, mods::board_shape_mod(first_id), &mods::Mod::name);
        expect(shared != retry.mods.end() && shared->directory == "other" && shared->items_off.empty() &&
                   !listed(retry.mods, mods::board_shape_mod(catalog.board_shapes[1].id)) &&
                   retry.board_shapes.size() == 1 && retry.board_shapes.front().owner == "OtherDeck" &&
                   mods::variant_in_play("Pack").empty() && !mods::choose_board_shape("Pack", "plain") &&
                   mods::choose_board_shape("OtherDeck", "shared") && mods::board_shape_to_wear() == mods::board_shape_item(first_id),
               "a retry lost a shared deck or kept a left-out pack's choices");
        mods::variants_applied({});
    }
    write(alias, original.at(0) + "\nshape\n" + first_id + "\n" + original.at(3) + "\n");
    catalog = mods::load_catalog(root, {}, false);
    expect(catalog.board_shapes.size() == 2 && shape_mods() == 1 && mods::kept_board_shapes(root, owner, parts).size() == 1,
           "an alias was lost from the chooser or counted twice in video memory");
    write(alias, original.at(0) + "\nshape\n" + original.at(2) + "\n" + original.at(3) + "\n");

    // The item and its shader input must still belong to the same active source. Even the other
    // variant, without a declaration, cannot be loaded alongside it as a shape.
    const auto material = folder / "Pack" / "decks" / "standard" / "reskate-materials.json";
    write(material, R"({"schema":1,"materials":[{"part":"deck","items":["Own_Pack_Deck"],"parameters":[{"guid":"1af346775c032d5b59ff5e88010069b6","type":"colour","default":[1,0,0]}]}]})");
    catalog = mods::load_catalog(root, {}, false);
    expect(catalog.board_shapes.empty() && listed(catalog.mods, "Pack#standard") && !listed(catalog.mods, "Pack#wide") &&
               std::ranges::any_of(catalog.notes, [](const auto& note) { return note.find("reskate-materials.json") != std::string::npos; }),
           "a pack with declared inputs did not explain its fallback to one variant");
    mods::variants_applied(catalog);
    const auto sources = mods::active_mod_sources();
    const auto source = std::ranges::find(sources, material.parent_path(), &mods::ModSource::directory);
    expect(source != sources.end(), "the variant's material file is no longer active");
    if (source != sources.end()) {
        const auto declarations = mods::parse_material_declarations(source->name, lines_of(source->directory / material.filename()).at(0));
        mods::ItemSource item;
        item.mod = "Pack#standard";
        item.keys = {"own_pack_deck"};
        expect(declarations.size() == 1 && declarations.front().parameters.size() == 1 &&
                   declarations.front().mod == mods::item_source_owner({item}, declarations.front().items.at(0)),
               "the variant's declared input lost its item owner");
    }
    fs::remove(material);

    // A mod that takes what others add to its variants needs the one in play in place, and one made for another build of the
    // game has nothing the merge can take.
    pack(R"(,"variant_additions":{"accept":["win32/test/deck"]})");
    expect(mods::load_catalog(root, {}, false).board_shapes.empty(), "a mod that takes additions to its variants has shapes");
    pack();
    const auto times = [&] {
        std::map<fs::path, fs::file_time_type> all;
        for (const auto& entry : fs::recursive_directory_iterator(folder / "Pack"))
            if (entry.is_regular_file()) all.emplace(entry.path(), entry.last_write_time());
        return all;
    };
    const auto before = times();
    write(folder / "Pack" / "decks" / "wide" / "layout.toc", layout_toc("2"));
    for (const auto& [path, time] : before) fs::last_write_time(path, time);   // (so that what is kept of it is still what is kept)
    expect(mods::load_catalog(root, {}, false).board_shapes.empty(), "a deck for another build of the game is a shape");
    write(root / "Data" / "layout.toc", layout_toc("1"));
    write(folder / "Pack" / "decks" / "wide" / "layout.toc", layout_toc("1"));
    for (const auto& [path, time] : before) fs::last_write_time(path, time);
    catalog = mods::load_catalog(root, {}, false);
    expect(catalog.board_shapes.size() == 2, "the same mod as before has no shapes");
    if (catalog.board_shapes.size() != 2) return;

    // One the merge cannot take: it is made again, and when that does not help its mod's variants are merged in place.
    mods::Catalog left;
    std::vector<std::string> notes;
    expect(!mods::settle_left_out_shapes(left, false, notes) && notes.empty(), "nothing was left out");
    left.excluded.push_back(catalog.mods.back());
    left.excluded.back().problems = {"a reason"};
    const auto record = left.excluded.back().directory / "shape.txt";
    const auto from = lines_of(record).at(0);
    expect(mods::settle_left_out_shapes(left, false, notes) && !fs::exists(record), "a shape that was left out is not made again");
    expect(notes.size() == 1 && notes[0].find("a reason") != std::string::npos && notes[0].find("Pack (") != std::string::npos, "why a shape was left out is not told");
    as_if_made(record, from, 1);
    expect(mods::settle_left_out_shapes(left, true, notes), "a shape that was left out is not noticed");
    catalog = mods::load_catalog(root, {}, false);
    expect(catalog.board_shapes.empty() && !catalog.mods.empty() && catalog.mods.front().name == "Pack#standard", "a shape that cannot be merged is tried again");
    unsigned reads{};
    const auto read = [&] {
        ++reads;
        as_if_made(record, from, 1);
        return left;
    };
    (void)mods::merged_with_shapes(read);
    expect(reads == 3 && lines_of(record).at(1) == "shape", "the mods are not read once more for each way out, or without end");

    // What is kept goes with its variant.
    mods::Mod wide_deck;
    wide_deck.name = "Pack#wide";
    wide_deck.directory = folder / "Pack" / "decks" / "wide";
    mods::tidy_board_shapes(root, {wide_deck});
    expect(std::distance(fs::directory_iterator(kept_in), fs::directory_iterator{}) == 1, "what was made of a variant that is gone stays");
}

// ---- A real mod on the real game --------------------------------------------------------------------------------------
// For a developer's own PC: board_shapes_tests <game folder> <a mod's folder of variants> <a new folder to write to>.
// Makes the shapes of every variant there and merges them with the game's files, as a launch does, and says what became
// of each. Only the last folder is written to.
int real(const fs::path& game, const fs::path& variants, const fs::path& work) {
    if (fs::exists(work)) throw std::runtime_error("the folder to write to is there already");
    const auto since = [](std::chrono::steady_clock::time_point start) {
        return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()) + " ms";
    };
    mods::Catalog catalog;
    catalog.data_root = game;
    catalog.root = work / "Mods";
    catalog.present = true;
    std::map<std::string, std::string> made;   // id -> variant
    bool all = true;
    for (const auto& entry : fs::directory_iterator(variants)) {
        if (!fs::exists(entry.path() / "layout.toc")) continue;
        const auto variant = entry.path().filename().string();
        const auto target = catalog.root / variant;
        fs::create_directories(target);
        const auto start = std::chrono::steady_clock::now();
        try {
            const auto shape = mods::make_board_shape(game, entry.path(), target);
            std::cout << variant << ": " << (shape.id.empty() ? "the game's own board" : "shape " + shape.id) << ", " << since(start) << '\n';
            for (const auto& note : shape.notes) std::cout << "    " << note << '\n';
            if (shape.id.empty() || !made.emplace(shape.id, variant).second) continue;
            mods::Mod mod;
            mod.name = variant;
            mod.directory = target;
            mod.provides_layout = true;
            catalog.mods.push_back(std::move(mod));
        } catch (const std::exception& failure) {
            all = false;
            std::cout << variant << ": NO SHAPE, " << since(start) << ": " << failure.what() << '\n';
        }
    }
    if (made.empty()) return 1;

    const auto start = std::chrono::steady_clock::now();
    const auto report = mods::merge_mods(catalog);
    std::cout << "merged: " << (report.built ? "yes" : "NO") << ", " << since(start) << ", " << report.superbundles << " superbundles, " << report.mergedBundles
              << " bundles combined, " << report.archives << " archives" << (report.issue.empty() ? "" : ", ") << report.issue << '\n';
    for (const auto& note : report.notes) std::cout << "    " << note << '\n';
    for (const auto& [mod, problems] : report.problems)
        for (const auto& problem : problems) std::cout << "    PROBLEM with " << mod << ": " << problem << '\n';
    for (const auto& conflict : report.conflicts) std::cout << "    CONFLICT: " << conflict.kept << " and " << conflict.lost << ": " << conflict.asset << '\n';
    if (!report.built) return 1;
    all &= report.problems.empty() && report.conflicts.empty();

    // What the game will find of each: its copies, their names in the table of presets, and its item.
    const auto merged = catalog.root / mods::generated_folder;
    const auto layout = vfs::read_layout(merged / "layout.toc");
    const mods::detail::CasStore store(game / "Data", work / "nothing", layout.root);
    const auto toc = fb::read_toc(mods::detail::read_file(merged / "Win32" / "items.toc"));
    std::map<std::string, std::size_t> documents, resources;
    std::map<std::string, std::vector<std::string>> named;
    std::map<std::string, bool> items;
    for (const auto& bundle : toc.bundles) {
        const auto listing = mods::detail::list_bundle(store, merged, game / "Data", bundle, game);
        if (!listing) {
            all = false;
            std::cout << "    PROBLEM: " << bundle.name << " cannot be read back\n";
            continue;
        }
        for (const auto& [id, variant] : made) {
            const auto copy = "/rs_" + id + "_";
            for (const auto& one : listing->manifest.ebx) {
                documents[id] += ascii_lower(one.name).find(copy) != std::string::npos;
                items[id] |= ascii_lower(one.name).ends_with(mods::board_shape_item(id));
            }
            for (const auto& one : listing->manifest.resources) resources[id] += ascii_lower(one.name).find(copy) != std::string::npos;
        }
        const auto table = std::ranges::find(listing->manifest.resources, std::string(preset_table), [](const auto& one) { return ascii_lower(one.name); });
        if (table == listing->manifest.resources.end()) continue;
        const auto place = listing->manifest.ebx.size() + static_cast<std::size_t>(table - listing->manifest.resources.begin());
        for (const auto& preset : fb::bundle_ref::presets({mods::detail::read_asset(store, merged, game / "Data", *listing, place, game), table->resourceMeta}))
            for (const auto& [id, variant] : made)
                if (const auto at = preset.path.find("rs_" + id + "_"); at != std::string::npos) named[id].push_back(preset.path.substr(at + 4 + id.size()));
    }
    for (const auto& [id, variant] : made) {
        std::cout << variant << ": " << documents[id] << " documents, " << resources[id] << " resources, item " << (items[id] ? "there" : "MISSING") << ", by name:";
        for (const auto& name : named[id]) std::cout << ' ' << name;
        std::cout << '\n';
        all &= documents[id] && resources[id] && items[id] && !named[id].empty();
    }
    std::cout << (all ? "Everything is there.\n" : "Not everything is as it should be.\n");
    return all ? 0 : 1;
}
} // namespace

int main(int argc, char** argv) try {
    if (argc == 4) return real(argv[1], argv[2], argv[3]);
    const Folder folder;
    made(folder.path);
    remembered(folder.path / "kept");
    chosen();
    catalogue(folder.path / "mods");
    if (failures) return 1;
    std::cout << "Board shapes: made, chosen, listed and refused as they should be.\n";
    return 0;
} catch (const std::exception& failure) {
    std::cerr << "FAIL: " << failure.what() << '\n';
    return 1;
}
