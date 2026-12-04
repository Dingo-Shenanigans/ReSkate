// The document merge, on documents made in memory, so it needs no game files.
//
// Several mods each ship their own copy of one of the game's assets. merge_documents puts the
// copies together over the game's: what each added, and what each changed in place. The cases:
//   * values two edits changed in place both arrive, and one both changed is the later edit's;
//   * an edit that also changed something that cannot be taken (a reference pointed elsewhere, a
//     list on the root that shrank) has none of its values taken, and the summary names it, unless
//     that change is in an instance no other edit changed (exported, or internal and lined up with
//     the game's): then the instance is taken whole, and what it points at that the edit added
//     is the same instance the rest of the edit's changes brought across;
//   * a list deeper in the document that edits resized has each edit's entries put in and taken
//     out where they stand among the base's, and what entries both have is compared as values;
//     an entry pointed elsewhere is the game's taken out and the edit's put in, and where an
//     edit put in more entries than it took out, a game entry it changed in place is still that;
//   * the numbers and texts inside a boxed value are read field by field, and the ones two
//     edits changed both arrive; an instance carried from an edit brings its boxed value;
//   * a boxed value the reader read through its type merges like any other value when the leaves
//     cannot be lined up: a change inside it comes across, a list inside it is lined up, an added
//     instance brings a box that points at something, and a box changed so is written afresh;
//   * an exported instance is found by its guid wherever the edit keeps it, and internal
//     instances that do not line up are reported as not looked at;
//   * a reference two edits both append is listed once, and one edit's own repeat is left alone;
//   * drop_root_references takes entries out of the root's lists with the imports they used.
#include "Engine/Resource/ebx_boxed.h"
#include "Engine/Resource/ebx_carry.h"
#include "Engine/Resource/ebx_merge.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace ebx = dingosdk::frostbite::ebx;
using dingosdk::frostbite::Guid;

namespace {
int failures = 0;
void expect(bool ok, const std::string& what) {
    if (ok) return;
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
}

Guid guid(std::uint8_t seed) {
    Guid value;
    value.bytes.fill(static_cast<std::byte>(seed));
    return value;
}

template <typename Type> ebx::Value value_of(Type data) {
    ebx::Value value;
    value.data = std::move(data);
    return value;
}
ebx::Value number(std::int64_t value) { return value_of(value); }
ebx::Value real(double value) { return value_of(value); }
ebx::Value text(std::string value) { return value_of(std::move(value)); }
// A reference to another document, by the place of its import, and one to an instance of this one.
ebx::Value outside(std::int32_t import) { return value_of(ebx::PointerReference{ebx::PointerKind::external, import}); }
ebx::Value inside(std::int32_t instance) { return value_of(ebx::PointerReference{ebx::PointerKind::internal, instance}); }
ebx::Value list(ebx::Value::Array entries) { return value_of(std::move(entries)); }

std::shared_ptr<ebx::Object> object(std::int32_t type, std::vector<std::pair<std::string, ebx::Value>> fields) {
    auto result = std::make_shared<ebx::Object>();
    result->descriptor = type;
    for (auto& [name, value] : fields) result->fields.push_back({result->fields.size(), std::move(name), std::move(value)});
    return result;
}
ebx::InstanceRecord instance(std::int32_t type, std::shared_ptr<ebx::Object> fields, const Guid* exported = nullptr) {
    ebx::InstanceRecord record;
    record.descriptor = type;
    record.exported = exported != nullptr;
    if (exported) record.instanceGuid = *exported;
    record.object = std::move(fields);
    return record;
}

constexpr std::int32_t list_type = 0, entry_type = 1, detail_type = 2;
const Guid entry_guid = guid(0xA1);

// The game's asset: a root with plain values, a list of two other documents and a nested
// structure; an exported instance the root points at; and an internal one that one points at.
ebx::Document game() {
    ebx::Document document;
    document.fileGuid = guid(1);
    document.rootType = "ListAsset";
    document.types.resize(3);
    document.types[list_type].name = "ListAsset";
    document.types[entry_type].name = "Entry";
    document.types[detail_type].name = "Detail";
    document.imports = {{guid(0x10), guid(0xC0)}, {guid(0x11), guid(0xC0)}};
    document.instances.push_back(instance(list_type, object(list_type, {
        {"Volume", number(5)}, {"Gain", real(1.0)}, {"Title", text("game")},
        {"Items", list({outside(0), outside(1)})}, {"First", inside(1)},
        {"Tuning", value_of(object(detail_type, {{"Weights", list({number(1), number(2)})}, {"Scale", real(2.0)}}))}})));
    document.instances.push_back(instance(entry_type, object(entry_type, {{"Cost", number(10)}, {"Detail", inside(2)}}), &entry_guid));
    document.instances.push_back(instance(detail_type, object(detail_type, {{"Depth", number(3)}})));
    return document;
}
ebx::Document copy(const ebx::Document& document) { return ebx::detail::clone_document(document); }

ebx::Value& field(ebx::Object& from, std::string_view name) {
    for (auto& entry : from.fields)
        if (entry.name == name) return entry.value;
    throw std::runtime_error("no field " + std::string(name));
}
ebx::Value& field(ebx::Document& document, std::size_t at, std::string_view name) { return field(*document.instances.at(at).object, name); }
template <typename Type> const Type& read(const ebx::Document& document, std::size_t at, std::string_view name) {
    return std::get<Type>(field(*document.instances.at(at).object, name).data);
}
ebx::Object& tuning(ebx::Document& document) { return *std::get<std::shared_ptr<ebx::Object>>(field(document, 0, "Tuning").data); }
ebx::Value::Array& items(ebx::Document& document) { return std::get<ebx::Value::Array>(field(document, 0, "Items").data); }
// The documents a list names, in order.
std::vector<Guid> named(const ebx::Document& document) {
    std::vector<Guid> result;
    for (const auto& entry : std::get<ebx::Value::Array>(field(*document.instances.front().object, "Items").data))
        result.push_back(document.imports.at(static_cast<std::size_t>(std::get<ebx::PointerReference>(entry.data).index)).fileGuid);
    return result;
}
void append(ebx::Document& document, const Guid& target) {
    document.imports.push_back({target, guid(0xC0)});
    items(document).push_back(outside(static_cast<std::int32_t>(document.imports.size() - 1)));
}
// Where the exported instance with this guid is.
std::size_t find(const ebx::Document& document, const Guid& wanted) {
    for (std::size_t index = 0; index < document.instances.size(); ++index)
        if (document.instances[index].exported && document.instances[index].instanceGuid == wanted) return index;
    throw std::runtime_error("no such exported instance");
}

ebx::Document merge(const ebx::Document& base, std::initializer_list<const ebx::Document*> edits, ebx::MergeSummary& summary) {
    const std::vector<const ebx::Document*> documents(edits);
    return ebx::merge_documents(base, documents, &summary);
}

void values_from_every_edit() {
    const auto base = game();
    auto first = copy(base), second = copy(base);
    field(first, 0, "Volume") = number(9);
    field(first, 0, "Title") = text("first");
    field(second, 0, "Gain") = real(0.5);
    field(tuning(second), "Scale") = real(4.0);
    std::get<ebx::Value::Array>(field(tuning(second), "Weights").data)[1] = number(7);
    field(second, 1, "Cost") = number(20);
    field(second, 2, "Depth") = number(8);
    ebx::MergeSummary summary;
    auto merged = merge(base, {&first, &second}, summary);
    expect(read<std::int64_t>(merged, 0, "Volume") == 9 && read<std::string>(merged, 0, "Title") == "first",
           "values: the first edit's values are in the result");
    expect(read<double>(merged, 0, "Gain") == 0.5 && std::get<double>(field(tuning(merged), "Scale").data) == 4.0 &&
           std::get<std::int64_t>(std::get<ebx::Value::Array>(field(tuning(merged), "Weights").data)[1].data) == 7,
           "values: the second edit's values are in the result, the nested ones too");
    expect(read<std::int64_t>(merged, 1, "Cost") == 20 && read<std::int64_t>(merged, 2, "Depth") == 8,
           "values: values in an exported and in an internal instance are in the result");
    expect(summary.values == 7 && summary.contested == 0 && summary.exact() && !summary.instances && !summary.arrayEntries,
           "values: seven values taken, none disagreed, nothing added (" + std::to_string(summary.values) + " taken)");
    expect(named(merged) == named(base) && merged.instances.size() == base.instances.size(), "values: nothing else moved");
}

void one_value_from_two_edits(bool same) {
    const std::string label = same ? "same value twice" : "contested value";
    const auto base = game();
    auto lower = copy(base), higher = copy(base);
    field(lower, 0, "Volume") = number(9);
    field(higher, 0, "Volume") = number(same ? 9 : 11);
    ebx::MergeSummary summary;
    const auto merged = merge(base, {&lower, &higher}, summary);
    expect(read<std::int64_t>(merged, 0, "Volume") == (same ? 9 : 11), label + ": the later edit's value is the one kept");
    expect(summary.values == 2 && summary.contested == (same ? 0u : 1u) && summary.exact(),
           label + ": " + (same ? "no" : "one") + " disagreement is counted");
}

// What cannot be taken: the edit that made such a change keeps all its values out, so the result
// never has half of what a mod did to the game's own content.
void a_change_that_cannot_be_taken(int kind) {
    static constexpr std::array labels{"retargeted reference", "shorter root list", "instance gone"};
    const std::string label = labels[static_cast<std::size_t>(kind)];
    const auto base = game();
    auto reshaped = copy(base), plain = copy(base);
    field(reshaped, 0, "Volume") = number(9);
    if (kind == 0) items(reshaped)[0] = outside(1);
    else if (kind == 1) items(reshaped).pop_back();
    else {
        // The exported instance is not in the edit: the root points at the internal one instead.
        reshaped.instances.erase(reshaped.instances.begin() + 1);
        field(reshaped, 0, "First") = inside(1);
    }
    field(plain, 0, "Title") = text("plain");
    ebx::MergeSummary summary;
    const auto merged = merge(base, {&reshaped, &plain}, summary);
    expect(read<std::int64_t>(merged, 0, "Volume") == 5, label + ": none of that edit's values are taken");
    expect(read<std::string>(merged, 0, "Title") == "plain", label + ": the other edit's value is");
    expect(summary.uncarried == std::vector<std::size_t>{0} && !summary.exact() && summary.values == 1,
           label + ": the summary names the edit");
    expect(named(merged) == named(base), label + ": the game's list is as it was");
}

// A change that cannot be combined, made to an exported instance no other edit changed, is taken
// with the whole instance: nothing of another edit's is lost by it. When another edit changed that
// instance too, the edit's changes are all kept out, as above.
void an_instance_only_one_edit_reshaped(bool alsoChangedElsewhere) {
    const std::string label = alsoChangedElsewhere ? "reshaped and contested" : "reshaped alone";
    const auto base = game();
    auto reshaped = copy(base), plain = copy(base);
    field(reshaped, 0, "Volume") = number(9);
    // The game's entry now points at an instance the edit added, not at the game's detail.
    const auto added = guid(0xD0);
    reshaped.instances.push_back(instance(detail_type, object(detail_type, {{"Depth", number(6)}}), &added));
    field(reshaped, 1, "Detail") = inside(static_cast<std::int32_t>(reshaped.instances.size() - 1));
    field(plain, 0, "Title") = text("plain");
    if (alsoChangedElsewhere) field(plain, 1, "Cost") = number(11);
    ebx::MergeSummary summary;
    auto merged = merge(base, {&reshaped, &plain}, summary);
    const auto entry = find(merged, entry_guid);
    expect(read<std::string>(merged, 0, "Title") == "plain", label + ": the other edit's value is in");
    if (!alsoChangedElsewhere) {
        const auto detail = read<ebx::PointerReference>(merged, entry, "Detail");
        expect(detail.kind == ebx::PointerKind::internal && static_cast<std::size_t>(detail.index) == find(merged, added),
               label + ": the entry is the edit's, pointing at the instance it added");
        expect(read<std::int64_t>(merged, find(merged, added), "Depth") == 6, label + ": the added instance came across");
        expect(read<std::int64_t>(merged, 0, "Volume") == 9, label + ": the edit's other values are taken");
        expect(summary.taken == 1 && summary.exact() && summary.changed(), label + ": one instance taken whole, nothing left out");
    } else {
        expect(read<std::int64_t>(merged, 0, "Volume") == 5 && read<std::int64_t>(merged, entry, "Cost") == 11,
               label + ": none of the reshaping edit's values are taken, the other edit's are");
        const auto detail = read<ebx::PointerReference>(merged, entry, "Detail");
        expect(detail.kind == ebx::PointerKind::internal && !merged.instances.at(static_cast<std::size_t>(detail.index)).exported,
               label + ": the entry still points at the game's detail");
        expect(summary.taken == 0 && summary.uncarried == std::vector<std::size_t>{0}, label + ": the summary names the edit");
    }
}

// The same for an internal instance, found by its place among the internal ones: a prefab's entities
// carry no guid, and a mod that points one of them at its own script reshapes it that way.
void an_internal_instance_only_one_edit_reshaped(bool alsoChangedElsewhere) {
    const std::string label = alsoChangedElsewhere ? "internal reshaped and contested" : "internal reshaped alone";
    auto base = game();
    base.instances[2].object->fields.push_back({1, "Script", outside(0)});
    auto reshaped = copy(base), plain = copy(base);
    field(reshaped, 2, "Script") = outside(1);
    field(reshaped, 2, "Depth") = number(8);
    field(plain, 0, "Title") = text("plain");
    if (alsoChangedElsewhere) field(plain, 2, "Depth") = number(4);
    ebx::MergeSummary summary;
    auto merged = merge(base, {&reshaped, &plain}, summary);
    expect(read<std::string>(merged, 0, "Title") == "plain", label + ": the other edit's value is in");
    const auto script = read<ebx::PointerReference>(merged, 2, "Script");
    const auto& named = merged.imports.at(static_cast<std::size_t>(script.index)).fileGuid;
    if (!alsoChangedElsewhere) {
        expect(named == guid(0x11) && read<std::int64_t>(merged, 2, "Depth") == 8, label + ": the instance is the edit's");
        expect(summary.taken == 1 && summary.exact(), label + ": one instance taken whole, nothing left out");
    } else {
        expect(named == guid(0x10) && read<std::int64_t>(merged, 2, "Depth") == 4,
               label + ": none of the reshaping edit's changes are taken, the other edit's are");
        expect(summary.taken == 0 && summary.uncarried == std::vector<std::size_t>{0}, label + ": the summary names the edit");
    }
}

// The instance an earlier edit took whole no longer looks like the base's in the result. A later
// edit that left it alone still has its own changes taken.
void a_later_edit_beside_an_instance_taken_whole() {
    const auto base = game();
    auto reshaped = copy(base), later = copy(base);
    field(reshaped, 1, "Detail") = value_of(ebx::PointerReference{});
    field(*reshaped.instances[1].object, "Cost") = number(12);
    reshaped.instances[1].object->fields.push_back({2, "Extra", number(1)});   // a field the base's lacks
    field(later, 0, "Volume") = number(7);
    ebx::MergeSummary summary;
    auto merged = merge(base, {&reshaped, &later}, summary);
    const auto entry = find(merged, entry_guid);
    expect(read<std::int64_t>(merged, entry, "Cost") == 12 && read<std::int64_t>(merged, 0, "Volume") == 7,
           "beside a taken instance: both edits' changes are in");
    expect(summary.taken == 1 && summary.exact(), "beside a taken instance: nothing left out");
}

// One internal instance an edit added, listed on the root and pointed at by an instance the edit
// reshaped: the list entry carries it, the instance taken whole finds that copy, and the result
// has it once, as the edit did.
void an_added_instance_shared_with_an_instance_taken_whole() {
    auto base = game();
    base.instances.pop_back();   // no internal instances in the game's
    field(base, 1, "Detail") = value_of(ebx::PointerReference{});
    auto reshaped = copy(base), plain = copy(base);
    reshaped.instances.push_back(instance(detail_type, object(detail_type, {{"Depth", number(6)}})));
    const auto added = static_cast<std::int32_t>(reshaped.instances.size() - 1);
    items(reshaped).push_back(inside(added));
    field(reshaped, 1, "Detail") = inside(added);
    field(plain, 0, "Title") = text("plain");
    ebx::MergeSummary summary;
    auto merged = merge(base, {&reshaped, &plain}, summary);
    std::size_t internal{};
    for (const auto& record : merged.instances) internal += !record.exported && &record != &merged.instances.front();
    const auto listed = std::get<ebx::PointerReference>(items(merged).back().data);
    const auto detail = read<ebx::PointerReference>(merged, find(merged, entry_guid), "Detail");
    expect(internal == 1, "shared added instance: one copy in the result (" + std::to_string(internal) + ")");
    expect(listed.kind == ebx::PointerKind::internal && detail.kind == ebx::PointerKind::internal && listed.index == detail.index,
           "shared added instance: the list entry and the reshaped instance point at the same one");
    expect(read<std::int64_t>(merged, static_cast<std::size_t>(detail.index), "Depth") == 6, "shared added instance: it is the edit's");
    expect(read<std::string>(merged, 0, "Title") == "plain", "shared added instance: the other edit's value is in");
    expect(summary.taken == 1 && summary.instances == 1 && summary.arrayEntries == 1,
           "shared added instance: one instance taken whole, one carried, one entry (" + std::to_string(summary.instances) + " carried)");
}

// An edit that added an exported instance has moved the game's along; they are still found.
void instances_found_by_guid() {
    const auto base = game();
    auto edit = copy(base);
    const auto added = guid(0x05);   // sorts ahead of the game's
    edit.instances.insert(edit.instances.begin() + 1,
                          instance(entry_type, object(entry_type, {{"Cost", number(1)}, {"Detail", value_of(ebx::PointerReference{})}}), &added));
    field(edit, 0, "First") = inside(2);
    field(edit, 2, "Detail") = inside(3);
    field(edit, 2, "Cost") = number(30);
    ebx::MergeSummary summary;
    const auto merged = merge(base, {&edit}, summary);
    expect(summary.uncarried.empty() && summary.unread.empty() && summary.values == 1 && summary.instances == 1,
           "by guid: one value taken and one instance added, nothing left behind");
    expect(read<std::int64_t>(merged, find(merged, entry_guid), "Cost") == 30, "by guid: the game's instance has the edit's value");
    expect(read<std::int64_t>(merged, find(merged, added), "Cost") == 1, "by guid: the added instance came across");
    expect(find(merged, added) < find(merged, entry_guid), "by guid: exported instances are in guid order");
    expect(static_cast<std::size_t>(read<ebx::PointerReference>(merged, 0, "First").index) == find(merged, entry_guid),
           "by guid: the root still points at the game's instance");
}

// An internal instance has no guid. With one more of them in the edit the places say nothing,
// so they are not compared, and the summary says the edit was not looked at in full.
void internal_instances_that_do_not_line_up() {
    const auto base = game();
    auto edit = copy(base);
    edit.instances.push_back(instance(detail_type, object(detail_type, {{"Depth", number(4)}})));
    field(edit, 0, "Volume") = number(9);
    ebx::MergeSummary summary;
    const auto merged = merge(base, {&edit}, summary);
    expect(read<std::int64_t>(merged, 0, "Volume") == 9, "internal: the value on the root is taken");
    expect(summary.uncarried.empty() && summary.unread == std::vector<std::size_t>{0} && !summary.exact(),
           "internal: the edit is reported as not looked at in full");
}

void appended_references() {
    const auto base = game();
    auto first = copy(base), second = copy(base), third = copy(base);
    append(first, guid(0x20));
    append(first, guid(0x21));
    append(second, guid(0x21));   // the first edit's as well
    append(second, guid(0x22));
    append(third, guid(0x23));    // twice in one edit: its author's doing
    append(third, guid(0x23));
    ebx::MergeSummary summary;
    const auto merged = merge(base, {&first, &second, &third}, summary);
    const std::vector<Guid> expected{guid(0x10), guid(0x11), guid(0x20), guid(0x21), guid(0x22), guid(0x23), guid(0x23)};
    expect(named(merged) == expected, "appended: each reference once, in the order of the edits, one edit's own repeat kept (" +
           std::to_string(named(merged).size()) + " entries)");
    expect(summary.arrayEntries == 5 && summary.repeated == 1 && summary.exact(), "appended: five entries taken, one repeat left out");
}

void dropped_references() {
    auto document = game();
    append(document, guid(0x20));
    append(document, guid(0x21));
    const auto gone = ebx::drop_root_references(document, [](const ebx::ImportReference& reference) {
        return reference.fileGuid != guid(0x11) && reference.fileGuid != guid(0x20); });
    expect(gone == 2, "dropped: two entries went (" + std::to_string(gone) + ")");
    expect((named(document) == std::vector<Guid>{guid(0x10), guid(0x21)}), "dropped: the others are left, in order");
    expect(document.imports.size() == 2, "dropped: the imports nothing uses went with them (" +
           std::to_string(document.imports.size()) + " left)");

    // A boxed value is kept as bytes with its import numbers in them, so the imports stay put.
    auto boxed = game();
    boxed.boxedValues.emplace_back();
    expect(ebx::drop_root_references(boxed, [](const ebx::ImportReference& reference) { return reference.fileGuid != guid(0x10); }) == 1 &&
           boxed.imports.size() == 2 && named(boxed) == std::vector<Guid>{guid(0x11)},
           "dropped: a document with a boxed value keeps its imports where they are");
    auto untouched = game();
    expect(ebx::drop_root_references(untouched, [](const ebx::ImportReference&) { return true; }) == 0 &&
           untouched.imports.size() == 2, "dropped: nothing goes when every entry is kept");
}

// A list inside the document that each edit resized: each edit's entries go in where they stand
// among the game's, what one took out goes, and the rest of each edit is taken as before.
std::vector<std::int64_t> weights(ebx::Document& document) {
    std::vector<std::int64_t> result;
    for (const auto& entry : std::get<ebx::Value::Array>(field(tuning(document), "Weights").data))
        result.push_back(std::get<std::int64_t>(entry.data));
    return result;
}
void set_weights(ebx::Document& document, const std::vector<std::int64_t>& values) {
    ebx::Value::Array entries;
    for (const auto value : values) entries.push_back(number(value));
    field(tuning(document), "Weights") = list(std::move(entries));
}
void nested_lists_resized_by_two_edits() {
    const auto base = game();   // Weights: 1, 2
    auto first = copy(base), second = copy(base), third = copy(base);
    set_weights(first, {1, 5, 2});       // one put in the middle
    field(first, 0, "Volume") = number(9);
    set_weights(second, {2, 9});         // the first taken out, one put at the end
    set_weights(third, {1, 2, 9, 9});    // the end twice: numbers are not references, both stay
    ebx::MergeSummary summary;
    auto merged = merge(base, {&first, &second}, summary);
    expect((weights(merged) == std::vector<std::int64_t>{5, 2, 9}), "nested list: both edits' entries are in, in place");
    expect(read<std::int64_t>(merged, 0, "Volume") == 9, "nested list: the resizing edit's other value is taken");
    expect(summary.exact() && summary.entries == 3 && summary.values == 1 && summary.contested == 0,
           "nested list: three entries moved, one value, nothing left out (" + std::to_string(summary.entries) + " entries)");

    auto again = merge(base, {&first, &second, &third}, summary);
    expect((weights(again) == std::vector<std::int64_t>{5, 2, 9, 9, 9}),
           "nested list: a third edit's entries follow the others' at the end");

    // An entry one edit changed and another took out: the later edit wins, and it is counted.
    auto changed = copy(base), removed = copy(base);
    set_weights(changed, {7, 2});
    set_weights(removed, {2});
    auto contested = merge(base, {&changed, &removed}, summary);
    expect((weights(contested) == std::vector<std::int64_t>{2}) && summary.contested == 1 && summary.exact(),
           "nested list: an entry changed and then taken out is gone, and counted as disagreed");
}

// An entry put into an inner list that points at one of the game's internal instances points at
// that instance in the result, not at a copy; a reference two edits both put in is there once.
void entries_put_in_point_at_the_games_instances() {
    auto base = game();
    tuning(base).fields.push_back({tuning(base).fields.size(), "Links", list({inside(1)})});
    auto first = copy(base), second = copy(base);
    std::get<ebx::Value::Array>(field(tuning(first), "Links").data).push_back(inside(2));
    std::get<ebx::Value::Array>(field(tuning(second), "Links").data).push_back(inside(2));
    std::get<ebx::Value::Array>(field(tuning(second), "Links").data).push_back(outside(1));
    ebx::MergeSummary summary;
    auto merged = merge(base, {&first, &second}, summary);
    const auto& links = std::get<ebx::Value::Array>(field(tuning(merged), "Links").data);
    expect(merged.instances.size() == base.instances.size() && summary.instances == 0,
           "links: no instance was copied (" + std::to_string(merged.instances.size()) + " instances)");
    expect(links.size() == 3 && std::get<ebx::PointerReference>(links[1].data).index == 2 &&
           std::get<ebx::PointerReference>(links[2].data).kind == ebx::PointerKind::external,
           "links: the internal instance once, then the other edit's reference (" + std::to_string(links.size()) + " entries)");
    expect(summary.repeated == 1 && summary.exact(), "links: the repeat is counted");
}

// An entry of an inner list that one edit pointed elsewhere is the game's entry taken out and the
// edit's put in, beside what another edit appended to the same list, in either order: a mod that
// moves buttons between the skater page's tile lists does that. When the other edit pointed the
// same entry elsewhere too, each edit's own entry is in, the earlier edit's first.
void an_entry_pointed_elsewhere(bool reversed, bool contested) {
    const std::string label = std::string("entry pointed elsewhere") + (reversed ? ", other order" : "") + (contested ? ", by both" : "");
    auto base = game();
    base.instances[1].object->fields.push_back({2, "Links", list({outside(0), outside(1)})});
    auto links = [](ebx::Document& document) -> ebx::Value::Array& {
        return std::get<ebx::Value::Array>(field(document, find(document, entry_guid), "Links").data);
    };
    auto moved = copy(base), grown = copy(base);
    moved.imports.push_back({guid(0x30), guid(0xC0)});
    links(moved)[0] = outside(2);
    field(moved, 0, "Volume") = number(9);
    grown.imports.push_back({guid(0x31), guid(0xC0)});
    links(grown).push_back(outside(2));
    if (contested) {
        grown.imports.push_back({guid(0x32), guid(0xC0)});
        links(grown)[0] = outside(3);
    }
    ebx::MergeSummary summary;
    auto merged = reversed ? merge(base, {&grown, &moved}, summary) : merge(base, {&moved, &grown}, summary);
    std::vector<Guid> got;
    for (const auto& link : links(merged))
        got.push_back(merged.imports.at(static_cast<std::size_t>(std::get<ebx::PointerReference>(link.data).index)).fileGuid);
    std::vector<Guid> expected{guid(0x30), guid(0x11), guid(0x31)};
    if (contested) expected = reversed ? std::vector<Guid>{guid(0x32), guid(0x30), guid(0x11), guid(0x31)}
                                       : std::vector<Guid>{guid(0x30), guid(0x32), guid(0x11), guid(0x31)};
    expect(got == expected, label + ": each edit's entries are in where they stand (" + std::to_string(got.size()) + " entries)");
    expect(read<std::int64_t>(merged, 0, "Volume") == 9 && summary.taken == 0 && summary.exact() &&
           summary.entries == (contested ? 5u : 3u),
           label + ": the moving edit's other value is in and nothing is left out (" + std::to_string(summary.entries) + " entries)");
}

// A list of rows, each a structure with a place and a tile. An edit moves the first row and
// points the second at another tile: the first is the game's row changed in place, the second the
// game's taken out and the edit's put in. The one put in stays second, where the edit has it, and
// does not go in front of the first (the fields of a skater page row a mod changed came out
// swapped so, and the game drew the page wrong). Another edit beside it changes nothing of this.
void a_changed_entry_before_one_pointed_elsewhere(bool reversed) {
    const std::string label = std::string("changed entry before one pointed elsewhere") + (reversed ? ", other order" : "");
    auto row = [](std::int64_t y, ebx::Value tile) { return value_of(object(detail_type, {{"Y", number(y)}, {"Tile", std::move(tile)}})); };
    auto base = game();
    base.instances[1].object->fields.push_back({2, "Rows", list({row(396, outside(0)), row(500, outside(1))})});
    auto rows = [](ebx::Document& document) -> ebx::Value::Array& {
        return std::get<ebx::Value::Array>(field(document, find(document, entry_guid), "Rows").data);
    };
    auto y = [](ebx::Value& entry) { return std::get<std::int64_t>(field(*std::get<std::shared_ptr<ebx::Object>>(entry.data), "Y").data); };
    auto tile = [](ebx::Document& document, ebx::Value& entry) {
        const auto& to = std::get<ebx::PointerReference>(field(*std::get<std::shared_ptr<ebx::Object>>(entry.data), "Tile").data);
        return document.imports.at(static_cast<std::size_t>(to.index)).fileGuid;
    };

    auto moved = copy(base), other = copy(base);
    moved.imports.push_back({guid(0x30), guid(0xC0)});
    field(*std::get<std::shared_ptr<ebx::Object>>(rows(moved)[0].data), "Y") = number(200);
    field(*std::get<std::shared_ptr<ebx::Object>>(rows(moved)[1].data), "Tile") = outside(2);
    field(other, 0, "Volume") = number(9);

    ebx::MergeSummary summary;
    auto merged = reversed ? merge(base, {&other, &moved}, summary) : merge(base, {&moved, &other}, summary);
    auto& got = rows(merged);
    expect(got.size() == 2, label + ": two rows (" + std::to_string(got.size()) + ")");
    if (got.size() == 2) {
        expect(y(got[0]) == 200 && tile(merged, got[0]) == guid(0x10), label + ": the row changed in place is still first");
        expect(y(got[1]) == 500 && tile(merged, got[1]) == guid(0x30), label + ": the row pointed elsewhere is second");
    }
    expect(read<std::int64_t>(merged, 0, "Volume") == 9 && summary.exact(), label + ": the other edit's value is in, nothing left out");
}

// A list of rows, each a structure with its own place and list of tiles. One edit takes a tile out
// of the first row (a mod that moves the tattoos tile to the skater page's other tile list does);
// another moves that row up and puts a row of its own right after it, so one of the game's rows
// stands where two of its own do. The second edit's first row is the game's row changed in place,
// not a new one: the first edit's change inside it is kept, in either order, so the tile is not
// shown twice. A row put in beside rows that are all the game's is still just put in.
void a_row_changed_beside_one_put_in(bool reversed) {
    const std::string label = std::string("row changed beside one put in") + (reversed ? ", other order" : "");
    auto row = [](std::int64_t y, ebx::Value::Array tiles) {
        return value_of(object(detail_type, {{"Y", number(y)}, {"Tiles", list(std::move(tiles))}}));
    };
    auto base = game();
    base.instances[1].object->fields.push_back(
        {2, "Rows", list({row(396, {outside(0), outside(1)}), row(500, {outside(1)}), row(600, {outside(0)})})});
    auto rows = [](ebx::Document& document) -> ebx::Value::Array& {
        return std::get<ebx::Value::Array>(field(document, find(document, entry_guid), "Rows").data);
    };
    auto tiles = [](ebx::Value& entry) -> ebx::Value::Array& {
        return std::get<ebx::Value::Array>(field(*std::get<std::shared_ptr<ebx::Object>>(entry.data), "Tiles").data);
    };
    auto y = [](ebx::Value& entry) { return std::get<std::int64_t>(field(*std::get<std::shared_ptr<ebx::Object>>(entry.data), "Y").data); };

    auto moved = copy(base), shop = copy(base);
    tiles(rows(moved)[0]).erase(tiles(rows(moved)[0]).begin());   // the first tile goes elsewhere
    field(*std::get<std::shared_ptr<ebx::Object>>(rows(shop)[0].data), "Y") = number(200);
    rows(shop).insert(rows(shop).begin() + 1, row(300, {outside(1)}));

    ebx::MergeSummary summary;
    auto merged = reversed ? merge(base, {&shop, &moved}, summary) : merge(base, {&moved, &shop}, summary);
    auto& got = rows(merged);
    expect(got.size() == 4, label + ": the game's three rows and the one put in (" + std::to_string(got.size()) + ")");
    if (got.size() == 4) {
        expect(y(got[0]) == 200 && tiles(got[0]).size() == 1, label + ": the first row moved up, without the tile taken out (" +
                                                                  std::to_string(tiles(got[0]).size()) + " tiles)");
        expect(y(got[1]) == 300 && y(got[2]) == 500 && y(got[3]) == 600, label + ": the row put in follows the first");
    }
    expect(summary.exact() && summary.contested == 0, label + ": nothing left out or disagreed (" +
                                                          std::to_string(summary.contested) + " contested)");

    // On its own, the edit that moves the row and puts one in comes out as it has it.
    auto alone = merge(base, {&shop}, summary);
    expect(rows(alone).size() == 4 && y(rows(alone)[0]) == 200 && tiles(rows(alone)[0]).size() == 2 && y(rows(alone)[1]) == 300,
           label + ": one edit alone is as it has it");
}

// A document with boxed values, as the reader leaves one: the values' bytes in the payload, each
// record's own copy of them, and the fields' references to them. Three values: a float, a struct
// of two floats and a text.
constexpr std::int32_t preset_type = 0, pair_type = 1;
constexpr std::uint32_t float_word = 0x13U << 5, struct_word = 0x02U << 5, text_word = 0x07U << 5;
constexpr std::uint32_t float_at = 128, pair_at = 136, text_at = 144, strings_at = 160;
const Guid preset_guid = guid(0xB1);

void put(ebx::Document& document, std::size_t at, const void* bytes, std::size_t size) {
    if (document.payload.size() < at + size) document.payload.resize(at + size);
    std::memcpy(document.payload.data() + at, bytes, size);
}
void put_float(ebx::Document& document, std::size_t at, float value) { put(document, at, &value, 4); }
ebx::Value boxed_reference(std::uint32_t encoded, std::uint32_t at) { return value_of(ebx::BoxedReference{encoded, at, 0}); }
// Each record's own bytes, as the reader takes them: up to the next record, or the strings.
void refresh(ebx::Document& document) {
    std::ranges::sort(document.boxedValues, {}, &ebx::BoxedValueRecord::offset);
    for (std::size_t index = 0; index < document.boxedValues.size(); ++index) {
        auto& record = document.boxedValues[index];
        const auto end = index + 1 < document.boxedValues.size() ? document.boxedValues[index + 1].offset : document.stringsOffset;
        record.rawBytes.assign(document.payload.begin() + record.offset, document.payload.begin() + end);
    }
}
ebx::BoxedValueRecord record(std::uint32_t at, std::uint32_t hash, std::uint32_t word, std::uint16_t row) {
    ebx::BoxedValueRecord value;
    value.offset = at;
    value.count = 1;
    value.hash = hash;
    value.encodedType = static_cast<std::uint16_t>(word);
    value.classRef = row;
    return value;
}
ebx::Document boxed_game() {
    ebx::Document document;
    document.fileGuid = guid(2);
    document.rootType = "PresetAsset";
    document.types.resize(2);
    document.types[preset_type].name = "PresetAsset";
    document.types[pair_type].name = "Pair";
    document.types[pair_type].guid = guid(0x30);
    document.types[pair_type].fieldCount = 2;
    document.types[pair_type].size = 8;
    document.types[pair_type].alignment = 4;
    document.fields.resize(2);
    document.fields[0].name = "X";
    document.fields[1].name = "Y";
    document.fields[0].encodedType = document.fields[1].encodedType = static_cast<std::uint16_t>(0x13U << 4);
    document.fields[1].dataOffset = 4;
    document.fixupTypeGuids = {guid(0x2F), guid(0x30)};
    document.fixupTypeSignatures = {0, 0};
    document.boxedValuesOffset = float_at;
    document.stringsOffset = strings_at;
    document.payload.resize(strings_at);
    put_float(document, float_at, 1.0f);
    put_float(document, pair_at, 2.0f);
    put_float(document, pair_at + 4, 3.0f);
    const std::uint32_t toText = strings_at - text_at;
    put(document, text_at, &toText, 4);
    put(document, strings_at, "red", 4);
    document.pointerOffsets = {text_at};
    document.boxedValues.push_back(record(float_at, 0x1111, float_word, 0xFFFF));
    document.boxedValues.push_back(record(pair_at, 0x2222, struct_word, 1));
    document.boxedValues.push_back(record(text_at, 0x3333, text_word, 0xFFFF));
    refresh(document);
    document.instances.push_back(instance(preset_type, object(preset_type, {
        {"Gain", boxed_reference(0x80000000U | float_word, float_at)},
        {"Offset", boxed_reference((1U << 2) | 2U, pair_at)},
        {"Label", boxed_reference(0x80000000U | text_word, text_at)}}), &preset_guid));
    return document;
}
std::optional<std::vector<ebx::BoxedLeaf>> leaves_of(const ebx::Document& document, std::size_t at, std::string_view name) {
    return ebx::read_boxed(document, std::get<ebx::BoxedReference>(field(*document.instances.at(at).object, name).data));
}
float boxed_float(const ebx::Document& document, std::string_view name, std::size_t leaf, std::size_t at = 0) {
    const auto leaves = leaves_of(document, at, name);
    if (!leaves || leaves->size() <= leaf || leaves->at(leaf).bytes.size() != 4) throw std::runtime_error("boxed value does not read");
    float value{};
    std::memcpy(&value, leaves->at(leaf).bytes.data(), 4);
    return value;
}
std::string boxed_text(const ebx::Document& document, std::string_view name) {
    const auto leaves = leaves_of(document, 0, name);
    if (!leaves || leaves->size() != 2) throw std::runtime_error("boxed text does not read");
    return leaves->at(1).text;
}

void boxed_values_changed_by_two_edits() {
    const auto base = boxed_game();
    auto first = copy(base), second = copy(base), third = copy(base);
    put_float(first, float_at, 5.0f);
    refresh(first);
    put_float(second, pair_at + 4, 7.0f);
    refresh(second);
    ebx::write_boxed_text(second, text_at, "blue");
    ebx::MergeSummary summary;
    auto merged = merge(base, {&first, &second}, summary);
    // Leaves: the box, then the value (a struct's: the box, the struct, X, Y).
    expect(boxed_float(merged, "Gain", 1) == 5.0f, "boxed: the first edit's number is in the result");
    expect(boxed_float(merged, "Offset", 2) == 2.0f && boxed_float(merged, "Offset", 3) == 7.0f,
           "boxed: the second edit's field of a struct is in the result, the other field as it was");
    expect(boxed_text(merged, "Label") == "blue", "boxed: the second edit's text is in the result");
    expect(summary.values == 3 && summary.contested == 0 && summary.exact(),
           "boxed: three values taken and nothing left unread (" + std::to_string(summary.values) + " taken, " +
           std::to_string(summary.unread.size()) + " unread)");
    float stored{};
    std::memcpy(&stored, merged.boxedValues.at(0).rawBytes.data(), 4);
    expect(stored == 5.0f, "boxed: the record's own bytes, which the writer lays down, have the new value");

    put_float(third, float_at, 6.0f);
    refresh(third);
    auto contested = merge(base, {&first, &third}, summary);
    expect(boxed_float(contested, "Gain", 1) == 6.0f && summary.contested == 1, "boxed: the later edit wins a value both changed");
}

// A boxed value that holds another kind of value than the game's cannot be written over the
// game's bytes: the edit is named, and its other changes stay out.
void boxed_value_of_another_shape() {
    const auto base = boxed_game();
    auto edit = copy(base);
    for (auto& value : edit.boxedValues)
        if (value.offset == float_at) value.encodedType = static_cast<std::uint16_t>(0x0FU << 5);   // an int32
    put_float(edit, pair_at, 4.0f);
    refresh(edit);
    ebx::MergeSummary summary;
    auto merged = merge(base, {&edit}, summary);
    expect(summary.uncarried == std::vector<std::size_t>{0} && boxed_float(merged, "Offset", 2) == 2.0f,
           "boxed shape: the edit is named and none of its values are taken");
}

// An instance an edit adds with a boxed value of its own brings the value: it goes at the end of
// the boxed section, and the strings move along with every slot that points at one.
void boxed_value_carried_with_its_instance() {
    const auto base = boxed_game();
    auto edit = copy(base);
    const auto added = guid(0xB5);
    // The edit's own value, put where its strings were (its document is laid out on its own).
    edit.payload.insert(edit.payload.begin() + strings_at, 16, std::byte{});
    edit.stringsOffset = strings_at + 16;
    const std::uint32_t toText = edit.stringsOffset - text_at;
    put(edit, text_at, &toText, 4);
    put_float(edit, strings_at, 9.0f);
    edit.boxedValues.push_back(record(strings_at, 0x1111, float_word, 0xFFFF));
    refresh(edit);
    edit.instances.push_back(instance(preset_type, object(preset_type, {
        {"Gain", boxed_reference(0x80000000U | float_word, strings_at)},
        {"Offset", value_of(ebx::BoxedReference{})},
        {"Label", value_of(ebx::BoxedReference{})}}), &added));
    ebx::MergeSummary summary;
    auto merged = merge(base, {&edit}, summary);
    expect(summary.instances == 1 && merged.boxedValues.size() == 4, "carried: the instance and its boxed value came across");
    expect(boxed_float(merged, "Gain", 1, find(merged, added)) == 9.0f, "carried: the boxed value reads in the result");
    expect(boxed_text(merged, "Label") == "red" && boxed_float(merged, "Gain", 1) == 1.0f,
           "carried: the game's own boxed values still read, the text after the strings moved");
}

// Boxed values as the reader also reads them, through their type (BoxedReference::content): a UI
// panel boxed on the root, with a list, a number and a reference in it. Its type is one the document
// only names in its EFIX list (no signature), as a UI type defined in another asset is. The panel's
// bytes are not in the document here, so the leaves cannot be read and only the content is merged.
// Row 0 is never a box's type: a box whose code is 0 is an empty one.
const Guid panel_type = guid(0xB0);

ebx::Value panel_box_value(std::shared_ptr<ebx::Object> content, std::uint32_t row) {
    auto boxed = std::make_shared<ebx::BoxedValue>();
    boxed->kind = ebx::BoxedValue::Kind::structure;
    boxed->type = panel_type;
    boxed->descriptor = detail_type;
    boxed->value = value_of(std::move(content));
    ebx::BoxedReference reference;
    reference.encodedType = row << 2;
    reference.dataOffset = 0;
    reference.content = std::move(boxed);
    return value_of(std::move(reference));
}
std::shared_ptr<ebx::Object> panel(ebx::Value::Array rows, double scale, std::int32_t link) {
    return object(detail_type, {{"Rows", list(std::move(rows))}, {"Scale", real(scale)}, {"Link", outside(link)}});
}
// Its EFIX list: the entry type it describes (with a signature), then two it only names.
ebx::Document panel_game() {
    auto document = game();
    document.types[entry_type].guid = guid(0xE1);
    document.types[entry_type].signature = 7;
    document.fixupTypeGuids = {guid(0xE1), guid(0xAF), panel_type};
    document.fixupTypeSignatures = {7};
    auto& root = *document.instances[0].object;
    root.fields.push_back({root.fields.size(), "Panel", panel_box_value(panel({number(1), number(2)}, 1.0, 0), 2)});
    return document;
}
ebx::BoxedReference& panel_box(ebx::Document& document, std::size_t at = 0, std::string_view name = "Panel") {
    return std::get<ebx::BoxedReference>(field(document, at, name).data);
}
ebx::Object& panel_of(ebx::Document& document, std::size_t at = 0, std::string_view name = "Panel") {
    return *std::get<std::shared_ptr<ebx::Object>>(panel_box(document, at, name).content->value.data);
}
ebx::Value::Array& rows_of(ebx::Object& content) { return std::get<ebx::Value::Array>(field(content, "Rows").data); }
std::vector<std::int64_t> rows(ebx::Object& content) {
    std::vector<std::int64_t> result;
    for (const auto& row : rows_of(content)) result.push_back(std::get<std::int64_t>(row.data));
    return result;
}

// A value changed inside a box comes across like any other, a list inside one is lined up with what
// each edit put in, and the box is then written afresh.
void panel_values_change_and_grow() {
    const auto base = panel_game();
    auto first = copy(base), second = copy(base), third = copy(base);
    field(panel_of(first), "Scale") = real(2.0);
    rows_of(panel_of(second)).push_back(number(3));
    rows_of(panel_of(third)).push_back(number(4));
    rows_of(panel_of(third)).push_back(number(5));
    ebx::MergeSummary summary;
    auto merged = merge(base, {&first, &second, &third}, summary);
    expect(std::get<double>(field(panel_of(merged), "Scale").data) == 2.0, "panel: a value changed inside a box is taken");
    expect((rows(panel_of(merged)) == std::vector<std::int64_t>{1, 2, 3, 4, 5}), "panel: rows put into a list inside a box come across");
    expect(panel_box(merged).rewritten, "panel: the changed box is written afresh");
    expect(summary.values == 1 && summary.entries == 3 && summary.exact(),
           "panel: one value and three entries taken (" + std::to_string(summary.entries) + " entries)");
    auto game_copy = copy(base);
    expect(rows(panel_of(game_copy)).size() == 2 && !panel_box(game_copy).rewritten, "panel: the game's copy is untouched");
    auto quiet = copy(base);
    auto unchanged = merge(base, {&quiet}, summary);
    expect(!panel_box(unchanged).rewritten, "panel: a box nobody changed keeps its bytes");
}

// An instance an edit added comes across with a box that points at something: the box's type found
// again by guid in the result's EFIX list, and what the box points at numbered as the result numbers it.
void panel_carried_with_its_instance() {
    const auto base = panel_game();
    auto edit = copy(base);
    edit.fixupTypeGuids = {guid(0xE1), guid(0xAF), guid(0xB1), panel_type};   // the edit numbers the panel type 3
    edit.imports.push_back({guid(0x30), guid(0xC0)});
    const auto added = guid(0x40);
    auto content = object(entry_type, {{"Cost", number(1)}, {"Detail", value_of(ebx::PointerReference{})},
                                        {"Look", panel_box_value(panel({number(5)}, 3.0, 2), 3)}});
    edit.instances.push_back(instance(entry_type, std::move(content), &added));
    ebx::MergeSummary summary;
    auto merged = merge(base, {&edit}, summary);
    const auto at = find(merged, added);
    auto& carried = panel_box(merged, at, "Look");
    expect(summary.instances == 1 && summary.uncarried.empty(), "panel carried: the added instance came across");
    expect(carried.rewritten && carried.encodedType == (2U << 2), "panel carried: its box names the result's row for the panel type (code " +
           std::to_string(carried.encodedType) + (carried.rewritten ? ", rewritten)" : ")"));
    expect((rows(panel_of(merged, at, "Look")) == std::vector<std::int64_t>{5}), "panel carried: the box's content came across");
    const auto link = std::get<ebx::PointerReference>(field(panel_of(merged, at, "Look"), "Link").data);
    expect(link.kind == ebx::PointerKind::external && merged.imports.at(static_cast<std::size_t>(link.index)).fileGuid == guid(0x30),
           "panel carried: what the box points at is numbered as the result numbers it");
    expect(merged.fixupTypeGuids.size() == 3 && panel_box(merged).encodedType == (2U << 2),
           "panel carried: the game's own box still names the panel type");

    // A carried instance of a type the base does not describe would move the named types: refused.
    auto undescribed = panel_game();
    undescribed.fixupTypeGuids = {guid(0xAF), panel_type};
    undescribed.fixupTypeSignatures.clear();
    panel_box(undescribed).encodedType = 1U << 2;
    auto adds = copy(undescribed);
    adds.instances.push_back(instance(entry_type, object(entry_type, {{"Cost", number(1)}}), &added));
    bool refused = false;
    try {
        static_cast<void>(merge(undescribed, {&adds}, summary));
    } catch (const std::exception&) {
        refused = true;
    }
    expect(refused, "panel carried: a type that would move the named ones is refused");
}

// A reference pointed elsewhere inside a box cannot be taken, as outside one; a box read neither
// leaf by leaf nor through its type is only reported as not looked at.
void panel_changes_that_cannot_be_taken() {
    const auto base = panel_game();
    auto edit = copy(base);
    field(panel_of(edit), "Link") = outside(1);
    field(panel_of(edit), "Scale") = real(9.0);
    ebx::MergeSummary summary;
    auto merged = merge(base, {&edit}, summary);
    expect(std::get<double>(field(panel_of(merged), "Scale").data) == 1.0 && summary.uncarried == std::vector<std::size_t>{0},
           "panel: a retargeted reference inside a box keeps all the edit's values out");

    auto unread = game();
    ebx::BoxedReference bytes;
    bytes.encodedType = 4;
    bytes.dataOffset = 16;
    unread.instances[0].object->fields.push_back({unread.instances[0].object->fields.size(), "Raw", value_of(bytes)});
    auto other = copy(unread);
    std::get<ebx::BoxedReference>(field(other, 0, "Raw").data).dataOffset = 32;
    static_cast<void>(merge(unread, {&other}, summary));
    expect(summary.unread == std::vector<std::size_t>{0} && summary.uncarried.empty(), "panel: a box read as neither is not looked at");
}
} // namespace

// A recipe template (its slots on the root) or a recipe (its equips inside CompiledRecipe), with
// `count` slots numbered from 1.
ebx::Document outfit(bool templateAsset, std::size_t count) {
    constexpr std::int32_t root_type = 0, slot_type = 1, recipe_type = 2;
    ebx::Document document;
    document.fileGuid = guid(3);
    document.rootType = templateAsset ? "CharacterRecipeTemplateAsset" : "AuthoredCharacterRecipeAsset";
    document.types.resize(3);
    document.types[root_type].name = document.rootType;
    document.types[slot_type].name = templateAsset ? "CharacterRecipeTemplateSlotInfo" : "CharacterRecipeOwnableEquip";
    document.types[recipe_type].name = "CharacterRecipe";
    ebx::Value::Array slots;
    for (std::size_t slot = 1; slot <= count; ++slot)
        slots.push_back(value_of(object(slot_type, {{"SlotHash", number(static_cast<std::int64_t>(slot))}})));
    const auto root = templateAsset ? object(root_type, {{"Slots", list(std::move(slots))}})
                                    : object(root_type, {{"CompiledRecipe", value_of(object(recipe_type, {{"Equips", list(std::move(slots))}}))}});
    const auto rootGuid = guid(0xB0);
    document.instances.push_back(instance(root_type, root, &rootGuid));
    return document;
}
// Slots `from`..`to` appended to an outfit, as a mod that adds slots does.
ebx::Document with_slots(bool templateAsset, std::size_t from, std::size_t to) {
    auto document = outfit(templateAsset, to);
    auto& slots = std::get<ebx::Value::Array>(templateAsset
        ? field(document, 0, "Slots").data
        : field(*std::get<std::shared_ptr<ebx::Object>>(field(document, 0, "CompiledRecipe").data), "Equips").data);
    slots.erase(slots.begin() + 45, slots.begin() + static_cast<std::ptrdiff_t>(from - 1));
    return document;
}
std::size_t slot_count(const ebx::Document& document) {
    auto& root = *document.instances.front().object;
    if (const auto* slots = root.find("Slots")) return std::get<ebx::Value::Array>(slots->value.data).size();
    const auto& recipe = *std::get<std::shared_ptr<ebx::Object>>(root.find("CompiledRecipe")->value.data);
    return std::get<ebx::Value::Array>(recipe.find("Equips")->value.data).size();
}

// Two mods' slots that together go past the 64 an outfit has are not combined: a skater whose
// template had 74 slots (45 of the game's, 19 and 10 from two mods) was not drawn. Each mod
// alone, at the limit or under it, and two that stay under it still combine.
void outfit_slots_past_the_limit() {
    for (const bool templateAsset : {true, false}) {
        const std::string kind = templateAsset ? "template" : "recipe";
        const auto base = outfit(templateAsset, 45);
        const auto nineteen = with_slots(templateAsset, 101, 119);   // 64
        const auto ten = with_slots(templateAsset, 201, 210);        // 55
        const auto seven = with_slots(templateAsset, 301, 307);      // 52
        ebx::MergeSummary summary;
        expect(slot_count(merge(base, {&nineteen}, summary)) == 64, kind + ": one mod at the limit is taken");
        expect(slot_count(merge(base, {&ten, &seven}, summary)) == 62, kind + ": two mods under the limit combine");
        for (const auto& pair : {std::pair{&nineteen, &ten}, std::pair{&ten, &nineteen}, std::pair{&nineteen, &seven}}) {
            bool refused{};
            try {
                (void)merge(base, {pair.first, pair.second}, summary);
            } catch (const std::exception& error) {
                refused = std::string(error.what()).find("at most 64") != std::string::npos;
            }
            expect(refused, kind + ": two mods' slots past 64 are refused");
        }
        // An outfit a mod already took past the limit is that mod's doing, not the merge's.
        const auto past = outfit(templateAsset, 70);
        expect(slot_count(merge(base, {&past}, summary)) == 70, kind + ": one mod's own outfit past the limit is left as it is");
    }
}

int main() try {
    outfit_slots_past_the_limit();
    values_from_every_edit();
    one_value_from_two_edits(false);
    one_value_from_two_edits(true);
    for (int kind = 0; kind < 3; ++kind) a_change_that_cannot_be_taken(kind);
    an_instance_only_one_edit_reshaped(false);
    an_instance_only_one_edit_reshaped(true);
    an_internal_instance_only_one_edit_reshaped(false);
    an_internal_instance_only_one_edit_reshaped(true);
    a_later_edit_beside_an_instance_taken_whole();
    an_added_instance_shared_with_an_instance_taken_whole();
    nested_lists_resized_by_two_edits();
    entries_put_in_point_at_the_games_instances();
    for (const bool reversed : {false, true})
        for (const bool contested : {false, true}) an_entry_pointed_elsewhere(reversed, contested);
    a_changed_entry_before_one_pointed_elsewhere(false);
    a_changed_entry_before_one_pointed_elsewhere(true);
    a_row_changed_beside_one_put_in(false);
    a_row_changed_beside_one_put_in(true);
    boxed_values_changed_by_two_edits();
    boxed_value_of_another_shape();
    boxed_value_carried_with_its_instance();
    panel_values_change_and_grow();
    panel_carried_with_its_instance();
    panel_changes_that_cannot_be_taken();
    instances_found_by_guid();
    internal_instances_that_do_not_line_up();
    appended_references();
    dropped_references();
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "ebx merge: ok\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
}
