// Boxed values in the game's own documents: read field by field, merged, written and read back.
//
// Every cosmetic's appearance preset keeps its parameters in boxed values (ReSkate Studio,
// docs/ebx.md, "Boxed values"). Until 2026-11-18 the merge did not read what a boxed value
// holds: two mods that each changed a parameter of one preset had the higher mod's copy kept
// whole, and the other mod's parameter was not in the game. This reads the boxed values of the
// game's documents (every one has to read, or the merge would not see changes in it), then takes
// one document with numbers in two boxed values, changes one in each of two copies, merges them,
// writes the result as the launcher does and reads it back:
//   * both changed numbers are in the written document, and every other boxed value is as the
//     game's;
//   * a text in a boxed value, when the document has one, is changed through the writer too;
//   * a list inside a box of a UI asset that two copies each grew by an entry has both entries
//     after the merge, the box laid down afresh, and the fix-up table lists the same boxed fields
//     as the game's.
//
// Argument: <Skate folder>; skipped when the game is not there.
#include "Engine/Resource/ebx_boxed.h"
#include "Engine/Resource/ebx_carry.h"
#include "Engine/Resource/ebx_merge.h"
#include "Engine/Resource/ebx_writer.h"
#include "Engine/Vfs/game_bundles.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace fb = dingosdk::frostbite;
namespace ebx = dingosdk::frostbite::ebx;

namespace {
int failures = 0;
void expect(bool ok, const std::string& what) {
    if (ok) return;
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
}

void references_in(const ebx::Value& value, std::vector<ebx::BoxedReference>& found) {
    if (const auto* boxed = std::get_if<ebx::BoxedReference>(&value.data)) {
        if (boxed->encodedType != 0) found.push_back(*boxed);
    } else if (const auto* nested = std::get_if<std::shared_ptr<ebx::Object>>(&value.data)) {
        if (*nested) for (const auto& entry : (*nested)->fields) references_in(entry.value, found);
    } else if (const auto* entries = std::get_if<ebx::Value::Array>(&value.data)) {
        for (const auto& entry : *entries) references_in(entry, found);
    }
}
// Every boxed reference of the document's objects, in the order of the objects and their fields.
std::vector<ebx::BoxedReference> references_of(const ebx::Document& document) {
    std::vector<ebx::BoxedReference> found;
    for (const auto& instance : document.instances)
        if (instance.object)
            for (const auto& entry : instance.object->fields) references_in(entry.value, found);
    return found;
}
// The leaves of every boxed value, as one list.
std::optional<std::vector<ebx::BoxedLeaf>> leaves_of(const ebx::Document& document) {
    std::vector<ebx::BoxedLeaf> all;
    for (const auto& reference : references_of(document)) {
        auto leaves = ebx::read_boxed(document, reference);
        if (!leaves) return std::nullopt;
        all.insert(all.end(), leaves->begin(), leaves->end());
    }
    return all;
}

struct Candidate {
    std::string name;
    ebx::Document document;
    std::uint32_t first{}, second{};   // four-byte numbers in two different boxed values
    std::optional<std::uint32_t> text; // a text slot in a boxed value
};

// The same walk as references_of, to change the boxes of a copy.
void boxes_in(ebx::Value& value, std::vector<ebx::BoxedReference*>& found) {
    if (auto* boxed = std::get_if<ebx::BoxedReference>(&value.data)) {
        if (boxed->encodedType != 0) found.push_back(boxed);
    } else if (auto* nested = std::get_if<std::shared_ptr<ebx::Object>>(&value.data)) {
        if (*nested) for (auto& entry : (*nested)->fields) boxes_in(entry.value, found);
    } else if (auto* entries = std::get_if<ebx::Value::Array>(&value.data)) {
        for (auto& entry : *entries) boxes_in(entry, found);
    }
}
std::vector<ebx::BoxedReference*> boxes_of(ebx::Document& document) {
    std::vector<ebx::BoxedReference*> found;
    for (auto& instance : document.instances)
        if (instance.object)
            for (auto& entry : instance.object->fields) boxes_in(entry.value, found);
    return found;
}

// A number in a value: the value itself, or the first one among a struct's fields.
ebx::Value* number_in(ebx::Value& value) {
    if (std::holds_alternative<std::int64_t>(value.data) || std::holds_alternative<std::uint64_t>(value.data) ||
        std::holds_alternative<double>(value.data))
        return &value;
    if (auto* nested = std::get_if<std::shared_ptr<ebx::Object>>(&value.data); nested && *nested)
        for (auto& entry : (*nested)->fields)
            if (auto* found = number_in(entry.value)) return found;
    return nullptr;
}
double as_number(const ebx::Value& value) {
    if (const auto* whole = std::get_if<std::int64_t>(&value.data)) return static_cast<double>(*whole);
    if (const auto* unsigned_ = std::get_if<std::uint64_t>(&value.data)) return static_cast<double>(*unsigned_);
    return std::get<double>(value.data);
}
void add_to(ebx::Value& value, int amount) {
    if (auto* whole = std::get_if<std::int64_t>(&value.data)) *whole += amount;
    else if (auto* unsigned_ = std::get_if<std::uint64_t>(&value.data)) *unsigned_ += static_cast<std::uint64_t>(amount);
    else std::get<double>(value.data) += amount;
}
// A list inside a box's content whose last entry has a number to tell a copy of it apart by.
ebx::Value::Array* list_in(ebx::Value& value) {
    if (auto* entries = std::get_if<ebx::Value::Array>(&value.data))
        return !entries->empty() && number_in(entries->back()) ? entries : nullptr;
    if (auto* nested = std::get_if<std::shared_ptr<ebx::Object>>(&value.data); nested && *nested)
        for (auto& entry : (*nested)->fields)
            if (auto* found = list_in(entry.value)) return found;
    return nullptr;
}
ebx::Value::Array* list_of(const ebx::BoxedReference& box) {
    return box.content && box.content->kind != ebx::BoxedValue::Kind::reference &&
                   box.content->kind != ebx::BoxedValue::Kind::primitive
               ? list_in(box.content->value) : nullptr;
}

// Which of these boxed fields the document's fix-up table lists. A table entry is a box's slot: its
// type code, then at +8 how far past that its value lies.
std::vector<bool> listed_of(const ebx::Document& document, const std::vector<ebx::BoxedReference>& boxes) {
    std::set<std::int64_t> targets;
    for (const auto slot : document.boxedReferenceOffsets) {
        if (static_cast<std::size_t>(slot) + 16 > document.payload.size()) continue;
        std::int64_t displacement{};
        std::memcpy(&displacement, document.payload.data() + slot + 8, sizeof(displacement));
        targets.insert(static_cast<std::int64_t>(slot) + 8 + displacement);
    }
    std::vector<bool> listed;
    for (const auto& box : boxes) listed.push_back(targets.contains(box.dataOffset));
    return listed;
}
std::vector<bool> listed_of(const ebx::Document& document) { return listed_of(document, references_of(document)); }
// The same for the boxed fields inside a value (a box's content, or one entry of a list in it).
std::vector<bool> listed_in(const ebx::Document& document, const ebx::Value& value) {
    std::vector<ebx::BoxedReference> boxes;
    references_in(value, boxes);
    return listed_of(document, boxes);
}

struct GrowCandidate {
    std::string name;
    ebx::Document document;
    std::size_t box{};   // which of references_of
};

// A list inside a box of one of the game's UI assets, grown by two mods: each copy is written with
// the box laid down afresh (place_fresh_arrays, write_fresh_boxes) and read back, the copies are
// merged, and the result is written and read back as the launcher does. Both entries are in the box,
// every other box is as the game's, and the fix-up table lists the same boxed fields as the game's:
// a box the file had is listed as the file listed it, the box written afresh by its type, which the
// file listed or not as it did, and the boxes inside each new entry as the entry it copies has them.
// The UI data with boxes is in globals.toc (ui.toc's documents have none); in the game of build
// 20260929 the one list inside a box is the text styles list's.
void a_list_grown_inside_a_box(const dingosdk::vfs::GameData& game) {
    std::optional<GrowCandidate> candidate;
    const auto toc = game.read_toc("Win32/globals.toc");
    for (const auto& entry : toc.bundles) {
        if (candidate) break;
        const auto bundle = game.read_bundle(toc, entry.name);
        if (!bundle) continue;
        for (std::size_t index = 0; index < bundle->manifest.ebx.size() && !candidate; ++index) {
            const auto* payload = bundle->payload(fb::AssetKind::ebx, index);
            if (!payload) continue;
            ebx::Document document;
            try {
                document = ebx::read_document(game.read(*payload));
            } catch (const std::exception&) {
                continue;
            }
            if (document.boxedValues.empty()) continue;
            const auto references = references_of(document);
            for (std::size_t at = 0; at < references.size(); ++at) {
                if (!list_of(references[at])) continue;
                candidate = GrowCandidate{bundle->manifest.ebx[index].name, std::move(document), at};
                break;
            }
        }
    }
    expect(candidate.has_value(), "a UI asset with a list inside a box is found");
    if (!candidate) return;
    const auto& name = candidate->name;
    const auto at = candidate->box;
    auto base = std::move(candidate->document);
    const auto baseBox = references_of(base).at(at);
    const auto before = list_of(baseBox)->size();
    const auto original = as_number(*number_in(list_of(baseBox)->back()));

    const auto grown = [&](int amount) {
        auto copy = ebx::detail::clone_document(base);
        auto* box = boxes_of(copy).at(at);
        auto& entries = *list_of(*box);
        entries.push_back(ebx::detail::clone_value(entries.back()));
        add_to(*number_in(entries.back()), amount);
        box->rewritten = true;
        return ebx::read_document(ebx::write_document(copy));
    };
    const auto first = grown(1), second = grown(2);
    const auto baseListed = listed_of(base);
    const auto numbers = [&](const ebx::Document& document) {
        std::vector<double> found;
        const auto boxes = references_of(document);
        if (at < boxes.size())
            if (const auto* entries = list_of(boxes[at]))
                for (auto entry : *entries) found.push_back(as_number(*number_in(entry)));
        return found;
    };
    for (const auto* copy : {&first, &second}) {
        const auto label = name + (copy == &first ? ": the first copy" : ": the second copy");
        const auto found = numbers(*copy);
        expect(found.size() == before + 1 && std::abs(found.back() - (original + (copy == &first ? 1 : 2))) < 1e-3,
               label + " has its entry in the box after it is written afresh (" + std::to_string(found.size()) + " entries)");
        expect(listed_of(*copy) == baseListed, label + " lists the boxed fields the game's lists");
    }

    const std::vector<const ebx::Document*> edits{&first, &second};
    ebx::MergeSummary summary;
    auto merged = ebx::merge_documents(base, edits, &summary);
    expect(summary.exact() && summary.entries == 2 && boxes_of(merged).at(at)->rewritten,
           name + ": both entries are taken and the box is written afresh (" + std::to_string(summary.entries) + " entries, " +
           std::to_string(summary.uncarried.size()) + " uncarried, " + std::to_string(summary.unread.size()) + " unread)");

    const auto written = ebx::read_document(ebx::write_document(merged));
    const auto found = numbers(written);
    expect(found.size() == before + 2 && std::abs(found[before] - (original + 1)) < 1e-3 &&
           std::abs(found[before + 1] - (original + 2)) < 1e-3,
           name + ": both mods' entries are in the written box, in order (" + std::to_string(found.size()) + " entries)");
    const auto was = references_of(base), now = references_of(written);
    std::size_t others{};
    if (was.size() == now.size()) {
        for (std::size_t index = 0; index < was.size(); ++index) {
            if (index == at) continue;
            const auto old = ebx::read_boxed(base, was[index]), current = ebx::read_boxed(written, now[index]);
            if (!old || !current || old->size() != current->size()) { ++others; continue; }
            for (std::size_t leaf = 0; leaf < old->size(); ++leaf)
                if ((*old)[leaf].kind != (*current)[leaf].kind || (*old)[leaf].bytes != (*current)[leaf].bytes ||
                    (*old)[leaf].text != (*current)[leaf].text) {
                    ++others;
                    break;
                }
        }
    }
    expect(was.size() == now.size() && others == 0,
           name + ": every other box is as the game's (" + std::to_string(others) + " differ)");
    const auto writtenListed = listed_of(written);
    expect(writtenListed.size() == baseListed.size() && writtenListed[at] == baseListed[at],
           name + ": the box written afresh is " + (baseListed[at] ? "listed, as the game's is" : "not listed, as the game's is not"));
    expect(writtenListed == baseListed, name + ": the table lists the same boxed fields as the game's");
    // Inside the box: the game's entries as the game lists them, each new one as the entry it copies.
    const auto& baseList = *list_of(baseBox);
    const auto copied = listed_in(base, baseList.back());
    bool inner = found.size() == before + 2;
    if (const auto* writtenList = list_of(now.at(at)); inner && writtenList)
        for (std::size_t index = 0; index < writtenList->size(); ++index)
            inner = inner && listed_in(written, (*writtenList)[index]) == (index < before ? listed_in(base, baseList[index]) : copied);
    const auto count = [](const std::vector<bool>& flags) { return static_cast<std::size_t>(std::ranges::count(flags, true)); };
    inner = inner && count(listed_in(written, now.at(at).content->value)) == count(listed_in(base, baseBox.content->value)) + 2 * count(copied);
    expect(inner, name + ": the boxes inside the written box are listed as the game's, the new entries' as the entry they copy");
    std::cout << "a list grown inside a box: " << name << " (" << before << " entries, " << written.boxedReferenceOffsets.size()
              << " of " << written.boxedValueSlots.size() << " boxed fields listed, game: " << base.boxedReferenceOffsets.size()
              << " of " << base.boxedValueSlots.size() << ")\n";
}
} // namespace

int main(int argc, char** argv) try {
    if (argc < 2 || !fs::exists(fs::path(argv[1]) / L"Data" / L"Win32" / L"customization.toc")) {
        std::cout << "No game given; skipped.\n";
        return 0;
    }
    const dingosdk::vfs::GameData game(argv[1]);
    const auto toc = game.read_toc("Win32/customization.toc");
    std::size_t documents{}, withBoxed{}, read{}, unread{};
    std::string firstUnread;
    std::optional<Candidate> candidate;
    // Every document of the customization data, where the presets are.
    for (const auto& entry : toc.bundles) {
        const auto bundle = game.read_bundle(toc, entry.name);
        if (!bundle) continue;
        for (std::size_t index = 0; index < bundle->manifest.ebx.size(); ++index) {
            const auto* payload = bundle->payload(fb::AssetKind::ebx, index);
            if (!payload) continue;
            ebx::Document document;
            try {
                document = ebx::read_document(game.read(*payload));
            } catch (const std::exception&) {
                continue;
            }
            ++documents;
            if (document.boxedValues.empty()) continue;
            ++withBoxed;
            std::vector<std::uint32_t> numbers;
            std::optional<std::uint32_t> text;
            for (const auto& reference : references_of(document)) {
                const auto leaves = ebx::read_boxed(document, reference);
                if (!leaves) {
                    if (!unread++) firstUnread = bundle->manifest.ebx[index].name;
                    continue;
                }
                ++read;
                bool number{};
                for (const auto& leaf : *leaves) {
                    if (!number && leaf.kind == ebx::BoxedLeaf::Kind::bytes && leaf.bytes.size() == 4) {
                        numbers.push_back(leaf.offset);
                        number = true;
                    }
                    if (!text && leaf.kind == ebx::BoxedLeaf::Kind::text) text = leaf.offset;
                }
            }
            if (numbers.size() >= 2 && (!candidate || (!candidate->text && text)))
                candidate = Candidate{bundle->manifest.ebx[index].name, std::move(document), numbers[0], numbers[1], text};
        }
    }
    std::cout << documents << " documents, " << withBoxed << " with boxed values, " << read << " boxed values read\n";
    expect(read > 0 && unread == 0, std::to_string(unread) + " boxed value(s) of the game do not read, e.g. in " + firstUnread);
    expect(candidate.has_value(), "a document with numbers in two boxed values is found");
    if (!candidate) return 1;

    // Two mods' copies, each with one number changed, read back from the bytes a mod would ship.
    const auto& base = candidate->document;
    const auto number_at = [](const ebx::Document& document, std::uint32_t offset) {
        std::uint32_t value{};
        std::memcpy(&value, document.payload.data() + offset, sizeof(value));
        return value;
    };
    const auto upperValue = number_at(base, candidate->first) ^ 0x00010000U;
    const auto underValue = number_at(base, candidate->second) ^ 0x00020000U;
    const auto copy_with = [&](std::uint32_t offset, std::uint32_t value, const std::string* text) {
        auto copy = ebx::detail::clone_document(base);
        std::byte bytes[4];
        std::memcpy(bytes, &value, sizeof(bytes));
        ebx::write_boxed_bytes(copy, offset, bytes);
        if (text) ebx::write_boxed_text(copy, *candidate->text, *text);
        return ebx::read_document(ebx::write_document(copy));
    };
    const std::string newText = "reskate merge test";
    const auto upperCopy = copy_with(candidate->first, upperValue, nullptr);
    const auto underCopy = copy_with(candidate->second, underValue, candidate->text ? &newText : nullptr);
    const std::vector<const ebx::Document*> edits{&underCopy, &upperCopy};
    ebx::MergeSummary summary;
    const auto merged = ebx::merge_documents(base, edits, &summary);
    const auto expected = 2U + (candidate->text ? 1U : 0U);
    expect(summary.exact() && summary.values == expected && !summary.contested,
           candidate->name + ": every change is taken (" + std::to_string(summary.values) + " of " + std::to_string(expected) +
           ", " + std::to_string(summary.uncarried.size()) + " uncarried, " + std::to_string(summary.unread.size()) + " unread)");

    // Written as the launcher writes it, and read back as the game would get it.
    const auto written = ebx::read_document(ebx::write_document(merged));
    const auto before = leaves_of(base), after = leaves_of(written);
    expect(before && after && before->size() == after->size(), candidate->name + ": the written document's boxed values read");
    if (before && after && before->size() == after->size()) {
        std::size_t numbers{}, texts{}, others{};
        for (std::size_t index = 0; index < before->size(); ++index) {
            const auto& was = (*before)[index];
            const auto& now = (*after)[index];
            if (was.kind == ebx::BoxedLeaf::Kind::bytes && (was.offset == candidate->first || was.offset == candidate->second)) {
                std::uint32_t value{};
                if (now.bytes.size() == 4) std::memcpy(&value, now.bytes.data(), 4);
                numbers += value == (was.offset == candidate->first ? upperValue : underValue);
            } else if (was.kind == ebx::BoxedLeaf::Kind::text && candidate->text && was.offset == *candidate->text) {
                texts += now.text == newText;
            } else if (was.kind != now.kind || was.bytes != now.bytes || was.text != now.text ||
                       was.pointer.kind != now.pointer.kind) {
                ++others;
            }
        }
        expect(numbers == 2, candidate->name + ": both mods' numbers are in the written document");
        expect(!candidate->text || texts == 1, candidate->name + ": the changed text is in the written document");
        expect(others == 0, candidate->name + ": every other boxed value is as the game's (" + std::to_string(others) + " differ)");
    }
    a_list_grown_inside_a_box(game);
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "boxed values in the game's documents: ok (" << candidate->name << (candidate->text ? ", with a text" : "") << ")\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
}
