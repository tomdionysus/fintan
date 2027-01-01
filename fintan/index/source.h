//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "fintan/schema/document.h"

// The host's documents (design 6): the port an index's writer pulls its changes from, in the host's order, past a
// cursor only the host reads. The mail host's source is an account's changes past a MODSEQ; fintand's, the documents it
// stores. A writer commits the cursor that follows the last change it flushed, so the writer after it, on any node,
// pulls from there. From the empty cursor the source answers every document the index should hold, which is how an
// index is built and rebuilt: a host whose log is compacted or trimmed walks its documents, then its log's tail, so a
// rebuild never rests on the log. A document the source holds but cannot read now is store::Unavailable, never passed
// over: a rebuild that went on without it would commit a shard missing it.

namespace fintan::index {

// A put of the document, or a remove of the id at the version.
struct Change {
  std::string id;
  std::uint64_t version = 0;
  std::optional<schema::Document> document;  // none: a remove
};

struct Changes {
  std::vector<Change> changes;  // at most the limit asked; fewer when the source has no more now
  std::string next;             // the cursor that follows the last of them
};

class DocumentSource {
 public:
  virtual ~DocumentSource() = default;
  // The index's changes past the cursor (empty: from the start), at most `limit`. A source that cannot answer throws
  // store::Unavailable; the writer asks again at the next tick.
  virtual Changes changes_since(std::string_view index, std::string_view cursor, std::size_t limit) = 0;
};

}  // namespace fintan::index
