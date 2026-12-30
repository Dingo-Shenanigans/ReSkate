// A variant that brings its own deck, trucks or wheels does it with its own copy of the bundles the game's are in: under
// the game's names, so only one variant's can be in the game. What is written here only ADDS. Each replaced mesh and
// texture gets a name of its own, and so does everything between it and a name the game's board script asks for:
//
//   a model:  blueprint -> mesh -> mesh set (a resource) -> its geometry (chunks), and the line in the bundle's mesh
//             variation database without which the mesh is not drawn
//   a look:   appearance preset -> texture -> its header (a resource) -> its pixels (a chunk)
//
// The game finds the copies through its table of presets, as it finds what any pack of cosmetics adds. The materials
// stay the game's: a copy's sections name the same ones, which is why a texture only a material names is not copied.
//
// The game's formats are read, never assumed: a field is changed when what it holds is known (a hash is made again from
// the old name first), and what is not understood is refused (NoShape), which leaves the variant to be merged in place.
#include "board_shape_maker.h"
#include "board_shape_names.h"
#include "mod_merge_internal.h"
#include "native_db.h"
#include "Engine/Core/Text/ascii.h"
#include "Engine/Resource/bundle_ref_table.h"
#include "Engine/Resource/cas_codec.h"
#include "Engine/Resource/ebx_carry.h"
#include "Engine/Resource/ebx_document.h"
#include "Engine/Resource/ebx_fixup_repair.h"
#include "Engine/Resource/ebx_writer.h"
#include "Engine/Resource/mesh_set.h"
#include "Engine/Resource/mesh_variation_merge.h"
#include "Engine/Resource/texture.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace dingosdk::mods::detail {
namespace {
namespace ebx = fb::ebx;
using Bytes = std::vector<std::byte>;
using fb::AssetKind;

constexpr std::uint32_t mesh_set_type = 0x49b156d4;
constexpr std::string_view items_toc = "win32/items.toc";
constexpr std::string_view shared_bundle = "win32/characters/customization/configs/cas_main_sharedbundle";
constexpr std::string_view preset_table = "characters/customization/configs/cas_main_bundlereftable";
constexpr std::string_view main_item_list = "items/itemmastercollection";
constexpr std::string_view metrics_suffix = "metricsasset";
// The grip pattern of a board whose player chose none: what the item of a shape looks like.
constexpr std::string_view plain_cutout = "own_deckgripcutout_gen_popsicle_00001";
constexpr std::uint16_t first_archive = 1;   // what every mod is built with; the merge gives it a place of its own

// What a board is built of, and the detail its materials share. What a player wears is in the same table of presets, but
// no board asks for it.
bool is_board_part(std::string_view name) {
    return name.starts_with("characters/") && name.find("/skateboard/") != std::string_view::npos;
}
std::string leaf_of(std::string_view path) {
    const auto slash = path.rfind('/');
    return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}
std::string folder_of(std::string_view path) {
    const auto slash = path.rfind('/');
    return std::string(slash == std::string_view::npos ? std::string_view{} : path.substr(0, slash + 1));
}

// The 32-bit hashes of a name that the game's documents hold beside it.
using NameHash = std::uint32_t (*)(std::string_view);
std::uint32_t times33(std::string_view text) {
    std::uint32_t value = 5381;
    for (const char c : text) value = value * 33U ^ static_cast<unsigned char>(c);
    return value;
}
std::uint32_t times33_lower(std::string_view text) { return times33(ascii_lower(text)); }
std::uint32_t fnv1_lower(std::string_view text) {
    std::uint32_t value = 0x811C9DC5U;
    for (const char c : ascii_lower(text)) value = value * 0x01000193U ^ static_cast<unsigned char>(c);
    return value;
}
std::uint32_t fnv1a_lower(std::string_view text) {
    std::uint32_t value = 0x811C9DC5U;
    for (const char c : ascii_lower(text)) value = (value ^ static_cast<unsigned char>(c)) * 0x01000193U;
    return value;
}
constexpr std::array<NameHash, 4> name_hashes{times33, times33_lower, fnv1_lower, fnv1a_lower};

// What the copies are called and numbered. All of it follows from the shape's id and from what is copied, so a copy is
// the same in every bundle that has it, and on every PC.
class Identities {
public:
    explicit Identities(std::string id) : id_(std::move(id)) {}
    [[nodiscard]] const std::string& id() const noexcept { return id_; }
    [[nodiscard]] std::string name(std::string_view old) const {
        return std::string(board_shape_folder) + board_shape_asset(id_, leaf_of(ascii_lower(old)));
    }
    [[nodiscard]] fb::Guid guid(const fb::Guid& old, std::string_view use) const {
        const auto sum = digest(old.bytes, use);
        fb::Guid value;
        std::copy_n(sum.bytes.begin(), value.bytes.size(), value.bytes.begin());
        return value;
    }
    // The last bit of a chunk's guid tells the game's streamer how the chunk is packed: it stays as it is.
    [[nodiscard]] fb::Guid chunk(const fb::Guid& old, std::string_view owner) const {
        auto value = guid(old, ascii_lower(owner));
        value.bytes[15] = (value.bytes[15] & std::byte{0xFE}) | (old.bytes[15] & std::byte{1});
        return value;
    }
    // (The game takes a resource's id for an address when its last two bits are 10.)
    [[nodiscard]] std::uint64_t resource(std::uint64_t old) const {
        std::array<std::byte, 8> bytes{};
        std::memcpy(bytes.data(), &old, bytes.size());
        const auto sum = digest(bytes, "resource");
        std::uint64_t value{};
        std::memcpy(&value, sum.bytes.data(), sizeof(value));
        return (value & 3U) == 2U ? value | 1U : value;
    }

private:
    [[nodiscard]] fb::Sha1 digest(std::span<const std::byte> old, std::string_view use) const {
        Bytes text;
        for (const char c : id_) text.push_back(static_cast<std::byte>(c));
        text.insert(text.end(), old.begin(), old.end());
        for (const char c : use) text.push_back(static_cast<std::byte>(c));
        return sha1_of(text);
    }
    std::string id_;
};

// What stands in a copy for what the original says.
struct Renames {
    std::map<fb::Guid, fb::Guid> files;
    std::map<std::pair<fb::Guid, fb::Guid>, fb::Guid> objects;   // by the document and the object in it
    std::map<std::uint64_t, std::uint64_t> resources;
    std::map<std::string, std::string, std::less<>> names;       // by the lower-case name, whole and its last part

    void add(const ebx::Document& document, const Identities& identities) {
        files.emplace(document.fileGuid, identities.guid(document.fileGuid, "document"));
        for (const auto& instance : document.instances)
            if (instance.exported)
                objects.emplace(std::pair{document.fileGuid, instance.instanceGuid}, identities.guid(instance.instanceGuid, "object"));
    }
    void add(std::string_view old, const std::string& fresh) {
        const auto name = ascii_lower(old);
        names.emplace(name, fresh);
        names.emplace(leaf_of(name), leaf_of(fresh));
    }
};

// Puts what a copy says into a document.
class Rewriter {
public:
    explicit Rewriter(const Renames& renames) : renames_(renames) {}

    // The document becomes the copy: its own guid and its objects' too.
    void copy(ebx::Document& document) const {
        const auto old = document.fileGuid;
        document.fileGuid = renames_.files.at(old);
        for (auto& instance : document.instances)
            if (instance.exported) instance.instanceGuid = renames_.objects.at({old, instance.instanceGuid});
        contents(document);
        ebx::detail::sort_instances(document);
    }
    // The document stays itself, and refers to the copies from now on.
    void contents(ebx::Document& document) const {
        for (auto& import : document.imports) import = mapped(import);
        for (auto& instance : document.instances)
            if (instance.object) (void)object(*instance.object, {});
    }

private:
    using Renamed = std::vector<std::pair<std::string, std::string>>;   // the names changed beside a value or above it

    [[nodiscard]] ebx::ImportReference mapped(const ebx::ImportReference& import) const {
        const auto file = renames_.files.find(import.fileGuid);
        if (file == renames_.files.end()) return import;
        const auto named = renames_.objects.find({import.fileGuid, import.classGuid});
        if (named == renames_.objects.end()) throw NoShape("a document names an object that its own document does not have");
        return {file->second, named->second};
    }
    bool rename(std::string& text, Renamed& renamed) const {
        const auto fresh = renames_.names.find(ascii_lower(text));
        if (fresh == renames_.names.end()) return false;
        renamed.emplace_back(text, fresh->second);
        text = fresh->second;
        return true;
    }
    [[nodiscard]] static std::optional<std::uint32_t> hashed(std::uint32_t held, const Renamed& renamed) {
        for (const auto& [old, fresh] : renamed)
            for (const auto hash : name_hashes)
                if (hash(old) == held) return hash(fresh);
        return std::nullopt;
    }
    // All three say whether anything was changed.
    bool object(ebx::Object& target, Renamed renamed) const {
        bool changed{};
        for (auto& field : target.fields) changed |= name(field.value, renamed);
        for (auto& field : target.fields) changed |= value(field.value, renamed);
        return changed;
    }
    // A name as it stands, or in a box.
    bool name(ebx::Value& target, Renamed& renamed) const {
        if (auto* text = std::get_if<std::string>(&target.data)) return rename(*text, renamed);
        auto* box = std::get_if<ebx::BoxedReference>(&target.data);
        if (!box || !box->content || !name(box->content->value, renamed)) return false;
        return box->rewritten = true;
    }
    bool value(ebx::Value& target, const Renamed& renamed) const {
        bool changed{};
        if (auto* list = std::get_if<ebx::Value::Array>(&target.data)) {
            for (auto& element : *list) {
                auto beside = renamed;
                changed |= name(element, beside) || value(element, renamed);
            }
        } else if (auto* nested = std::get_if<std::shared_ptr<ebx::Object>>(&target.data)) {
            if (*nested) changed = object(**nested, renamed);
        } else if (auto* box = std::get_if<ebx::BoxedReference>(&target.data)) {
            if (box->content && value(box->content->value, renamed)) changed = box->rewritten = true;
        } else if (auto* reference = std::get_if<ebx::ResourceReference>(&target.data)) {
            if (const auto fresh = renames_.resources.find(reference->id); fresh != renames_.resources.end()) {
                reference->id = fresh->second;
                changed = true;
            }
        } else if (auto* whole = std::get_if<std::uint64_t>(&target.data)) {
            if (const auto fresh = renames_.resources.find(*whole); fresh != renames_.resources.end()) {
                *whole = fresh->second;
                changed = true;
            } else if (*whole && *whole <= 0xFFFFFFFFU) {
                if (const auto hash = hashed(static_cast<std::uint32_t>(*whole), renamed)) {
                    *whole = *hash;
                    changed = true;
                }
            }
        } else if (auto* number = std::get_if<std::int64_t>(&target.data)) {
            if (*number && *number == static_cast<std::int64_t>(static_cast<std::int32_t>(*number)))
                if (const auto hash = hashed(static_cast<std::uint32_t>(*number), renamed)) {
                    *number = static_cast<std::int64_t>(static_cast<std::int32_t>(*hash));
                    changed = true;
                }
        }
        return changed;
    }

    const Renames& renames_;
};

template <typename Visit> void each_value(const ebx::Value& value, Visit&& visit) {
    visit(value);
    if (const auto* list = std::get_if<ebx::Value::Array>(&value.data)) {
        for (const auto& element : *list) each_value(element, visit);
    } else if (const auto* object = std::get_if<std::shared_ptr<ebx::Object>>(&value.data)) {
        if (*object)
            for (const auto& field : (*object)->fields) each_value(field.value, visit);
    } else if (const auto* box = std::get_if<ebx::BoxedReference>(&value.data)) {
        if (box->content) each_value(box->content->value, visit);
    }
}
template <typename Visit> void each_value_of(const ebx::Document& document, Visit&& visit) {
    for (const auto& instance : document.instances)
        if (instance.object)
            for (const auto& field : instance.object->fields) each_value(field.value, visit);
}
std::set<std::uint64_t> resources_of(const ebx::Document& document) {
    std::set<std::uint64_t> ids;
    each_value_of(document, [&](const ebx::Value& value) {
        if (const auto* reference = std::get_if<ebx::ResourceReference>(&value.data); reference && reference->id) ids.insert(reference->id);
    });
    return ids;
}

// The number a root's field holds, when it has that field.
std::optional<std::uint64_t> root_number(const ebx::Document& document, std::string_view name) {
    const auto* root = document.root();
    const auto* field = root && root->object ? root->object->find(name) : nullptr;
    if (!field) return std::nullopt;
    if (const auto* whole = std::get_if<std::uint64_t>(&field->value.data)) return *whole;
    if (const auto* number = std::get_if<std::int64_t>(&field->value.data)) return static_cast<std::uint64_t>(*number);
    return std::nullopt;
}

Bytes write_repaired(const ebx::Document& document) {
    auto bytes = ebx::write_document(document);
    if (auto repaired = ebx::repair_type_fixups(bytes)) return std::move(repaired->bytes);
    return bytes;
}

// ---- Chunks ----------------------------------------------------------------------------------------------------------

// The chunks a mesh set or a texture names; nothing for another resource.
std::vector<fb::Guid> chunks_of(const fb::BundleAsset& asset, std::span<const std::byte> bytes) {
    std::vector<fb::Guid> result;
    const auto add = [&](const fb::Guid& guid) {
        if (guid != fb::Guid{} && std::ranges::find(result, guid) == result.end()) result.push_back(guid);
    };
    try {
        if (asset.resourceType == fb::texture_resource_type) {
            add(fb::read_texture_header(bytes, asset.resourceMeta).chunk);
        } else if (asset.resourceType == mesh_set_type) {
            std::size_t lods = 1;
            for (std::size_t lod = 0; lod < lods; ++lod) add(fb::any_mesh_lod_geometry(bytes, lod, &lods).chunk);
        }
    } catch (const std::exception& failure) {
        throw NoShape(asset.name + ": " + failure.what());
    }
    return result;
}

void replace_guid(Bytes& bytes, const fb::Guid& old, const fb::Guid& fresh) {
    bool found{};
    for (auto at = bytes.begin();;) {
        at = std::search(at, bytes.end(), old.bytes.begin(), old.bytes.end());
        if (at == bytes.end()) break;
        std::ranges::copy(fresh.bytes, at);
        at += static_cast<std::ptrdiff_t>(fresh.bytes.size());
        found = true;
    }
    if (!found) throw NoShape("a chunk's guid is not where its resource should have it");
}

native_db::Node field_of(unsigned type, const char* name, std::vector<unsigned char> payload) {
    native_db::Node node;
    node.type = type;
    node.named = true;
    node.name = name;
    node.owned = std::move(payload);
    return node;
}
// A bundle has a record for each of its chunks: whose it is, and a texture's first level that is always there. `like` is
// the one of the chunk copied, when there is one.
native_db::Node record_for(const native_db::Node* like, std::string_view owner) {
    const auto hash = owner_hash(owner);
    std::vector<unsigned char> bytes(sizeof(hash));
    std::memcpy(bytes.data(), &hash, sizeof(hash));
    if (like) {
        auto row = *like;
        if (auto* held = row.field("h64"); held && held->payload().size() == bytes.size()) {
            held->owned = std::move(bytes);
            return row;
        }
    }
    std::vector<unsigned char> mip(4);
    if (like)
        if (const auto* meta = like->field("meta"))
            if (const auto* first = meta->field("firstMip"); first && first->payload().size() == mip.size())
                mip.assign(first->payload().begin(), first->payload().end());
    native_db::Node meta;
    meta.type = 2;
    meta.named = true;
    meta.name = "meta";
    meta.terminated = true;
    meta.children.push_back(field_of(8, "firstMip", std::move(mip)));
    native_db::Node row;
    row.type = 2;
    row.terminated = true;
    row.children.push_back(field_of(9, "h64", std::move(bytes)));
    row.children.push_back(std::move(meta));
    return row;
}
// (What is read stays a view of `data`.)
native_db::Node read_records(std::span<const std::byte> data) {
    return native_db::read({reinterpret_cast<const unsigned char*>(data.data()), data.size()}, "chunk metadata", nullptr,
                           {.unique_fields = false, .max_entries = data.size()});
}
std::uint64_t owner_in(const native_db::Node& record) {
    std::uint64_t owner{};
    if (const auto* held = record.field("h64"); held && held->payload().size() == sizeof(owner))
        std::memcpy(&owner, held->payload().data(), sizeof(owner));
    return owner;
}
// The places of a bundle's chunks in the order of their guids. The game has their records in that order, wherever the
// chunks themselves are listed.
std::vector<std::size_t> by_guid(const std::vector<fb::BundleAsset>& chunks) {
    std::vector<std::size_t> order(chunks.size());
    std::iota(order.begin(), order.end(), std::size_t{});
    std::ranges::stable_sort(order, {}, [&](std::size_t at) { return chunks[at].guid; });
    return order;
}

// ---- Bundles ---------------------------------------------------------------------------------------------------------

// One layer's copy of a bundle: the variant's or the game's.
struct Side {
    fs::path root;
    std::string name;
    std::uint8_t load_flag{};
    Listing listing;
    std::map<std::string, std::size_t, std::less<>> documents, resources;   // by lower-case name, their place
    std::map<fb::Guid, std::size_t> chunks;
    std::optional<native_db::Node> records;

    [[nodiscard]] std::size_t place(AssetKind kind, std::size_t index) const {
        if (kind == AssetKind::ebx) return index;
        if (kind == AssetKind::resource) return listing.manifest.ebx.size() + index;
        return listing.manifest.ebx.size() + listing.manifest.resources.size() + index;
    }
    [[nodiscard]] const fb::BundleFileInfo& file(AssetKind kind, std::size_t index) const {
        return listing.files.at(listing.first + place(kind, index));
    }
    [[nodiscard]] const native_db::Node* record(std::size_t index) {
        const auto& list = listing.manifest.chunkMetadata;
        if (list.empty()) return nullptr;
        if (!records) records = read_records(list);
        return index < records->children.size() ? &records->children[index] : nullptr;
    }
};

// What the variant does to a bundle.
struct Change {
    std::string bundle;                                            // lower case
    std::unique_ptr<Side> own;
    Side* game{};
    std::vector<std::size_t> models;                               // mesh sets and textures in place of the game's
    std::vector<std::size_t> changed_documents;                    // the game's documents it has its own version of
    std::vector<std::size_t> added_documents, added_resources, added_chunks;
    std::map<std::size_t, fb::Guid> listed;                        // the documents that were read, by their place
};

// A document the variant's bundles list.
struct Known {
    std::string name;
    ebx::Document document;
    std::set<std::uint64_t> resources;
    bool added{};
};

// A bundle as it is written: all of the game's as the game has it, and what is added.
struct Made {
    std::string name;
    std::uint8_t load_flag{};
    const Side* game{};
    fb::BinaryBundle manifest;
    std::vector<fb::BundleFileInfo> documents, resources, chunks;
    std::optional<native_db::Node> list;                           // the chunk list, once a chunk was added,
    std::vector<native_db::Node> records;                          // and each chunk's record, as the chunks are in `manifest`
    std::set<std::string> added;                                   // what was, so that nothing is twice
};

class Maker {
public:
    Maker(const fs::path& game, const fs::path& source, const fs::path& target, const DocumentCodec& documents)
        : documents_as_(documents), game_(game), base_(game / L"Data"), source_(source), target_(target),
          layout_(vfs::read_layout(base_ / L"layout.toc")), store_(base_, target_, layout_.root) {}

    BoardShapeMade make() {
        const auto files = scan(source_);
        if (files.tocs.empty()) return {};
        for (const auto& toc : files.tocs)
            if (ascii_lower(toc) != items_toc) throw NoShape("it also changes " + toc);
        own_toc_ = fb::read_toc(read_file(source_ / L"Win32" / L"items.toc"));
        game_toc_ = fb::read_toc(read_file(base_ / L"Win32" / L"items.toc"));
        for (const auto& bundle : game_toc_.bundles) game_bundles_.emplace(ascii_lower(bundle.name), &bundle);
        for (const auto& chunk : game_toc_.chunks)
            if (!chunk.removed) game_chunks_.emplace(chunk.guid, &chunk);
        for (const auto& chunk : own_toc_.chunks)
            if (chunk.location.patch && !chunk.removed) own_chunks_.emplace(chunk.guid, &chunk);

        for (const auto& bundle : own_toc_.bundles) compare(bundle);
        if (std::ranges::all_of(changes_, [](const Change& change) { return change.models.empty(); }))
            throw NoShape("it replaces no board model");
        identities_.emplace(shape_id());   // (before what follows adds to the variant's own table and lists)
        read_table();
        read_documents();
        follow();
        name_copies();
        for (auto& change : changes_) {
            copy_models(change);
            describe_meshes(change);
        }
        for (const auto& mesh : meshes_)
            if (!described_.contains(renames_.files.at(mesh)))
                throw NoShape("no mesh variation database lists " + documents_.at(mesh).name);
        carry_additions();
        make_item();
        write();
        check();
        return {identities_->id(), std::move(notes_), std::move(added_)};
    }

private:
    // ---- Reading ----
    std::unique_ptr<Side> read_side(const fs::path& root, const fb::TocBundle& bundle) const {
        auto listing = list_bundle(store_, root, base_, bundle, game_);
        if (!listing) throw std::runtime_error("the asset list of " + bundle.name + " cannot be read");
        auto side = std::make_unique<Side>();
        side->root = root;
        side->name = bundle.name;
        side->load_flag = bundle.loadFlag;
        side->listing = std::move(*listing);
        const auto& manifest = side->listing.manifest;
        if (side->listing.files.size() != side->listing.first + side->place(AssetKind::chunk, manifest.chunks.size()))
            throw NoShape("the asset list of " + bundle.name + " does not fit its files");
        for (std::size_t at = 0; at < manifest.ebx.size(); ++at) side->documents.emplace(ascii_lower(manifest.ebx[at].name), at);
        for (std::size_t at = 0; at < manifest.resources.size(); ++at) side->resources.emplace(ascii_lower(manifest.resources[at].name), at);
        for (std::size_t at = 0; at < manifest.chunks.size(); ++at) side->chunks.emplace(manifest.chunks[at].guid, at);
        return side;
    }
    Side& game_side(const std::string& bundle) {
        if (const auto held = game_sides_.find(bundle); held != game_sides_.end()) return *held->second;
        const auto listed = game_bundles_.find(bundle);
        if (listed == game_bundles_.end()) throw NoShape("the game has no bundle " + bundle);
        return *game_sides_.emplace(bundle, read_side(base_, *listed->second)).first->second;
    }
    Bytes payload(const Side& side, AssetKind kind, std::size_t index) const {
        return read_asset(store_, side.root, base_, side.listing, side.place(kind, index), game_);
    }

    // What the variant's copy of a bundle has that the game's has not, and what it has otherwise.
    void compare(const fb::TocBundle& bundle) {
        Change change;
        change.bundle = ascii_lower(bundle.name);
        change.game = &game_side(change.bundle);
        change.own = read_side(source_, bundle);
        const auto& own = change.own->listing.manifest;
        const auto& theirs = change.game->listing.manifest;
        for (const auto& file : change.own->listing.files)
            if (file.location.patch && !install_chunk_) install_chunk_ = file.location.installChunk;
        for (std::size_t at = 0; at < own.ebx.size(); ++at) {
            const auto name = ascii_lower(own.ebx[at].name);
            const auto held = change.game->documents.find(name);
            if (held == change.game->documents.end()) change.added_documents.push_back(at);
            else if (theirs.ebx[held->second].sha1 == own.ebx[at].sha1) continue;
            else if (kept_list(name)) changed_[change.bundle][name] = payload(*change.own, AssetKind::ebx, at);
            else if (!name.ends_with(metrics_suffix)) change.changed_documents.push_back(at);
        }
        for (std::size_t at = 0; at < own.resources.size(); ++at) {
            const auto name = ascii_lower(own.resources[at].name);
            const auto type = own.resources[at].resourceType;
            const auto held = change.game->resources.find(name);
            if (held == change.game->resources.end()) {
                change.added_resources.push_back(at);
            } else if (theirs.resources[held->second].sha1 == own.resources[at].sha1) {
                continue;
            } else if (type == mesh_set_type || type == fb::texture_resource_type) {
                change.models.push_back(at);
            } else if (name == preset_table) {
                table_ = payload(*change.own, AssetKind::resource, at);
                table_meta_ = own.resources[at].resourceMeta;
            } else {
                throw NoShape("it changes " + own.resources[at].name);
            }
        }
        for (std::size_t at = 0; at < own.chunks.size(); ++at)
            if (!change.game->chunks.contains(own.chunks[at].guid)) change.added_chunks.push_back(at);
        changes_.push_back(std::move(change));
    }
    // The documents mods only add lines to: the merge combines them, so the variant's own version goes along.
    static bool kept_list(const std::string& name) { return item_list_name(name) || ebx::variation_database_name(name); }

    // The same variant has the same id on every PC, whatever the mod's folder is called. All it has of its own is in it, by
    // name and content: two that share a mesh and differ in anything else are two shapes.
    std::string shape_id() const {
        std::set<std::string> parts;
        const auto add = [&](std::string_view bundle, std::string_view name, const fb::Sha1& sum) {
            parts.insert(std::string(bundle) + ' ' + ascii_lower(name) + ' ' + hex_digits(sum.bytes));
        };
        for (const auto& change : changes_) {
            const auto& own = change.own->listing.manifest;
            for (const auto* places : {&change.changed_documents, &change.added_documents})
                for (const auto at : *places) add(change.bundle, own.ebx[at].name, own.ebx[at].sha1);
            for (const auto* places : {&change.models, &change.added_resources})
                for (const auto at : *places) add(change.bundle, own.resources[at].name, own.resources[at].sha1);
            for (std::size_t at = 0; at < own.chunks.size(); ++at)
                if (change.own->file(AssetKind::chunk, at).location.patch) add(change.bundle, own.chunks[at].guid.string(), own.chunks[at].sha1);
        }
        for (const auto& [bundle, lists] : changed_)
            for (const auto& [name, bytes] : lists) add(bundle, name, sha1_of(bytes));
        if (!table_.empty()) add(shared_bundle, preset_table, sha1_of(table_));
        for (const auto& [guid, chunk] : own_chunks_) add({}, guid.string(), stored_hash(*chunk));
        std::string text;
        for (const auto& part : parts) text += part + '\n';
        const auto sum = sha1_of(std::as_bytes(std::span(text)));
        return hex_digits(std::span<const std::byte>(sum.bytes).first(8));
    }

    void read_table() {
        const auto& shared = game_side(std::string(shared_bundle));
        const auto held = shared.resources.find(preset_table);
        if (held == shared.resources.end()) throw NoShape("the game's table of presets is not where it was");
        if (table_.empty()) {
            table_ = payload(shared, AssetKind::resource, held->second);
            table_meta_ = shared.listing.manifest.resources[held->second].resourceMeta;
        }
        for (auto& preset : fb::bundle_ref::presets({table_, table_meta_})) {
            auto name = ascii_lower(preset.path);
            presets_.emplace(std::move(name), std::move(preset));
        }
    }

    // Every document of the bundles that have a model of the variant's, and what it added elsewhere.
    void read_documents() {
        for (auto& change : changes_) {
            const auto& own = change.own->listing.manifest;
            std::set<std::size_t> needed(change.added_documents.begin(), change.added_documents.end());
            const auto added = needed;
            needed.insert(change.changed_documents.begin(), change.changed_documents.end());
            const auto sure = needed;
            if (!change.models.empty())
                for (std::size_t at = 0; at < own.ebx.size(); ++at) needed.insert(at);
            for (const auto at : needed) {
                const auto name = ascii_lower(own.ebx[at].name);
                if (kept_list(name) || name.ends_with(metrics_suffix)) continue;
                const auto bytes = payload(*change.own, AssetKind::ebx, at);
                try {
                    auto document = documents_as_.read(bytes);
                    auto resources = resources_of(document);
                    const auto guid = document.fileGuid;
                    change.listed.emplace(at, guid);
                    documents_.try_emplace(guid, Known{own.ebx[at].name, std::move(document), std::move(resources), added.contains(at)});
                } catch (const std::exception& failure) {
                    // (One of the game's own that cannot be read is no way to a model.)
                    if (sure.contains(at)) throw NoShape(own.ebx[at].name + ": " + failure.what());
                }
            }
        }
    }

    // ---- What has to be copied ----
    // The documents on the way from a name the game asks for to a model of the variant's.
    void follow() {
        std::map<std::string, std::set<fb::Guid>> holders;   // by the model's name, the documents that name its resource
        std::set<fb::Guid> leading;
        for (const auto& change : changes_)
            for (const auto at : change.models) {
                const auto& model = change.own->listing.manifest.resources[at];
                const auto name = ascii_lower(model.name);
                auto& held = holders[name];
                for (const auto& [guid, known] : documents_)
                    if (known.resources.contains(model.resourceId) || ascii_lower(known.name) == name) held.insert(guid);
                leading.insert(held.begin(), held.end());
            }
        for (bool grew = true; grew;) {
            grew = false;
            for (const auto& [guid, known] : documents_)
                if (!leading.contains(guid) &&
                    std::ranges::any_of(known.document.imports, [&](const auto& import) { return leading.contains(import.fileGuid); })) {
                    leading.insert(guid);
                    grew = true;
                }
        }
        std::vector<fb::Guid> open;
        const auto take = [&](const fb::Guid& wanted) {
            const auto known = documents_.find(wanted);
            if (known != documents_.end() && !known->second.added && leading.contains(wanted) && copies_.insert(wanted).second) open.push_back(wanted);
        };
        for (const auto& guid : leading) {
            const auto& known = documents_.at(guid);
            // What the variant added keeps its name, and refers to the copies.
            if (known.added)
                for (const auto& import : known.document.imports) take(import.fileGuid);
            else if (const auto name = ascii_lower(known.name); is_board_part(name) && presets_.contains(name)) take(guid);
        }
        while (!open.empty()) {
            const auto guid = open.back();
            open.pop_back();
            for (const auto& import : documents_.at(guid).document.imports) take(import.fileGuid);
        }

        std::set<std::string> left;
        for (const auto& change : changes_) {
            const auto& own = change.own->listing.manifest;
            for (const auto at : change.models) {
                const auto& model = own.resources[at];
                const auto name = ascii_lower(model.name);
                for (const auto& guid : holders[name]) {
                    if (!copies_.contains(guid)) continue;
                    models_.insert(name);
                    if (model.resourceType == mesh_set_type) meshes_.insert(guid);
                }
                if (models_.contains(name)) continue;
                if (!is_board_part(name)) throw NoShape("it changes " + model.name + ", which is no part of a board");
                if (model.resourceType == mesh_set_type) throw NoShape("the game asks for " + model.name + " by no name this can give a copy");
                left.insert(leaf_of(name));
            }
            for (const auto at : change.changed_documents) {
                const auto listed = change.listed.find(at);
                if (listed == change.listed.end() || !copies_.contains(listed->second)) throw NoShape("it changes " + own.ebx[at].name);
            }
        }
        if (models_.empty()) throw NoShape("nothing it replaces can have a copy");
        for (const auto& name : left)
            notes_.push_back("its own " + name + " is not used: only the game's material names that texture, so the game's stays");
    }

    void name_copies() {
        std::map<std::string, std::string> leaves;
        for (const auto& guid : copies_) {
            const auto& known = documents_.at(guid);
            const auto name = ascii_lower(known.name);
            const auto [held, fresh] = leaves.emplace(leaf_of(name), name);
            if (!fresh && held->second != name) throw NoShape("two of the parts it changes are called " + held->first);
            renames_.add(known.document, *identities_);
            renames_.add(name, identities_->name(name));
            if (const auto preset = presets_.find(name); preset != presets_.end())
                rows_.push_back({identities_->name(name), preset->second.path});
        }
        for (const auto& change : changes_)
            for (const auto at : change.models) {
                const auto& model = change.own->listing.manifest.resources[at];
                if (model.resourceId && models_.contains(ascii_lower(model.name)))
                    renames_.resources.emplace(model.resourceId, identities_->resource(model.resourceId));
            }
    }

    // ---- Copying ----
    void copy_models(Change& change) {
        const auto& own = change.own->listing.manifest;
        for (const auto at : change.models) {
            auto asset = own.resources[at];
            if (!models_.contains(ascii_lower(asset.name))) continue;
            auto& bundle = made(change.bundle);
            auto bytes = payload(*change.own, AssetKind::resource, at);
            asset.name = identities_->name(asset.name);
            if (const auto fresh = renames_.resources.find(asset.resourceId); fresh != renames_.resources.end()) asset.resourceId = fresh->second;
            // (The names inside a mesh set stay the original's, as in the meshes ReSkate Studio adds.)
            for (const auto& chunk : chunks_of(asset, bytes)) replace_guid(bytes, chunk, copy_chunk(bundle, *change.own, *change.game, chunk, asset.name));
            add_resource(bundle, std::move(asset), bytes);
        }
        for (const auto& [at, guid] : change.listed)
            if (copies_.contains(guid)) add_document(made(change.bundle), identities_->name(own.ebx[at].name), copied_document(guid));
    }
    const Bytes& copied_document(const fb::Guid& guid) {
        if (const auto held = copied_documents_.find(guid); held != copied_documents_.end()) return held->second;
        const auto& known = documents_.at(guid);
        auto document = ebx::detail::clone_document(known.document);
        Rewriter(renames_).copy(document);
        expect_new_hash(known.document, document, "NameHash", known.name);
        return copied_documents_.emplace(guid, documents_as_.write(document)).first->second;
    }
    // The game looks a mesh or an item up by the hash of its name: a copy with the original's would be the original.
    static void expect_new_hash(const ebx::Document& original, const ebx::Document& copy, std::string_view field, const std::string& name) {
        const auto held = root_number(original, field);
        if (held && *held && root_number(copy, field) == held) throw NoShape("how the game hashes the name of " + name + " is not known");
    }

    // A chunk one of the copies reads, under a guid of its own: the same guid could name only one variant's bytes.
    fb::Guid copy_chunk(Made& bundle, Side& from, Side& game, const fb::Guid& old, const std::string& owner) {
        const auto fresh = identities_->chunk(old, owner);
        bool found{};
        if (const auto held = from.chunks.find(old); held != from.chunks.end()) {
            found = true;
            auto asset = from.listing.manifest.chunks[held->second];
            asset.guid = fresh;
            add_chunk(bundle, std::move(asset), copied(from.root, from.file(AssetKind::chunk, held->second)), record_for(record_of(from, game, held->second), owner));
        }
        if (const auto own = own_chunks_.find(old); own != own_chunks_.end()) {
            found = true;
            list_chunk(fresh, *own->second);
        } else if (const auto shipped = game_chunks_.find(old); shipped != game_chunks_.end()) {
            found = true;
            list_chunk(fresh, *shipped->second);
        }
        if (!found) throw NoShape("the chunk " + old.string() + " of " + owner + " is not there");
        return fresh;
    }
    // The record of a chunk a bundle lists. One of the game's has the game's, which are in the order of the guids; for what
    // a mod has of its own, its list has the record where it lists the chunk.
    static const native_db::Node* record_of(Side& from, Side& game, std::size_t index) {
        const auto& chunk = from.listing.manifest.chunks[index];
        const auto held = game.chunks.find(chunk.guid);
        if (held == game.chunks.end() || game.listing.manifest.chunks[held->second].sha1 != chunk.sha1) return from.record(index);
        return game.record(static_cast<std::size_t>(std::ranges::count_if(
            game.listing.manifest.chunks, [&](const auto& other) { return other.guid < chunk.guid; })));
    }
    // The same chunk under its own guid, for something the variant added: `owner`, when it is known. (One of the game's
    // that the bundle has anyway stays as it is.)
    void carry_chunk(Made& bundle, Side& from, const fb::Guid& guid, std::string_view owner = {}) {
        if (const auto held = from.chunks.find(guid); held != from.chunks.end() && !bundle.game->chunks.contains(guid)) {
            const auto* row = from.record(held->second);
            const auto& asset = from.listing.manifest.chunks[held->second];
            add_chunk(bundle, asset, copied(from.root, from.file(AssetKind::chunk, held->second)),
                      row && owner.empty() ? *row : record_for(row, owner));
            keeps_name("chunk " + guid.string(), asset.sha1);
        }
        if (const auto own = own_chunks_.find(guid); own != own_chunks_.end()) carry_listed_chunk(guid, *own->second);
    }
    void carry_listed_chunk(const fb::Guid& guid, const fb::TocChunk& chunk) {
        list_chunk(guid, chunk);
        keeps_name("listed chunk " + guid.string(), stored_hash(chunk));
    }
    // What another shape has under this name has to be the same (BoardShapeMade::added).
    void keeps_name(std::string name, const fb::Sha1& sha1) { added_.emplace(std::move(name), hex_digits(sha1.bytes)); }
    // The hash of a chunk in the variant's own list, which has none: of the bytes as they are stored.
    fb::Sha1 stored_hash(const fb::TocChunk& chunk) const { return sha1_of(store_.read(source_, chunk.location, chunk.offset, chunk.size)); }

    // A mesh the bundle's variation database does not list is not drawn: each copy gets the original's lines.
    void describe_meshes(Change& change) {
        if (change.models.empty()) return;
        const auto& own = change.own->listing.manifest;
        for (std::size_t at = 0; at < own.ebx.size(); ++at) {
            const auto name = ascii_lower(own.ebx[at].name);
            if (!ebx::variation_database_name(name)) continue;
            const auto held = changed_.find(change.bundle);
            const auto* changed = held != changed_.end() && held->second.contains(name) ? &held->second.at(name) : nullptr;
            const auto database = documents_as_.read(changed ? *changed : payload(*change.own, AssetKind::ebx, at));
            auto of_copies = ebx::detail::clone_document(database);
            Rewriter(renames_).contents(of_copies);
            const std::array<const ebx::Document*, 1> copies{&of_copies};
            const auto both = ebx::merge_variation_databases(&database, copies);
            if (!both.left.empty()) throw NoShape(own.ebx[at].name + ": " + both.left.front().why);
            if (!both.added) continue;
            for (const auto& import : both.document.imports) described_.insert(import.fileGuid);
            changed_[change.bundle][name] = documents_as_.write(both.document);
        }
    }

    // What the variant adds of its own (a private mesh, a look, an item) goes along as it is. Where it reads a chunk that
    // is the variant's in place of the game's, or names something that has a copy, it gets the copy.
    void carry_additions() {
        std::set<fb::Guid> of_models, of_additions;
        for (auto& change : changes_) {
            const auto& own = change.own->listing.manifest;
            for (const auto at : change.models)
                for (const auto& chunk : chunks_of(own.resources[at], payload(*change.own, AssetKind::resource, at))) of_models.insert(chunk);
            for (const auto at : change.added_resources) {
                auto asset = own.resources[at];
                auto& bundle = made(change.bundle);
                auto bytes = payload(*change.own, AssetKind::resource, at);
                bool patched{};
                for (const auto& chunk : chunks_of(asset, bytes)) {
                    of_additions.insert(chunk);
                    if (in_place_of_the_games(change, chunk)) {
                        replace_guid(bytes, chunk, copy_chunk(bundle, *change.own, *change.game, chunk, asset.name));
                        patched = true;
                    } else {
                        carry_chunk(bundle, *change.own, chunk, asset.name);
                    }
                }
                keeps_name("resource " + ascii_lower(asset.name), patched ? sha1_of(bytes) : asset.sha1);
                if (patched) add_resource(bundle, std::move(asset), bytes);
                else if (bundle.added.insert("resource " + ascii_lower(asset.name)).second) {
                    bundle.manifest.resources.push_back(std::move(asset));
                    bundle.resources.push_back(copied(change.own->root, change.own->file(AssetKind::resource, at)));
                }
            }
            for (const auto at : change.added_documents) {
                auto& bundle = made(change.bundle);
                const auto called = "document " + ascii_lower(own.ebx[at].name);
                const auto listed = change.listed.find(at);
                const auto* document = listed == change.listed.end() ? nullptr : &documents_.at(listed->second).document;
                if (document && std::ranges::any_of(document->imports, [&](const auto& import) { return renames_.files.contains(import.fileGuid); })) {
                    auto changed = ebx::detail::clone_document(*document);
                    Rewriter(renames_).contents(changed);
                    const auto bytes = documents_as_.write(changed);
                    add_document(bundle, own.ebx[at].name, bytes);
                    keeps_name(called, sha1_of(bytes));
                } else {
                    keeps_name(called, own.ebx[at].sha1);
                    if (!bundle.added.insert(called).second) continue;
                    bundle.manifest.ebx.push_back(own.ebx[at]);
                    bundle.documents.push_back(copied(change.own->root, change.own->file(AssetKind::ebx, at)));
                }
            }
        }
        // Chunks that nothing read here names are taken along; one in place of the game's cannot be.
        for (auto& change : changes_) {
            const auto& own = change.own->listing.manifest;
            for (const auto at : change.added_chunks)
                if (!of_models.contains(own.chunks[at].guid) && !of_additions.contains(own.chunks[at].guid))
                    carry_chunk(made(change.bundle), *change.own, own.chunks[at].guid);
            for (const auto& [guid, at] : change.own->chunks) {
                const auto held = change.game->chunks.find(guid);
                if (held != change.game->chunks.end() && change.game->listing.manifest.chunks[held->second].sha1 != own.chunks[at].sha1 &&
                    !of_models.contains(guid) && !of_additions.contains(guid))
                    throw NoShape("it changes the game's chunk " + guid.string());
            }
        }
        for (const auto& [guid, chunk] : own_chunks_) {
            if (of_models.contains(guid) || of_additions.contains(guid)) continue;
            if (game_chunks_.contains(guid)) throw NoShape("it changes the game's chunk " + guid.string());
            carry_listed_chunk(guid, *chunk);
        }
    }
    bool in_place_of_the_games(const Change& change, const fb::Guid& chunk) const {
        const auto own = change.own->chunks.find(chunk), shipped = change.game->chunks.find(chunk);
        if (own != change.own->chunks.end() && shipped != change.game->chunks.end() &&
            change.own->listing.manifest.chunks[own->second].sha1 != change.game->listing.manifest.chunks[shipped->second].sha1) return true;
        return own_chunks_.contains(chunk) && game_chunks_.contains(chunk);
    }

    // ---- The item ----
    // A board has a shape by wearing an item in its grip cutout's slot: the plain cutout's, with a texture of its own
    // name. That name is what the board script sees, and the texture is the plain one's own copy, so where nothing asks
    // for the shape the item is a plain grip.
    void make_item() {
        const std::string key(shared_bundle);
        auto& shared = game_side(key);
        const auto held = std::ranges::find_if(shared.documents, [](const auto& entry) { return leaf_of(entry.first) == plain_cutout; });
        if (held == shared.documents.end()) throw NoShape("the game's plain grip cutout is not where it was");
        const auto item = documents_as_.read(payload(shared, AssetKind::ebx, held->second));
        const auto& cutout = cutout_of(item);

        Renames plain;
        const auto path = ascii_lower(cutout.path);
        auto& holder = game_side(bundle_of(cutout));
        const auto place = holder.documents.find(path);
        if (place == holder.documents.end()) throw NoShape(cutout.path + " is not in its bundle");
        const auto texture = documents_as_.read(payload(holder, AssetKind::ebx, place->second));
        const auto texture_name = std::string(board_shape_folder) + board_shape_cutout(identities_->id());
        const auto item_name = folder_of(held->first) + board_shape_item(identities_->id());
        plain.add(texture, *identities_);
        plain.add(path, texture_name);
        plain.add(item, *identities_);
        plain.add(held->first, item_name);

        auto& bundle = made(ascii_lower(holder.name));
        const auto ids = resources_of(texture);
        bool copied_pixels{};
        const auto& listed = holder.listing.manifest.resources;
        for (std::size_t at = 0; at < listed.size(); ++at) {
            auto asset = listed[at];
            if (asset.resourceType != fb::texture_resource_type || (ascii_lower(asset.name) != path && !ids.contains(asset.resourceId))) continue;
            auto bytes = payload(holder, AssetKind::resource, at);
            asset.name = texture_name;
            const auto fresh = identities_->resource(asset.resourceId);
            plain.resources.emplace(asset.resourceId, fresh);
            asset.resourceId = fresh;
            for (const auto& chunk : chunks_of(asset, bytes)) replace_guid(bytes, chunk, copy_chunk(bundle, holder, holder, chunk, texture_name));
            add_resource(bundle, std::move(asset), bytes);
            copied_pixels = true;
            break;
        }
        if (!copied_pixels) throw NoShape(cutout.path + " has no texture in its bundle");
        auto texture_copy = ebx::detail::clone_document(texture);
        Rewriter(plain).copy(texture_copy);
        add_document(bundle, texture_name, documents_as_.write(texture_copy));
        rows_.push_back({texture_name, cutout.path});

        auto worn = ebx::detail::clone_document(item);
        Rewriter(plain).copy(worn);
        expect_new_hash(item, worn, "HashedAssetKey", held->first);
        if (!worn.root()) throw NoShape("the game's plain grip cutout has no object to list");
        add_document(made(key), item_name, documents_as_.write(worn));
        list_item(shared, item.fileGuid, {worn.fileGuid, worn.root()->instanceGuid});
    }
    // The texture an item names: by its whole name or the last part of it, as the table of presets has it.
    const fb::bundle_ref::Preset& cutout_of(const ebx::Document& item) const {
        const fb::bundle_ref::Preset* found{};
        each_value_of(item, [&](const ebx::Value& value) {
            const auto* text = std::get_if<std::string>(&value.data);
            if (found || !text || text->empty()) return;
            const auto name = ascii_lower(*text);
            if (const auto preset = presets_.find(name); preset != presets_.end()) found = &preset->second;
            else if (name.find('/') == std::string::npos) {
                const auto by_leaf = std::ranges::find_if(presets_, [&](const auto& entry) { return leaf_of(entry.first) == name; });
                if (by_leaf != presets_.end()) found = &by_leaf->second;
            }
        });
        if (!found) throw NoShape("the texture of the game's plain grip cutout is in no table");
        return *found;
    }
    // The name the superbundle has for a preset's bundle.
    std::string bundle_of(const fb::bundle_ref::Preset& preset) const {
        const auto named = ascii_lower(preset.bundle), path = ascii_lower(preset.path);
        for (const auto& name : {named, "win32/" + named, "win32/" + path + "_cas_main_bundlereftable"})
            if (!name.empty() && game_bundles_.contains(name)) return name;
        throw NoShape("the bundle of " + preset.path + " is not in the game's items");
    }
    // The game only knows an item one of its lists names: the shape's goes where the plain cutout is.
    void list_item(const Side& shared, const fb::Guid& like, const ebx::ImportReference& item) {
        std::vector<std::string> lists;
        for (const auto& [name, place] : shared.documents)
            if (item_list_name(name)) lists.insert(name == main_item_list ? lists.begin() : lists.end(), name);
        for (const auto& name : lists) {
            auto& changed = changed_[shared_key()];
            const auto held = changed.find(name);
            auto list = documents_as_.read(held != changed.end() ? held->second : payload(shared, AssetKind::ebx, shared.documents.at(name)));
            if (!append(list, like, item)) continue;
            changed[name] = documents_as_.write(list);
            return;
        }
        throw NoShape("no item list of the game's has its plain grip cutout");
    }
    static bool append(ebx::Document& list, const fb::Guid& like, const ebx::ImportReference& item) {
        if (list.instances.empty() || !list.instances.front().object) return false;
        for (auto& field : list.instances.front().object->fields) {
            auto* entries = std::get_if<ebx::Value::Array>(&field.value.data);
            if (!entries || std::ranges::none_of(*entries, [&](const ebx::Value& entry) {
                    const auto* pointer = std::get_if<ebx::PointerReference>(&entry.data);
                    return pointer && pointer->kind == ebx::PointerKind::external && pointer->index >= 0 &&
                           static_cast<std::size_t>(pointer->index) < list.imports.size() &&
                           list.imports[static_cast<std::size_t>(pointer->index)].fileGuid == like;
                })) continue;
            ebx::Value entry;
            entry.data = ebx::PointerReference{ebx::PointerKind::external, static_cast<std::int32_t>(list.imports.size())};
            list.imports.push_back(item);
            entries->push_back(std::move(entry));
            return true;
        }
        return false;
    }
    static std::string shared_key() { return std::string(shared_bundle); }

    // ---- Writing ----
    Made& made(const std::string& key) {
        if (const auto held = made_.find(key); held != made_.end()) return held->second;
        const auto& game = game_side(key);
        const auto& manifest = game.listing.manifest;
        Made fresh;
        fresh.name = game.name;
        fresh.load_flag = game.load_flag;
        fresh.game = &game;
        fresh.manifest = manifest;
        for (std::size_t at = 0; at < manifest.ebx.size(); ++at) fresh.documents.push_back(game.file(AssetKind::ebx, at));
        for (std::size_t at = 0; at < manifest.resources.size(); ++at) fresh.resources.push_back(game.file(AssetKind::resource, at));
        for (std::size_t at = 0; at < manifest.chunks.size(); ++at) fresh.chunks.push_back(game.file(AssetKind::chunk, at));
        return made_.emplace(key, std::move(fresh)).first->second;
    }
    // A payload of the variant's, as it is stored; one of the game's stays where it is.
    fb::BundleFileInfo copied(const fs::path& root, const fb::BundleFileInfo& file) {
        if (!file.location.patch) return file;
        const std::tuple key(file.location.installChunk, file.location.archive, file.offset, file.size);
        if (const auto held = copied_.find(key); held != copied_.end()) return held->second;
        const auto fresh = store_.write(file.location.installChunk, first_archive, store_.read(root, file.location, file.offset, file.size));
        return copied_.emplace(key, fresh).first->second;
    }
    fb::BundleFileInfo stored(const Bytes& bytes, const fb::Sha1& sha1) {
        if (const auto held = stored_.find(sha1); held != stored_.end()) return held->second;
        if (!install_chunk_) throw NoShape("it has no archive of its own");
        const auto fresh = store_.write(*install_chunk_, first_archive, fb::encode_cas(bytes, {.compression = fb::CasCompression::raw}));
        return stored_.emplace(sha1, fresh).first->second;
    }
    void add_document(Made& bundle, const std::string& name, const Bytes& bytes) {
        if (!bundle.added.insert("document " + ascii_lower(name)).second) return;
        fb::BundleAsset asset;
        asset.kind = AssetKind::ebx;
        asset.name = name;
        asset.sha1 = sha1_of(bytes);
        asset.originalSize = bytes.size();
        bundle.documents.push_back(stored(bytes, asset.sha1));
        bundle.manifest.ebx.push_back(std::move(asset));
    }
    void add_resource(Made& bundle, fb::BundleAsset asset, const Bytes& bytes) {
        if (!bundle.added.insert("resource " + ascii_lower(asset.name)).second) return;
        asset.sha1 = sha1_of(bytes);
        asset.originalSize = bytes.size();
        bundle.resources.push_back(stored(bytes, asset.sha1));
        bundle.manifest.resources.push_back(std::move(asset));
    }
    void add_chunk(Made& bundle, fb::BundleAsset asset, const fb::BundleFileInfo& file, native_db::Node record) {
        if (!bundle.added.insert("chunk " + asset.guid.string()).second) return;
        if (!bundle.list) {
            const auto& list = bundle.game->listing.manifest.chunkMetadata;
            if (list.empty()) {
                bundle.list.emplace();
                bundle.list->type = 1;
                bundle.list->named = true;
                bundle.list->name = "chunkMeta";
                bundle.list->terminated = true;
            } else {
                bundle.list = read_records(list);
            }
            auto held = std::exchange(bundle.list->children, {});
            if (held.size() != bundle.manifest.chunks.size())
                throw NoShape("the game's list of the chunks in " + bundle.name + " has not one record for each");
            bundle.records.resize(held.size());
            const auto order = by_guid(bundle.manifest.chunks);
            for (std::size_t at = 0; at < order.size(); ++at) bundle.records[order[at]] = std::move(held[at]);
        }
        bundle.records.push_back(std::move(record));
        bundle.manifest.chunks.push_back(std::move(asset));
        bundle.chunks.push_back(file);
    }
    // The game finds a chunk's record by the place of its guid among the others', and the merge reads the one a mod's bundle
    // has where it lists the chunk: with the chunks listed in that order too, both find the same. What no other mod has goes
    // into the game as it is written here, and a model whose record is another's is never streamed in.
    static void order_chunks(Made& bundle) {
        std::vector<fb::BundleAsset> chunks;
        std::vector<fb::BundleFileInfo> files;
        for (const auto at : by_guid(bundle.manifest.chunks)) {
            chunks.push_back(std::move(bundle.manifest.chunks[at]));
            files.push_back(bundle.chunks[at]);
            bundle.list->children.push_back(std::move(bundle.records[at]));
        }
        bundle.manifest.chunks = std::move(chunks);
        bundle.chunks = std::move(files);
        const auto list = native_db::write(*bundle.list);
        const auto bytes = std::as_bytes(std::span(list));
        bundle.manifest.chunkMetadata.assign(bytes.begin(), bytes.end());
    }
    // A chunk of the superbundle's own list: a mesh's finest level and a texture's large ones are only there.
    void list_chunk(const fb::Guid& guid, const fb::TocChunk& chunk) {
        if (listed_chunks_.contains(guid)) return;
        const auto file = copied(source_, {chunk.location, chunk.offset, chunk.size});
        listed_chunks_.emplace(guid, fb::TocChunk{guid, file.location, file.offset, file.size, false});
    }

    void write() {
        for (const auto& [key, documents] : changed_)
            for (const auto& [name, bytes] : documents) {
                auto& bundle = made(key);
                const auto at = bundle.game->documents.at(name);
                bundle.manifest.ebx[at].sha1 = sha1_of(bytes);
                bundle.manifest.ebx[at].originalSize = bytes.size();
                bundle.documents[at] = stored(bytes, bundle.manifest.ebx[at].sha1);
            }
        const auto table = fb::bundle_ref::add({table_, table_meta_}, rows_);
        // (The board script asks for a copy by the last part of its name.)
        if (!table.shadowed.empty()) throw NoShape("the game already has something called " + leaf_of(table.shadowed.front().path));
        {
            auto& bundle = made(shared_key());
            const auto at = bundle.game->resources.at(std::string(preset_table));
            auto& asset = bundle.manifest.resources[at];
            asset.sha1 = sha1_of(table.resource);
            asset.originalSize = table.resource.size();
            asset.resourceMeta = table.resourceMeta;
            bundle.resources[at] = stored(table.resource, asset.sha1);
        }
        std::vector<fb::TocBundle> bundles;
        for (auto& [key, bundle] : made_) {
            if (bundle.list) order_chunks(bundle);
            std::vector<fb::BundleFileInfo> files{store_.write(*install_chunk_, first_archive, fb::write_binary_bundle(bundle.manifest))};
            for (const auto* part : {&bundle.documents, &bundle.resources, &bundle.chunks}) files.insert(files.end(), part->begin(), part->end());
            bundles.push_back({bundle.name, fb::write_bundle_region(files), bundle.load_flag});
        }
        std::vector<fb::TocChunk> chunks;
        for (const auto& [guid, chunk] : listed_chunks_) chunks.push_back(chunk);
        store_.finish();
        write_file(target_ / L"Win32" / L"items.toc", fb::write_patch_toc(bundles, chunks));
        write_file(target_ / L"layout.toc", read_file(source_ / L"layout.toc"));
    }

    // Reads back what was written the way the merge and the game will.
    void check() {
        const auto toc = fb::read_toc(read_file(target_ / L"Win32" / L"items.toc"));
        fb::verify_toc(toc);
        const CasStore store(base_, target_, layout_.root);
        std::map<fb::Guid, const fb::TocChunk*> listed;
        for (const auto& chunk : toc.chunks) listed.emplace(chunk.guid, &chunk);
        for (const auto& bundle : toc.bundles) {
            const auto listing = list_bundle(store, target_, base_, bundle, game_);
            if (!listing) throw std::runtime_error("what was made of " + bundle.name + " cannot be read back");
            const auto& manifest = listing->manifest;
            const auto own = [&](std::size_t place) { return listing->files.at(listing->first + place).location.patch; };
            const auto bytes_at = [&](std::size_t place) { return read_asset(store, target_, base_, *listing, place, game_); };
            for (std::size_t at = 0; at < manifest.ebx.size(); ++at)
                if (own(at)) (void)documents_as_.read(bytes_at(at));
            std::map<fb::Guid, std::uint64_t> owners;              // whose each chunk is, by the record at its guid's place
            if (made_.at(ascii_lower(bundle.name)).list) {
                const auto records = read_records(manifest.chunkMetadata);
                const auto order = by_guid(manifest.chunks);
                if (records.children.size() != order.size()) throw NoShape("what was made of " + bundle.name + " has not one record for each chunk");
                for (std::size_t at = 0; at < order.size(); ++at) owners.emplace(manifest.chunks[order[at]].guid, owner_in(records.children[at]));
            }
            for (std::size_t at = 0; at < manifest.resources.size(); ++at) {
                const auto place = manifest.ebx.size() + at;
                const auto& asset = manifest.resources[at];
                if (!own(place) || (asset.resourceType != mesh_set_type && asset.resourceType != fb::texture_resource_type)) continue;
                const auto mesh = bytes_at(place);
                for (const auto& chunk : chunks_of(asset, mesh))
                    if (const auto held = owners.find(chunk); asset.name.starts_with(board_shape_folder) && held != owners.end() && held->second != owner_hash(asset.name))
                        throw NoShape("the record of a chunk of " + asset.name + " is not where the game looks for it");
                if (asset.resourceType != mesh_set_type) continue;
                std::size_t lods = 1;
                for (std::size_t lod = 0; lod < lods; ++lod) {
                    const auto guid = fb::any_mesh_lod_geometry(mesh, lod, &lods).chunk;
                    if (guid == fb::Guid{}) continue;
                    Bytes geometry;
                    if (const auto chunk = listed.find(guid); chunk != listed.end())
                        geometry = fb::decode_cas(store.read(chunk->second->location.patch ? target_ : base_, chunk->second->location,
                                                             chunk->second->offset, chunk->second->size), {game_});
                    else
                        for (std::size_t chunk_at = 0; chunk_at < manifest.chunks.size() && geometry.empty(); ++chunk_at)
                            if (manifest.chunks[chunk_at].guid == guid) geometry = bytes_at(manifest.ebx.size() + manifest.resources.size() + chunk_at);
                    if (geometry.empty()) throw NoShape(manifest.resources[at].name + " has no geometry for level of detail " + std::to_string(lod));
                    if (const auto problems = fb::check_mesh_lod(mesh, lod, geometry); !problems.empty())
                        notes_.push_back(manifest.resources[at].name + ", level of detail " + std::to_string(lod) + ": " + problems.front());
                }
            }
        }
    }

    const DocumentCodec& documents_as_;
    fs::path game_, base_, source_, target_;
    vfs::Layout layout_;
    CasStore store_;
    std::optional<std::uint32_t> install_chunk_;
    fb::TocDocument own_toc_, game_toc_;
    std::map<std::string, const fb::TocBundle*, std::less<>> game_bundles_;
    std::map<fb::Guid, const fb::TocChunk*> game_chunks_, own_chunks_;
    std::map<std::string, std::unique_ptr<Side>> game_sides_;
    std::vector<Change> changes_;
    std::map<std::string, std::map<std::string, Bytes>> changed_;          // by bundle and name: documents of the game's with more lines
    Bytes table_, table_meta_;
    std::map<std::string, fb::bundle_ref::Preset, std::less<>> presets_;   // by lower-case path
    std::optional<Identities> identities_;
    std::map<fb::Guid, Known> documents_;
    std::set<fb::Guid> copies_, meshes_, described_;                       // the documents copied, those of them that are meshes, and what the databases list
    std::set<std::string> models_;                                         // the resources copied
    Renames renames_;
    std::vector<fb::bundle_ref::Addition> rows_;
    std::map<fb::Guid, Bytes> copied_documents_;
    std::map<std::string, Made> made_;
    std::map<fb::Guid, fb::TocChunk> listed_chunks_;
    std::map<std::tuple<std::uint32_t, std::uint16_t, std::uint32_t, std::uint32_t>, fb::BundleFileInfo> copied_;
    std::map<fb::Sha1, fb::BundleFileInfo> stored_;
    std::map<std::string, std::string> added_;                             // what it adds under names of its own (BoardShapeMade::added)
    std::vector<std::string> notes_;
};

} // namespace

BoardShapeMade run_shape_maker(const fs::path& data_root, const fs::path& source, const fs::path& target, const DocumentCodec& documents) {
    return Maker(data_root, source, target, documents).make();
}
const DocumentCodec& shape_documents() noexcept {
    static constexpr DocumentCodec codec{ebx::read_document, write_repaired};
    return codec;
}

} // namespace dingosdk::mods::detail

namespace dingosdk::mods {

const DocumentCodec& game_documents() noexcept { return detail::shape_documents(); }

BoardShapeMade make_board_shape(const std::filesystem::path& data_root, const std::filesystem::path& source, const std::filesystem::path& target,
                                const DocumentCodec& documents) {
    return detail::run_shape_maker(data_root, source, target, documents);
}

std::string hex_digits(std::span<const std::byte> bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (const auto byte : bytes) {
        text += digits[std::to_integer<unsigned>(byte) >> 4U];
        text += digits[std::to_integer<unsigned>(byte) & 15U];
    }
    return text;
}

} // namespace dingosdk::mods
