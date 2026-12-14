//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "fintan/index/manifest.h"
#include "fintan/query/search.h"
#include "fintan/schema/document.h"
#include "fintan/schema/schema.h"
#include "fintan/segment/segment.h"
#include "fintan/segment/writer.h"
#include "fintan/store/store.h"

// One shard on the store (design 4): its writer, which flushes segments and commits its manifest under its lease, and
// its readers, which search the standing manifest. Each takes the store's ports from its caller; neither names a clock,
// so the time a bound is measured against is the caller's.

namespace fintan::index {

// The writer's lease no longer stands: another writer holds the shard, and this one must stop.
class LostLease : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// When a writer's pending documents are due a flush.
struct FlushBounds {
  std::size_t documents = 10000;
  std::size_t bytes = std::size_t{8} << 20;  // the pending documents' bytes, as near as counted; under the store's object bound
  std::int64_t age_ms = 1000;                // since the first pending change: "searchable soon"
};

struct ShardName {
  std::string index;
  std::uint32_t shard = 0;
};

class ShardWriter {
 public:
  // Loads the standing manifest, if any, and the ids its segments hold. `lease` is held already (a Dagda lease taken
  // through store::Leases, or a host's own); `leases` checks it stands before each commit. Throws LostLease when a
  // manifest standing over `lease` is found, store::Unavailable when the store does not answer.
  ShardWriter(store::Objects& objects, store::Registers& registers, store::Leases& leases, std::string lease_name, WriterLease lease, schema::Schema schema,
              ShardName name, FlushBounds bounds);

  // Pending until the next flush; `now_ms` starts the age bound. A version below the one held for the id (live,
  // pending, or removed while this writer runs) changes nothing and answers false; an equal one replaces (a replay).
  // put throws std::invalid_argument for a document the schema refuses.
  bool put(const schema::Document& document, std::int64_t now_ms);
  bool remove(std::string_view id, std::uint64_t version, std::int64_t now_ms);
  bool due(std::int64_t now_ms) const;
  std::size_t pending() const;

  // Writes the pending changes and commits the manifest with the host's cursor at generation + 1. On
  // store::Unavailable nothing pending is lost: flush again. Throws LostLease, having committed nothing, when the lease
  // no longer stands.
  void flush(std::string cursor);

  const Manifest& manifest() const { return _manifest; }

 private:
  store::Objects& _objects;
  store::Registers& _registers;
  store::Leases& _leases;
  std::string _lease_name;
  schema::Schema _schema;
  ShardName _name;
  FlushBounds _bounds;
  Manifest _manifest;
  std::map<std::string, std::pair<std::size_t, std::uint32_t>, std::less<>> _where;  // live id to (segment, document)
  std::vector<std::vector<bool>> _deleted;                                           // per manifest segment
  std::map<std::string, std::optional<schema::Document>, std::less<>> _pending;      // none: a remove
  std::map<std::string, std::uint64_t, std::less<>> _versions;                       // every id seen: live, pending or removed
  std::size_t _pending_bytes = 0;
  std::optional<std::int64_t> _first_pending_ms;
};

class ShardReader {
 public:
  ShardReader(store::Objects& objects, store::Registers& registers, ShardName name);

  // Loads the standing manifest, opening segments not already open. Throws store::Unavailable when the store does not
  // answer, segment::FormatError for an object that is not what the manifest says.
  void refresh();
  query::Results search(const query::Request& request) const;
  // The standing manifest's host cursor; empty before the first commit.
  const std::string& cursor() const;
  std::uint64_t generation() const;

 private:
  store::Objects& _objects;
  store::Registers& _registers;
  ShardName _name;
  Manifest _manifest;                                                        // generation 0: none committed yet
  std::map<std::string, std::shared_ptr<const segment::Segment>> _segments;  // by object id
  std::vector<std::vector<bool>> _deleted;                                   // per manifest segment
};

}  // namespace fintan::index
