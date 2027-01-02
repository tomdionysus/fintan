//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/index/record.h"
#include "fintan/index/shard.h"
#include "fintan/index/source.h"
#include "fintan/query/search.h"
#include "fintan/schema/schema.h"
#include "fintan/segment/searcher.h"
#include "fintan/store/store.h"

// The indexes in one register space (design 4, "Many indexes"): each index a record at `/index/{name}`
// (fintan/index/record.h: its schema and its shards), and its shards' manifests under `{name}/{shard}/`. A record's key
// starts with '/', which no index name does, so no manifest key is ever a record's. A search is one search over every
// shard's segments, so its statistics, counts and order are the whole index's, as one shard's would be. Searches go
// through readers held within a bound, the least recently searched index let go first, so a node serving ten thousand
// small indexes does not hold them all open.
//
// A record changes only under the index's own lease, `fintan/{name}`, taken for the change and let go after, so changes
// from many nodes follow one another. The name's count, at `/incarnation/{name}`, holds the last incarnation given it:
// each create takes the one after and writes it in the record's own commit, and a drop leaves it, so a writer of the
// earlier index lets go even when the new record is otherwise alike, and even when the earlier record was damaged.
//
// Writers are on demand, one per shard. The host says an index has changed; at its next tick this node takes the lease
// of each of the index's shards it can (`fintan/{name}/{shard}`, through store::Leases: Dagda's, or the host's own),
// opens the shard's writer at its standing manifest, and pulls the host's changes from that manifest's cursor
// (fintan/index/source.h), keeping those whose id hashes into the shard's range. Ticks flush when a writer is due, merge
// within the budget, and let the lease go once the writer has been idle, nothing pending, for idle_ms. The host's root
// calls tick from its own timer: the library names no thread and no clock.

namespace fintan::index {

// The prefix every index record's key shares, and every name's count's.
inline constexpr std::string_view kRecordPrefix = "/index/";
inline constexpr std::string_view kIncarnationPrefix = "/incarnation/";

// The longest index name, in bytes.
inline constexpr std::size_t kMaxIndexName = 255;

// Throws std::invalid_argument for a name Elasticsearch refuses: empty or past kMaxIndexName, "." or "..", starting
// with '-', '_' or '+', or holding an uppercase ASCII letter, a space, or any of \ / * ? " < > | , # :.
void check_index_name(std::string_view name);

struct IndexesBounds {
  std::size_t readers = 256;  // the most indexes held open for search at once; at least 1
  FlushBounds flush;
  MergePolicy merge;
  std::int64_t idle_ms = 60000;             // a writer with nothing pending, and none pulled or flushed for this long, lets go
  std::size_t batch = 1000;                 // the most changes one pull asks for; at least 1
  std::size_t pulls = 10;                   // the most pulls one index takes in one tick, so one index cannot hold a tick; at least 1
  std::uint64_t split_documents = 1000000;  // a shard holding this many live documents splits in two; 0 never splits
  // How long a shard whose manifest names an object the store does not return is asked again before its writer rebuilds
  // it afresh from the source's first change: its holders may be away, not the object gone. It is asked again first
  // missing_retry_ms after it was found so, the wait doubling at each answer alike up to missing_retry_max_ms.
  std::int64_t missing_ms = 300000;
  std::int64_t missing_retry_ms = 1000;
  std::int64_t missing_retry_max_ms = 60000;
};

// A document the index's schema refuses: the writer passes it, and the tick says so.
struct Refused {
  std::string index;
  std::string id;
  std::string why;
};

// What a tick could not do. An index whose store or source did not answer is tried again at the next tick; one whose
// record is not of its format is passed until the host says it changed again. A shard whose manifest names an object the
// store did not return, found opening its writer or by a running writer's merge, is unavailable, asked again on the
// missing_retry_ms backoff, until missing_ms has passed since it was first found so; then it is rebuilt: its holders
// stayed unheard, which is not proof the object is gone.
struct TickReport {
  std::vector<std::string> unavailable;
  std::vector<std::string> unreadable;
  std::vector<Refused> refused;
  std::vector<ShardName> rebuilt;
};

// One shard as this node sees it: its standing manifest, and its writer if this node holds it.
struct ShardStatus {
  ShardRange range;
  std::string cursor;            // the standing manifest's; the host's own cursor past it is the shard's lag
  std::uint64_t generation = 0;  // 0 before its first flush
  std::uint64_t documents = 0;   // live
  std::uint64_t deleted = 0;     // held in segments until a merge drops them
  std::size_t segments = 0;
  std::uint64_t bytes = 0;
  bool merge_owed = false;  // the merge policy would merge some of its segments now
  bool written_here = false;
  std::size_t pending = 0;  // changes this node's writer holds unflushed
};

// What the host shows of an index (design 6): every shard's figures, their sums, and the splits being built.
struct IndexStatus {
  std::uint64_t incarnation = 0;
  std::vector<ShardStatus> shards;  // in the record's order
  std::vector<Split> splits;        // building; their children are not among the shards yet
  std::uint64_t documents = 0;
  std::uint64_t deleted = 0;
  std::size_t segments = 0;
  std::uint64_t bytes = 0;
  std::size_t merges_owed = 0;  // shards owing a merge
};

// A shard's manifest as a search read it: a later one holds other documents, and other statistics.
struct ShardRead {
  std::uint32_t shard = 0;
  std::uint64_t generation = 0;  // 0 before its first flush
  bool operator==(const ShardRead&) const = default;
};

// Some of an index's shards' statistics for a query, the manifests they are of, and the shards asked for that the index
// does not hold here: split or dropped since the asker read its record, or not yet seen.
struct Gathered {
  segment::Statistics statistics;
  std::vector<ShardRead> read;
  std::vector<std::uint32_t> missing;
};

// Some of an index's shards' share of an answer, and the shards asked for whose manifest of that generation is not
// held here, which have no part in it.
struct Shared {
  segment::Share share;
  std::vector<std::uint32_t> missing;
};

// One caller at a time: the host serialises its calls. Each call reads this node's view of the space; a store that does
// not answer throws store::Unavailable, and a record or manifest that is not of its format throws segment::FormatError.
class Indexes {
 public:
  // Throws std::invalid_argument for a bound of 0 readers, batch or pulls, or a merge policy choose_merge refuses.
  Indexes(store::Objects& objects, store::Registers& registers, store::Leases& leases, Background& background, DocumentSource& source,
          IndexesBounds bounds = {});

  // Creates the index with this schema and this many shards, splitting the ids' hashes evenly, its record committed
  // together with the name's count and the removal of any register left under its name; false, changing nothing, when this node already sees
  // one. Throws std::invalid_argument for a name check_index_name refuses, or shards make_record refuses, and
  // store::Unavailable while another node holds the index's lease.
  bool create(std::string_view name, const schema::Schema& schema, std::size_t shards = 1);

  // Removes the index's record and every register under its name in one commit, so the collector frees its objects,
  // leaving the name's count; false when this node sees no such index. Throws as create does.
  bool drop(std::string_view name);

  // Grows the index's schema to this whole field list, as an Elasticsearch mapping update gives it (Schema::evolve):
  // the record is committed with the next version, under the index's lease, unless no field is new. Answers the schema
  // that stands after; none, changing nothing, when this node sees no such index. Its writers take the later schema at
  // their next tick. Throws std::invalid_argument for a field changed or missing, or as create does.
  std::optional<schema::Schema> evolve(std::string_view name, const std::vector<schema::Field>& fields);

  // The indexes this node sees, by name.
  std::vector<std::string> list();

  // The index's schema; none when this node sees no such index.
  std::optional<schema::Schema> schema(std::string_view name);

  // Searches the index's standing manifest; none when this node sees no such index. An index dropped, or dropped and
  // created again, since its reader was opened is read afresh.
  std::optional<query::Results> search(std::string_view name, const query::Request& request);

  // search in steps, for an index whose shards several nodes search (fintan/segment/searcher.h): each node gathers its
  // shards' statistics, whoever asks adds them, each node gives its shards' share by the sums, at the manifests it
  // gathered from, and segment::merge makes the answer. Each names the index's incarnation as the asker's record gives
  // it; none when this node does not see that incarnation. Each throws as search does.
  std::optional<Gathered> gather(std::string_view name, std::uint64_t incarnation, const std::vector<std::uint32_t>& shards, const query::Query& query);
  std::optional<Shared> share(std::string_view name, std::uint64_t incarnation, const std::vector<ShardRead>& shards, const segment::Statistics& statistics,
                              const query::Request& request);

  // The cursor of each of the index's shards' standing manifests, in the record's order: every change the host's source
  // gave before a shard's cursor is committed and searchable if it is the shard's. The host acknowledges a change once
  // every shard's cursor is past it, in its own order of cursors. A shard's is empty before its first flush; none when
  // this node sees no such index.
  std::optional<std::vector<std::string>> committed(std::string_view name);

  // The index's status as this node sees it; none when this node sees no such index. Throws as search does.
  std::optional<IndexStatus> status(std::string_view name);

  // The host has changes for the index: the next tick writes them, here if this node can take the index's lease.
  // Throws as create does.
  void changed(std::string_view name);

  // Opens writers for the indexes changed, pulls, flushes, merges, splits shards past split_documents, and lets idle
  // writers go; `now_ms` is the host's clock. A writer whose lease is lost, or whose index's record changes (dropped, or
  // created again), is let go; one whose index's schema grew takes the later schema. A split's two children are written beside their parent, each from the
  // source's first change, and replace it in the record, under the index's lease, once both are caught up in one tick; a split whose lease is lost is let go,
  // and the parent's next writer removes it and splits again.
  TickReport tick(std::int64_t now_ms);

  // The indexes held open for search.
  std::size_t open_readers() const { return _open.size(); }
  // The shards this node is writing.
  std::size_t writers() const { return _writing.size(); }

 private:
  struct Open {
    std::string record;                // the record the readers were opened under
    std::uint64_t incarnation = 0;     // the record's
    std::vector<ShardRange> shards;    // the record's
    std::vector<ShardReader> readers;  // one per shard, in the record's order
    std::list<std::string>::iterator recent;
  };

  // A child of a split while it is built: written beside its parent from the source's first change.
  struct Child {
    ShardRange range;
    WriterLease lease;
    ShardWriter writer;
    std::string cursor;
    bool caught_up = false;  // its last pull was short of a batch
  };

  struct Splitting {
    Child low;
    Child high;
  };

  struct Writing {
    std::string record;  // the record the writer was opened under
    std::uint64_t incarnation = 0;
    ShardRange range;
    WriterLease lease;
    ShardWriter writer;
    std::string cursor;          // the source's cursor past every change pulled
    bool changed = true;         // changes may wait at the source
    std::int64_t active_ms = 0;  // when a change was last pulled or flushed
    std::optional<Splitting> splitting;
    // Since when the cursor has stood past the manifest's with nothing pending: the changes pulled were all other
    // shards'. Once it is the flush's age the cursor alone is committed, so every shard acknowledges every change.
    std::optional<std::int64_t> moved_ms;
  };

  // The record's bytes, read under a checked name; none for none.
  std::optional<std::string> record(std::string_view name);
  void close(std::string_view name);
  // The index's readers, opened if they are not, under its record as it now is; nullptr when this node sees no such
  // index. Valid until the next open or close.
  Open* open(std::string_view name);
  // The index's reader of the shard; nullptr when its record holds no such shard.
  static ShardReader* reader(Open& open, std::uint32_t shard);
  // Commits the ops `change` makes from this node's view, under the index's lease, taken for it and let go after; false,
  // committing nothing, when it makes none. Throws store::Unavailable while another node holds the lease.
  bool change_record(std::string_view name, const std::function<std::optional<std::vector<store::RegisterOp>>()>& change);
  using WriterKey = std::pair<std::string, std::uint32_t>;  // the index and the shard

  // Opens a writer for each of the index's shards this node is not writing and can take the lease of; one whose objects
  // have stayed missing past missing_ms is opened afresh, and said in `report`.
  void open_writers(const std::string& name, std::int64_t now_ms, TickReport& report);
  // One tick of one writer; answers whether to keep it.
  bool tick_writer(const WriterKey& key, Writing& writing, std::int64_t now_ms, TickReport& report);
  void let_go(const WriterKey& key, Writing& writing);
  // Whether the index's record is still the writer's: the same incarnation, holding its shard's range. A record that
  // changed otherwise (a split, a later schema) becomes the writer's, its writers taking a later schema.
  bool still_writes(const std::string& name, Writing& writing);
  // A split's work after its parent's own, each tick: removing a split of the shard left by an earlier writer, starting
  // one when the shard is past split_documents, pulling the children, and switching the record to them once both are
  // caught up in one tick. Answers whether the parent stays (not once switched).
  bool tick_split(const WriterKey& key, Writing& writing, std::int64_t now_ms);
  // Pulls one child up to `pulls` batches, flushing when due.
  void pull_child(const std::string& name, Child& child, std::int64_t now_ms);
  void abandon_split(const std::string& name, Writing& writing);

  store::Objects& _objects;
  store::Registers& _registers;
  store::Leases& _leases;
  Background& _background;
  DocumentSource& _source;
  IndexesBounds _bounds;
  std::map<std::string, Open, std::less<>> _open;
  std::list<std::string> _recent;  // the open indexes' names, most recently searched first
  std::map<WriterKey, Writing> _writing;
  std::vector<std::string> _changed;  // indexes the host has changed that this node is not writing, in order told
  struct Missing {
    std::int64_t since_ms = 0;  // when the shard's manifest was first found naming an object the store did not return
    std::int64_t next_ms = 0;   // when it is asked again
    std::int64_t wait_ms = 0;   // the wait before that
  };
  void missed(const WriterKey& key, std::int64_t now_ms);
  std::map<WriterKey, Missing> _missing;
};

}  // namespace fintan::index
