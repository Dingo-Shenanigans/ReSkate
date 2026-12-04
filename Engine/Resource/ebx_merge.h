#pragma once

#include "ebx_document.h"

#include <cstddef>
#include <functional>
#include <span>
#include <vector>

namespace dingosdk::frostbite::ebx {

struct MergeSummary {
    std::size_t instances{};   // instances taken from the edits
    std::size_t arrayEntries{};// root array entries taken from the edits
    std::size_t renumbered{};  // carried instances whose object id was re-derived
    // Root array entries left behind because `carry` turned their target down.
    struct Dropped {
        std::size_t edit{};    // index into `edits`
        ImportReference target;
    };
    std::vector<Dropped> dropped;
    std::size_t repeated{};    // appended references an earlier entry had already added, left out
    std::size_t values{};      // plain values an edit changed in place, taken from it
    std::size_t contested{};   // of those, values an earlier edit had changed to something else
                               // (or an entry an earlier edit took out of its list)
    std::size_t entries{};     // entries an edit put into or took out of a list inside the document
    std::size_t taken{};       // instances only one edit changed, in a way that cannot be combined, taken whole from it
    // Edits (indices into `edits`) with a change that did not come across: a reference
    // pointed somewhere else, a list on the root that shrank, the kind of a boxed value
    // changed, an instance gone.
    std::vector<std::size_t> uncarried;
    // Edits whose in-place changes could not all be looked for, because their internal
    // instances do not line up with the base's or a boxed value could not be read.
    std::vector<std::size_t> unread;

    // Something an edit changed in what was already there was taken.
    [[nodiscard]] bool changed() const noexcept { return values || entries || taken; }

    // Every edit's in-place changes are in the result, as far as anyone can tell.
    [[nodiscard]] bool exact() const noexcept { return uncarried.empty() && unread.empty(); }
};

// Whether a root array entry an edit appended comes across, asked for an entry
// that is a reference into another document. Such a reference only resolves
// while the document it names is loaded; one that is not loads as a null object.
using CarryImport = std::function<bool(const ImportReference&)>;

// Combines several independently edited copies of one EBX asset with the base
// they were all derived from. Each edit contributes the instances it added, the
// entries it appended to the root's arrays (a reference two edits both append is
// listed once), the plain values it changed in place (a number, a string, a
// guid, and those inside a boxed value), and the entries it put into or took out
// of a list deeper in the document, found by lining the edit's list up against
// the base's. A boxed value is merged through what the reader made of it when its
// shape changed, so a list inside one is lined up too, and a box that points at
// something comes across with an instance an edit added. Two edits to one value
// cannot both be honoured, so edits are applied in the order given and the last one
// wins. An entry of an inner list changed in any other way (a reference pointed
// elsewhere) is the base's entry taken out and the edit's put in. Any other change of
// that kind is taken with its whole instance when no other edit changed that
// instance (the root excepted); otherwise it stays as the base had it, and the
// summary names the edit it was in.
[[nodiscard]] Document merge_documents(const Document& base,
                                       std::span<const Document* const> edits,
                                       MergeSummary* summary = nullptr,
                                       const CarryImport& carry = {});

// Takes out the root array entries that refer to a document `keep` turns down,
// and the imports nothing refers to afterwards. Returns how many entries went.
std::size_t drop_root_references(Document& document, const CarryImport& keep);

} // namespace dingosdk::frostbite::ebx
