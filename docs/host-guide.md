# Fintan for a host

How a program uses the library `fintan::fintan`: what it gives, what it gets back, how it
wires the ports, and how it drives the work. The contract is design 6
(`TODO/2026-12-14-design.md`); this guide is that contract as the code keeps it. The
headers are the reference, and each section names its own.

## Linking

The library is a shared library whose SONAME and package version are its whole version,
because no release promises an ABI yet and a host must not load another. Find it at the
exact version and link the one target:

```cmake
find_package(fintan 0.1.0 CONFIG REQUIRED)
target_link_libraries(myhost PRIVATE fintan::fintan)
```

It brings Dannan and Dagda with it, and nothing else. Build it alone, without the server,
with `-DFINTAN_BUILD_SERVER=OFF`. `test/package/` is a host of the installed package, and
the gate builds it.

## The shape of it

One `fintan::index::Indexes` (`fintan/index/indexes.h`) serves every index in one register
space on one node. The host's composition root makes it, hands it the ports, and owns it:

```cpp
Indexes indexes(objects, registers, leases, background, source, bounds);
```

| It is given | What it is | Header |
|---|---|---|
| `store::Objects&` | immutable objects by content id: segments and delete bitmaps | `fintan/store/store.h` |
| `store::Registers&` | one register space: index records and shard manifests | `fintan/store/store.h` |
| `store::Leases&` | writer leases by name: Dagda's, or the host's own | `fintan/store/store.h` |
| `index::Background&` | where a merge's reading, merging and writing run, off the caller's thread; only its commit comes back, at a later tick | `fintan/index/background.h` |
| `index::DocumentSource&` | the host's documents, as changes past a cursor | `fintan/index/source.h` |
| `IndexesBounds` | readers held open, flush and merge bounds, idle time, pull sizes, split size | `fintan/index/indexes.h` |

The library names no clock, thread, socket or file. The host passes the time to every call
that needs it, and calls `tick` from its own timer.

**One caller at a time.** `Indexes` is not locked: the host serialises its calls, from one
thread or under its own lock. Searches and ticks are calls like any other.

**Merges run on the host's background** (law 2: a client never waits behind background
work). A tick starts a merge with `Background::run` and returns; a later tick commits what
it made, or drops it if the segments it read have gone. The work touches only
`store::Objects`, which must be callable from that thread beside the host's caller. The
host stops its background (waiting for the work under way) before it lets the objects go.
A host with no other thread may run the work at once, inside `run`; its merges then hold
its ticks, as `fintan_measure` does. fintand runs them on Dannan's node pool, as
speculative frames the node's gate paces (`server/node_background.h`).

## Wiring the ports over Dagda

`fintan/store/dagda_store.h` has an adapter for each store port, over the node's
`dagda::Context`:

```cpp
const auto opened = dagda.registers().open("myhost.fintan", dagda::Context::Registers::defaults(), deadline);
// check opened.opened; opened.why says why not
store::DagdaObjects objects(dagda, deadline, extent_size, executor);
store::DagdaRegisters registers(dagda, opened.space, deadline, executor);
store::DagdaLeases leases(dagda, "fintan", deadline);  // absence window: 30 s by default
```

- **One space for every index.** The host names it, and opens it once; ten thousand small
  indexes are ten thousand records and their manifests in one space. Never open a space
  per index: a Dagda space costs a node a thread and two of the 64 things Dannan lets it
  advertise. The mail host's space is `ang.fintan`.
- **The deadline** bounds every call. A call Dagda cannot finish in it, or refuses, throws
  `store::Unavailable`.
- **`extent_size`** is the node's `dagda::store::DistributedStoreOptions::extent_size`
  (16 MiB by default), the largest object. The adapter takes it from the root, as Dagda
  does not offer it through the Context. Segments past it are stored as chunks.
- **`executor`** receives the registers' change notices and the completions of objects put
  many at once; it must outlive the adapters. The objects' must not run on the thread that
  calls them, which waits for those completions.
- **The calling thread.** The adapters wait for Dagda's blocking forms on the caller's
  thread, which must not be one of the node's io threads. Call `Indexes` from a thread of
  the host's own.
- **Leases.** `DagdaLeases` takes each lease with its own absence window, 30 s by default,
  so a lost writer's shards pass on after Dannan's `dead_after` and 30 s rather than the
  node's ten minutes. Every lease is in the scope given (`fintan`), named `fintan/{index}`
  (an index's record, while it changes) or `fintan/{index}/{shard}` (a shard's writer).

### A host's own leases

A host that already has a fenced owner for its data can be the lease. The mail host does:
an account's index is written under the account's owner and epoch, so waking it costs no
majority commit. Implement `store::Leases` so that:

- `acquire(name)` answers a `store::Acquired`: in `mine`, this node's `WriterLease`
  (`fintan/index/manifest.h`: holder bytes, an epoch that never goes back, and the claim
  time) when it holds the lease or has just taken it; while another holds it, `mine` is
  empty and `other` is that holder's lease when the host can name it (the library itself
  reads only `mine`; a server forwarding writes to an owner uses `other`);
- `stands(name, mine)` says whether `mine` still stands against the owner's record;
- `release(name, mine)` lets it go if it still stands.

The names asked are the two shapes above. Two holders may share an epoch until their views
fold; the manifests are keyed by epoch and holder, and Dagda's lease order (higher epoch,
then earlier claim, then lower holder) chooses the one that stands, so a stale writer's
late commit lands beside its successor's and is ignored.

## The document source

`DocumentSource::changes_since(index, cursor, limit)` answers the index's changes past the
cursor, in the host's order, at most `limit` of them, and the cursor that follows the last:

```cpp
struct Change { std::string id; std::uint64_t version; std::optional<schema::Document> document; };  // none: a remove
struct Changes { std::vector<Change> changes; std::string next; };
```

- **The cursor is the host's.** Fintan never reads, compares or orders it. It stores the
  cursor that follows the last change it flushed with every commit, and the next writer,
  on any node, pulls from there.
- **The empty cursor means everything.** From it the source answers every document the
  index should hold, which is how an index is built, rebuilt after a loss, or split. A
  host whose log is compacted answers it with a walk of its documents followed by its
  log's tail, its cursor saying which part it is in.
- **Fewer than the limit** means the source has no more now. A writer pulls up to
  `IndexesBounds::pulls` batches of `batch` in one tick, so one index cannot hold a tick.
- **Versions are the host's.** A lower version never overwrites a higher, an equal one
  replaces (a replay), and a remove keeps its version while the writer runs, so an older
  put of the id stays out. Replaying from an earlier cursor is always safe.
- **A source that cannot answer** throws `store::Unavailable`; the writer asks again at
  the next tick.
- **A document the schema refuses** (`schema::validate`, `fintan/schema/document.h`) is
  passed, and named in the tick's report, so one bad document cannot stall an index.

## Indexes and schemas

```cpp
schema::Schema schema({
    {.name = "subject", .type = FieldType::kText, .stored = true, .analyser = {.stemming = Stemming::kEnglish}},
    {.name = "from", .type = FieldType::kKeyword, .fold_keyword = true},
    {.name = "date", .type = FieldType::kTime},
});
indexes.create("mailbox-42", schema, 1);  // shards: 1 to 1024
```

- Field types: `kText` (analysed, with positions for phrases), `kKeyword` (one term,
  exact or folded), `kNumber` (a finite double), `kLong` (a 64-bit signed integer),
  `kUnsignedLong` (a 64-bit unsigned integer), `kTime` (milliseconds since the Unix epoch).
  Whole numbers are compared exactly, with each other and with doubles (`query::compare`).
  A whole field's values (a time's milliseconds included) come back as `std::int64_t`, or
  `std::uint64_t` for an unsigned long, in sort values, cursors, `Hit::fields` and `terms`
  keys; a number field's as `double`. A range's bound is a `query::Number` of any kind, and a
  NaN, there or in a cursor, is refused. Any field may be `stored`, kept whole for display. A text field's analyser
  (`fintan/analysis/analyser.h`): folding (on by default), English stemming, edge n-grams,
  and the token length (`max_token_length`, 255 UTF-16 units by default, 1 to 1,048,576): a
  longer word is cut, between code points, into pieces each at its own position.
- A term, keyword or text piece, is at most 32,766 bytes after folding
  (`analysis::kMaxTermBytes`, Elasticsearch's); a document holding a longer one is refused
  whole with `analysis::ImmenseTerm`, never truncated. A segment holding a term past 255
  bytes, or a field with another token length, is written in format 2; others stay format 1,
  so a node of an older release refuses only the segments it cannot read, and a search
  needing one fails visibly rather than answering short.
- Names follow Elasticsearch's index-name rules (`check_index_name`); field names are 1 to
  255 bytes, not starting with `_`; at most 1,000 fields; a document id at most 256 bytes.
- `create` answers false when this node already sees the index; `drop` removes its record
  and every register under its name in one commit, so the collector frees its objects.
  Both take the index's lease for the change and throw `store::Unavailable` while another
  node holds it.
- `list` and `schema(name)` answer this node's view.
- A schema only grows: `Schema::evolve` gives the next version with fields added, and a
  segment written before simply lacks them. `indexes.evolve(name, fields)` takes the whole
  field list, as an Elasticsearch mapping update gives it, and commits the next version
  under the index's lease when a field is new (none when nothing is; it answers the schema
  that stands). The index's writers take it at their next tick, so a host evolves before
  it hands over documents holding the new fields. Changing or removing a field is refused
  (`std::invalid_argument`): that is a new index and a switch.
- An index past `IndexesBounds::split_documents` live documents in a shard (1,000,000)
  splits that shard in two by rebuilding both halves from the source's empty cursor; the
  host sees nothing but the extra pulls.

## Driving the writers

```cpp
indexes.changed("mailbox-42");           // the host has new changes for it
const auto report = indexes.tick(now_ms);  // from the host's timer
```

- **`changed(name)`** says the source has changes for the index. At the next tick this
  node takes the lease of each of the index's shards it can, opens the shard's writer at
  its standing manifest, and pulls from that manifest's cursor.
- **Tell the node that writes.** A writer pulls while it has been told of changes and its
  last pull filled a batch. A node that cannot take a shard's lease, because another node
  writes it, forgets the notice, and the other node's writer does not hear of it. So the
  host calls `changed` on the node that writes the index: for a host's own leases, the
  owner's node, which is where its changes arrive anyway; for Dagda's, every node that
  may hold the writer, or the one that holds it.
- **`tick(now_ms)`** opens writers for the indexes changed, pulls, flushes when a writer
  is due, merges within the budget, builds and switches splits, and lets a writer go once
  it has had nothing pending, and nothing pulled or flushed, for `idle_ms` (60 s). `now_ms`
  is the host's clock; Fintan only compares it with itself.
- **How often.** A writer flushes once its oldest pending change is `flush.age_ms` old
  (1 s), or it holds `flush.documents` (10,000) or `flush.bytes` (8 MiB). Tick at least as
  often as the delay the host promises, less the flush age: every 100 to 250 ms keeps
  "searchable soon" near one second.
- **The report** (`TickReport`) names what the tick could not do: `unavailable` indexes,
  whose store or source did not answer, are tried again at the next tick; `unreadable`
  ones, whose record is not of its format, are passed until the host says they changed
  again; `refused` documents carry the index, the id and why. A shard whose manifest names
  an object the store does not return, opening its writer or in a running writer's merge,
  is `unavailable`, since its holders may only be away; searches of it throw
  `store::Unavailable`. It is asked again `missing_retry_ms` (1 s) after, the wait doubling
  to `missing_retry_max_ms` (60 s). Once `missing_ms` (5 min) has passed since it was
  first found so, its writer opens it afresh and pulls from the empty cursor, and the
  shard is in `rebuilt`: the host may log that its holders stayed unheard. A rebuild is
  only as whole as the source's walk: from the empty cursor your source must answer every
  document the index should hold, whatever it has trimmed from its log, and throw
  `store::Unavailable` for one it holds but cannot read now, never pass it over.
- **Lost leases.** A writer whose lease another node took, or whose index was dropped or
  made again, is let go without committing; its pending changes are the next writer's to
  pull again from the standing cursor.

A node that only searches need not tick; a node that may write must.

## Acknowledging

`committed(name)` answers the cursor of each shard's standing manifest, in the record's
order. Every change the source gave before a shard's cursor is committed and searchable,
if it is that shard's. The host acknowledges a change once every shard's cursor is past
it, in the host's own order of cursors; a shard's cursor is empty before its first flush.
A shard's cursor moves past every change pulled, other shards' too: a writer whose pulls
held none of its own commits its cursor alone once it has stood for the flush's age bound,
so a quiet shard does not hold back every acknowledgement.
The host may then compact its log up to there, as long as the empty cursor still answers
every document.

## Searching

```cpp
query::Request request{
    .query = {query::Match{"subject", "quarterly report"}},
    .sort = {},       // none: by score, best first
    .from = 0,
    .size = 20,
    .search_after = std::nullopt,
    .aggregations = {},
    .fields = {},     // keyword, number, date or boolean fields each hit carries
};
const auto results = indexes.search("mailbox-42", request);  // none: no such index
```

- The query (`fintan/query/query.h`): term, match, phrase, prefix, wildcard, regexp,
  fuzzy, range, exists, ids, and bool with must, filter, should and must_not. BM25 as
  Lucene's, over the whole index's statistics whatever its shards. Term, prefix, wildcard
  and regexp take `case_insensitive` (ASCII letters either case; a regexp's ranges are not
  folded, as Lucene 9's), and score 1 with it. A wildcard field (`schema::FieldType::kWildcard`,
  always stored) answers those four and exists, by trigrams then its stored values, with
  score 1; it is not sorted on or aggregated. What it costs: a wildcard of stars round
  exactly three ASCII bytes, with `case_insensitive` or with no letter in the three, is
  answered from the postings alone; any other leaf reads the value of each document its
  trigrams admit, so a longer literal narrows more and a literal under three bytes reads
  every value. `segment::Work` (`fintan/segment/searcher.h`) counts the values read.
- The request and results (`fintan/query/search.h`): sort keys, a window (`from + size`
  at most 10,000) or a cursor (`search_after`: the last hit's sort values and id), and
  aggregations (terms, histogram, date histogram, stats; each at most 65,536 buckets)
  over every matching document. Every order ends with the id, so a cursor is exact.
- `fields` names the columns whose values each hit carries (`query::Hit::fields`, one list a
  name, a keyword's distinct terms ascending, empty where the document has none), read from
  the segment for the window's hits alone, the first `from + size`, never every match
  (`segment::Work::fields_read`); a host that merges shards reads them on each shard. A text or wildcard
  field is refused. The server's `docvalue_fields` is this.
- A request the index cannot answer (a field of the wrong type, a pattern past its bounds,
  a window too far) throws `std::invalid_argument`, the caller's mistake.
- A search reads this node's view of the standing manifests, refreshed at each search, so
  a commit on another node is seen once this node's view has it (0.05 s or less on three
  in-process nodes; `docs/measurements.md`). The node holds at most `readers` indexes
  open (256), letting the least recently searched go.
- A host that spreads one index's shards over several nodes searches in steps
  (`fintan/segment/searcher.h`): each node `gather`s its shards' statistics for the query,
  the asker adds them (`Statistics::add`), each node gives its shards' `share` by the sums,
  and `segment::merge` makes the answer, the same as one search's score for score (a stats
  sum on a number field may differ in its last bits; a whole field's is exact). `gather` and `share` name the index's incarnation and
  shards; a shard not held, or whose manifest has moved on since `gather`, comes back in
  `missing` and has no part in the answer. Fintan does not carry the messages between nodes.

## Status

`status(name)` answers what the host shows in its admin screens (`IndexStatus`): per
shard its range, cursor, generation, live and deleted documents, segments, bytes, whether
a merge is owed, and whether this node writes it and with how many changes pending; their
sums; and the splits being built. Fintan gives each shard's cursor rather than a lag,
because only the host orders cursors: the lag is the host's cursor past the shard's.

## Errors

| Thrown | Means | The host |
|---|---|---|
| `std::invalid_argument` | the caller's mistake: a name, a schema, a request, a bound | fixes the call |
| `store::Unavailable` | the store or the source did not answer; nothing is known of what happened | tries again later |
| `segment::FormatError` | bytes from the store not of their format (corrupt, or a newer format) | reports it |

`tick` catches the last two itself and reports them.

## Costs over Dagda

Measured on three in-process nodes (`docs/measurements.md`): searches cost hundreds of
microseconds on small indexes and a few milliseconds on one of 16,000 documents. Waking an
idle index to write costs three of Dagda's round trips one after another (the shard's
lease, the segment, the manifest), about 225 ms there, so one node wakes some 4 to 8 idle
indexes a second; an index already awake keeps its lease for `idle_ms` and pays only the
segment and the manifest. A host with very many small indexes changing should supply its
own leases (above), and may lengthen `idle_ms`.
