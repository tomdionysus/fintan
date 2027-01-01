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

#include "fintan/index/background.h"
#include "fintan/index/manifest.h"
#include "fintan/query/search.h"
#include "fintan/schema/document.h"
#include "fintan/schema/schema.h"
#include "fintan/segment/searcher.h"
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

// A manifest names an object the store does not return. A store may answer so when the object's only holders are away
// (Dagda 0.8.6 asks no member it sees as down), so it is unavailable, to be asked again, and not proof the object is gone.
class MissingObject : public store::Unavailable {
 public:
  using store::Unavailable::Unavailable;
};

// How a writer opens its shard: from the standing manifest, or afresh, its segments and cursor left behind so the host's
// source is pulled from its first change, for a shard whose objects stayed missing. Afresh keeps the standing manifest's
// lease order and generation, so its first commit stands over it.
enum class Opening { standing, afresh };

// When a writer's pending documents are due a flush.
struct FlushBounds {
  std::size_t documents = 10000;
  std::size_t bytes = std::size_t{8} << 20;  // the pending documents' bytes, as near as counted
  std::int64_t age_ms = 1000;                // since the first pending change: "searchable soon"
};

// How a writer merges its segments (design 4): Lucene's tiered policy, simplified, within a budget. A segment's size is
// its live bytes, its bytes less its deleted documents' share; tier t holds the segments whose size, raised to at least
// floor_bytes, is from floor_bytes * segments_per_tier^t up to the next tier's.
struct MergePolicy {
  std::size_t segments_per_tier = 10;                       // a tier merges once it holds this many; at least 2
  std::uint64_t floor_bytes = std::uint64_t{1} << 20;       // smaller segments share the lowest tier
  std::uint64_t max_bytes = std::uint64_t{256} << 20;       // the most live bytes one merge takes: it holds them, and its output, in memory
  std::uint32_t deleted_percent = 30;                       // a segment with this share deleted, or more, is rewritten alone
  std::uint64_t bytes_per_second = std::uint64_t{8} << 20;  // the budget: a merge of n bytes holds the next back n / this
};

// The segments the policy merges next, by their places in the manifest, ascending; none for none. The lowest full tier
// first, its smallest segments up to segments_per_tier and max_bytes (at least two, or none of it); else the first
// segment past deleted_percent. Throws std::invalid_argument for segments_per_tier below 2, or a zero floor_bytes,
// max_bytes or bytes_per_second.
std::vector<std::size_t> choose_merge(const std::vector<SegmentEntry>& segments, const MergePolicy& policy);

struct ShardName {
  std::string index;
  std::uint32_t shard = 0;
};

class ShardWriter {
 public:
  // Loads the standing manifest, if any, and the ids its segments hold. `lease` is held already (a Dagda lease taken
  // through store::Leases, or a host's own); `leases` checks it stands before each commit. Throws LostLease when a
  // manifest standing over `lease` is found, store::Unavailable when the store does not answer, MissingObject when it
  // does not return an object the manifest names.
  ShardWriter(store::Objects& objects, store::Registers& registers, store::Leases& leases, Background& background, std::string lease_name, WriterLease lease,
              schema::Schema schema, ShardName name, FlushBounds bounds, MergePolicy policy = {}, Opening opening = Opening::standing);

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

  // Whether merge(now_ms) would do something: commit a merge the background has finished, or, with none under way,
  // start one the policy chooses within the budget, the time the caller's. A due flush does not hold a merge back
  // (law 2: merges keep up under steady writes).
  bool merge_due(std::int64_t now_ms) const;

  // Merges off the caller's thread (law 2): starts the merge the policy chooses on the background, which reads its
  // segments, merges them and writes the output, and at a later call commits the manifest naming the output in place of
  // them, its cursor unchanged; answers whether it committed one (in the same call when the background runs it at once).
  // What changed meanwhile stands: a document removed or put again since is deleted in the output, and a merge whose
  // segments have left the manifest, or made under an earlier schema, commits nothing. Pending changes stay pending, for
  // the next flush. Throws as flush does, having changed nothing: a failure on the background at the call that finds it.
  bool merge(std::int64_t now_ms);
  // Whether a merge is under way on the background.
  bool merging() const { return _merging != nullptr; }

  // Takes the index's later schema (fintan/schema/schema.h, Schema::evolve): documents put from now on may hold its new
  // fields, and the next commit names its version. Pending documents and standing segments, which lack the new fields,
  // stay as they are. Throws std::invalid_argument for an earlier version, or fields not this schema's with others after.
  void evolve(schema::Schema later);

  const Manifest& manifest() const { return _manifest; }

 private:
  // Puts next as the shard's register, removing every other, while the lease stands. Throws LostLease, or
  // store::Unavailable, having committed nothing of this writer's own.
  void commit(const Manifest& next);

  // A merge under way on the background: what it reads, and, once done, what it made.
  struct Merging;
  bool finish_merge(const Merging& job, std::int64_t now_ms);

  store::Objects& _objects;
  store::Registers& _registers;
  store::Leases& _leases;
  Background& _background;
  std::string _lease_name;
  schema::Schema _schema;
  ShardName _name;
  FlushBounds _bounds;
  MergePolicy _policy;
  Manifest _manifest;
  std::map<std::string, std::pair<std::size_t, std::uint32_t>, std::less<>> _where;  // live id to (segment, document)
  std::vector<std::vector<bool>> _deleted;                                           // per manifest segment
  std::map<std::string, std::optional<schema::Document>, std::less<>> _pending;      // none: a remove
  std::map<std::string, std::uint64_t, std::less<>> _versions;                       // every id seen: live, pending or removed
  std::size_t _pending_bytes = 0;
  std::optional<std::int64_t> _first_pending_ms;
  std::optional<std::int64_t> _merge_after_ms;  // the budget: no merge before then
  std::shared_ptr<Merging> _merging;            // shared with the background's job, which may outlive the writer
};

class ShardReader {
 public:
  ShardReader(store::Objects& objects, store::Registers& registers, ShardName name);

  // Loads the standing manifest, opening segments not already open. Throws store::Unavailable when the store does not
  // answer, segment::FormatError for an object that is not what the manifest says.
  void refresh();
  query::Results search(const query::Request& request) const;
  // Appends the standing manifest's segments, as one search over many shards takes them; they are this reader's, valid
  // until its next refresh.
  void parts(std::vector<segment::Part>& out) const;
  // The standing manifest's host cursor; empty before the first commit.
  const std::string& cursor() const;
  std::uint64_t generation() const;

 private:
  store::Objects& _objects;
  store::Registers& _registers;
  ShardName _name;
  Manifest _manifest;                                                        // generation 0: none committed yet
  std::map<std::string, std::shared_ptr<const segment::Segment>> _segments;  // by their object ids
  std::vector<std::vector<bool>> _deleted;                                   // per manifest segment
};

}  // namespace fintan::index
