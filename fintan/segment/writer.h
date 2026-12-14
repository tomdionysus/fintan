//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <map>
#include <string>

#include "fintan/schema/document.h"
#include "fintan/schema/schema.h"

// A segment is built in memory from documents, then written whole as one immutable byte string (format 1, described
// in fintan/segment/segment.h).

namespace fintan::segment {

// The most documents one segment holds; a writer flushes long before (step 3's bounds).
inline constexpr std::size_t kMaxSegmentDocuments = std::size_t{1} << 24;

class SegmentWriter {
 public:
  explicit SegmentWriter(schema::Schema schema);

  // Throws std::invalid_argument for a document the schema refuses (schema::validate), an id already added, or past
  // kMaxSegmentDocuments.
  void add(const schema::Document& document);

  std::size_t size() const { return _documents.size(); }

  // The segment's bytes. The same documents give the same bytes, in whatever order they were added.
  std::string finish() const;

 private:
  schema::Schema _schema;
  std::map<std::string, schema::Document, std::less<>> _documents;
};

}  // namespace fintan::segment
