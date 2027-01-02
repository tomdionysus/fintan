//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include "fintan/schema/document.h"
#include "fintan/schema/schema.h"
#include "fintan/segment/segment.h"

// A segment is built in memory from documents, or merged from segments, then written whole as one immutable byte
// string (format 3, described in fintan/segment/segment.h).

namespace fintan::segment {

// The most documents one segment holds; a writer flushes long before (step 3's bounds).
inline constexpr std::size_t kMaxSegmentDocuments = std::size_t{1} << 24;

// The widths of format 3 that a segment's contents could pass (its A2). A segment past one is refused, never written
// wrapped; the defaults are the format's, and a test gives smaller ones to reach each.
struct Limits {
  std::uint64_t block_values = std::numeric_limits<std::uint32_t>::max();   // a column block's values past its base
  std::uint64_t keyword_terms = std::numeric_limits<std::uint32_t>::max();  // the distinct values of one keyword field
};

class SegmentWriter {
 public:
  explicit SegmentWriter(schema::Schema schema, Limits limits = {});

  // Throws std::invalid_argument for a document the schema refuses (schema::validate), an id already added, or past
  // kMaxSegmentDocuments.
  void add(const schema::Document& document);

  std::size_t size() const { return _documents.size(); }

  // The segment's bytes. The same documents give the same bytes, in whatever order they were added. Throws
  // std::invalid_argument for documents past one of the limits.
  std::string finish() const;

 private:
  schema::Schema _schema;
  Limits _limits;
  std::map<std::string, schema::Document, std::less<>> _documents;
};

// A segment to merge and its deleted documents, one flag per document; empty when none is deleted.
struct MergeSource {
  const Segment* segment = nullptr;
  std::vector<bool> deleted;
};

// The live documents of the sources as one segment under schema: the very bytes a SegmentWriter gives for those
// documents written whole, so a merge loses nothing a reader sees, unstored text included. Throws
// std::invalid_argument for a missing segment, a bitmap of another size, a segment of a later schema version or whose
// fields are not the schema's first, an id live in two sources, or past kMaxSegmentDocuments or one of the limits.
std::string merge(const schema::Schema& schema, const std::vector<MergeSource>& sources, Limits limits = {});

}  // namespace fintan::segment
