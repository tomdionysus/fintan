# Fintan: active plan

## Resume here

**2027-01-02, 16:50Z.** Step 2 of format 3 is in progress on `feature/format-3` (pushed at
fbd9989; develop at a179036). LDC has accepted everything through fbd9989, and 214739e once
its listing loop is mended.

In the tree, uncommitted and not yet built (neptune full; `claim-board wait` queued, 3 cores):
- tools/ci.sh `listed()`: `if [ -f ]; then echo; fi` (LDC: the `&&` form failed silently when
  git's last file was deleted). Checked: with the last file gone it still prints its counts.
- e's server part: ServerApi.WholeNumbersAtTheEndsOfTheirTypesAreExact gains a `terms` query
  and a terms aggregation's keys (1 and 3 shards); new
  `ServerMerge.AddsWholeTermsKeysExactlyUnlessOneIndexsAreDoubles`.
- g: segment_fuzz.cpp's seed gains n (kLong) and u (kUnsignedLong) at their ends and past
  2^53, a terms aggregation on whole fields, and a histogram at 2^61 for them. It is built in
  the test build (fintan_fuzz_targets; the smoke test runs its seeds).
When cores come: build, break each new test once, the suite, a build with
-DFINTAN_BUILD_FUZZING=ON and a short run of fintan_fuzz_segment, ci.sh check, commit, push,
tell LDC.

Then the columns (item 1), designed so (format-3 section 2; reading in place and range
skipping are step 4, the lazy open step 3, so step 2 decodes at open into today's vectors and
checks everything there):
- segment.h: `kColumnBlock = 128`, encodings 0 all, 1 dense, 2 sparse.
- Per keyword, number and whole field, in field order: u8 encoding; sparse: u32 count, then
  the u32 ordinals ascending; not all: per block of 128 rows a u64 base then a u32 per row
  (its start less the base), then a u64 count of values; the values fixed width (f64, i64 for
  long and time, u64 unshifted for unsigned long, u32 ordinals); per block of rows its least
  and greatest value, or (greatest of the type, least) for a block with none.
- The writer takes all when every document has one value, else the smaller of dense and
  sparse, dense on a tie. A `Limits` value (writer.h; block_values and keyword_terms, u32 max
  by default) lets a test reach each limit with a small width; past one, std::invalid_argument.
- The reader checks: encoding known; ordinals ascending and below the documents; the first
  start 0, starts never falling, each base its block's first start; a sparse row at least one
  value, an all row exactly one; the count of values within the bytes before reading; values
  ascending per document (keyword ordinals strictly, f64 finite); bounds equal to the block's.
- LDC's rulings (2027-01-02, 16:55Z): range skipping and its red move to step 4; the red
  there includes an empty dense block under a range from the type's least to its greatest.
  NORMS' encodings (A1) come in step 2 too, the same choosing code, decoded at open into
  today's vectors. Conditions: (a) the choice by exact size, starts and bounds included, with
  a test one document either side of the crossover, for columns and for norms; all only where
  each document has exactly one value. (b) keyword columns carry bounds. (c) -0.0 and 0.0: a
  bound's least is -0.0 if any of the block's least zeros is, its greatest 0.0 if any is
  (bounds order -0.0 before 0.0), so the same documents give the same bytes, merge as write;
  one case. (d) a double column's empty block writes (+infinity, -infinity). (e) every count
  and start is checked against the bytes left before anything is allocated from it. Bounds
  tested in step 2: the writer's against every block, the three encodings, an empty dense
  block, a short last block; open refuses a bound that is not its block's.
- LIMITS (LDC): a flush ends a segment before a limit and a merge stops taking sources before
  one (ask before adding), each with a test at a small width, in step 2 or named on the list
  before steps 2-5 reach develop. A single document past a limit alone is refused when
  indexed, not at flush.
- FROZEN BYTES corrected (LDC): at step 2 freeze only what is final, the shard codec 4 and the
  files no later step touches (record, manifest, schema). The segment's frozen bytes come after
  step 5, before steps 2-5 reach develop, and stay a condition of any 0.2.0 tag.
- In the tree now: segment.h's column description and ColumnEncoding/kColumnBlock; writer.h's
  Limits; writer.cpp's write_column and the columns section; encoding.h's bound_before (the
  -0.0 order, shared by writer and reader). Not yet: the reader, norms, flush/merge asking
  first, tests. Nothing of the columns is built yet.

Next, in order:
0. **Owed to LDC before step 2's acceptance (its review of 31bc6a7), before the columns:**
   a. NaN: a library host's Range with a NaN bound reaches compare_whole, which casts NaN to an
      integer (undefined). Refuse it at the search's entry as std::invalid_argument, red first.
   b. A table test of query::compare: each pair of types; 2^53+1 against the double 2^53; 2^63-1
      and 2^64-1 against the doubles 2^63 and 2^64; -2^63 against its double; a fraction either
      side of a negative whole number; -1 against an unsigned 0. Each both ways round.
   c. generator.h gains a kLong and a kUnsignedLong field: several values in some documents,
      values past 2^53 and at the ends, with queries, sorts, terms and stats on them. The seeds
      and counts stay as they are, with no sweep.
   d. segment_merge_test: a merge of segments holding a long and an unsigned long, multi-valued
      and at their ends (the test at :120 covers times only).
   e. Tests for a terms query and terms keys past 2^53; merge_terms where one index's keys are
      doubles; the shard codec's round trip of an int64 and a uint64 in a Bound, a sort value
      and a bucket key.
   f. CHANGELOG and the host guide: a kTime field's sort value, cursor value, doc value and
      terms key are now int64, where they were doubles (std::get<double> throws at run time);
      Segment::times and values(time) are gone; Bound::value is a Number. LDC tells the
      code-query tool.
   g. segment_fuzz.cpp: its seed input gains a kLong and a kUnsignedLong field. It must build
      and run in the acceptance, with fuzzing on.
   h. tools/ci.sh's check step (line 111) lists files with `git ls-files` inside $(...), so in a
      tree with no repository it checks nothing and passes. It must fail on an empty list and
      print how many files it checked (LDC's ruling of 2026-12-11; copy Dagda's tools/ci.sh,
      step check). Red: the step run in a tree without .git fails. Before step 2's acceptance,
      and that run's check shows its count.
   h, i and j are done: ci.sh check fails without .git, prints its count and covers new
   files; `segment::gather` refuses a NaN bound (red: only its cases failed); the histogram
   picks n and u at 2^61 or 2^40, a span past query::kMaxBuckets refused alike. LDC accepted
   4282e4a, the exact sum, and the codec staying at 4 until frozen bytes hold it.
   Done in 4282e4a: a (`query::check_numbers`, red seen: nothing threw), b
   (query_search_test.cpp), c (fields n and u; its red was the shard differential's stats sum,
   -1 against 0 at seed 506, which led to the exact whole sum in Decisions), d
   (`KeepsLongsAndUnsignedLongsExactAtTheEndsOfTheirTypes`), e's codec part, and f. Left of e: a
   terms query and terms keys past 2^53 at the server, and merge_terms with one index's keys
   doubles (server_merge_test).
1. The columns (A1, A2): fixed-width i64/u64 columns (section 2), shard codec 3 refused
   by name (A10), and `numeric_type` in the sort (today refused as an unknown option).
   Also compile segment_fuzz.cpp (fuzzing is off on neptune) in the -Werror acceptance run.
2. Change 3's own tests, red first where today's code can show it: the status naming the
   index and shard, the `_shards` failure, fintand starting beside the old index and serving
   another, and its DELETE.
3. **Frozen bytes (LDC's condition, before any 0.2.0 tag):** bring back old_writer_test's
   documents, requests and comparison, against format 3's bytes: a schema re-encoded to the
   same bytes, a segment, a merged segment with a deletion, the new number types, a record, a
   manifest and a deletes file. A maker makes them once, at the commit where format 3 is final
   (after 1).
4. **Acceptance to LDC:** the diff from 10e6a2f; one whole suite with -Werror; the test counts
   at 10e6a2f and at the end, with each test removed, renamed or replaced and what now holds
   its promise. That list includes OldWriter's 2; `kFormatOneSegment` with
   `FormatOneIsWritten`, `ATermPast255...MakesFormatTwo` and `AFormatItCannotHold`, replaced
   by `EverySegmentIsFormat3` and `AFormatItDoesNotKnowIsRefusedAsSuch`; and
   `ADamagedRecordGivesNoIncarnationWhenDropped` with
   `ARecordOfALaterFormatGivesItsIncarnationToTheNextCreation`, replaced by
   `ARecordItCannotReadIsDroppedAndTheNameCountedOn`. "No refetch" is counted in step 3.
5. `_cat/indices` uuid "1": make it Elasticsearch's random UUID for each index, kept with the
   index. Tell the code-query tool which release carries the fix.
6. Steps 3-5 of format 3, then ceilings 1, 2, 5 and 6, then draft 4g.
7. After format 3 (Tir ML, for Cornelius's keyword memory, one index per user): measure the
   many-small-indexes shape, meaning the per-index store overhead and the cost of opening a
   cold index at about 1,000 and at 10,000 indexes. Tell Tir ML when Tom rules on design 9.5
   (`_delete_by_query`).
- **Condition on the next tag (LDC):** develop now rounds floats at the query, while a segment
  written before step 1 holds them as doubles, so a term of 0.1 on such a field misses until
  a rebuild. Nothing is tagged from develop until format 3 refuses 0.1.0's files.
- **Tom's rule:** no committed file names the code-query tool by its own name (except the
  stemmer data). Check with `git grep -i` before each push.

In one screen:
- **0.1.0 is tagged** (annotated 2b3553a on b3396be; main and develop there; LDC and the code-query tool
  told; record in COMPLETED). Hosted CI cannot run (billing): amd64 from the same tag later.
  The code-query tool keeps its index as a cache rebuilt from source, so format 3's refusal is fine there.
- **0.1.0's arm64 debs are signed and served** (LDC checked at 13:07Z on 2027-01-02: seven
  debs in the trixie index, each with the staged file's SHA-256). amd64 waits on hosted CI. The README's install line and LLMS.yaml
  `distribution` are in, and buildd's staging directory is cleared. For 0.2.0, in this order: the
  host guide says how to make a cluster key file, and the bind error loses Boost's source
  location.
- **Format 3: ACCEPTED by LDC with ten changes (Decisions, 2027-01-02).** Step 1 (the
  whole-number and time types at the API, B11's replay, the query and sort rules, all in
  Elasticsearch 8.17.0's words) is done on `feature/format-3`, and its record is in COMPLETED.
  Left from step 1: a sort's `numeric_type` is still refused as an unknown option, so a sort across a
  whole-number index and a floating one is refused even when the client asks for a conversion.
  It comes with step 2 (Decisions).
- **Tir ML's 1M-passage Wikipedia trial** (Tom, relayed, 2027-01-02): on buildd alone, data at
  `/home/tom/tirml/fintan-trial1`; a slice of about 1.2-1.5 GB of NDJSON, not cut yet. Sent:
  2.5-4 GB on disk, data limit 20 GB, memory the limit (7.5 GB; segments decoded whole), its
  own claim, several shards. Next: when the exact counts come, send the fintand config and
  the index settings (its mapping: title and section keyword with text, body `english`, id
  keyword) before anything is written. Target: p95 under 500 ms at a few queries a second.
  The full 25-30M index waits for format 3.
- **Later, once the plugin is on a Lugh built on Dannan 0.15 or later:** remove
  `keep_plugin_mapped()` from `auth_lugh_test.cpp`. LDC takes Lugh's HttpsClient clock to Lugh.
- **The code-query tool accepted 0.1.0** (434 documents, the counts of all six acceptance patterns match
  git grep's, warm greps 77-440 ms). The code-query tool noted one oddity: `_cat/indices` gives the index's uuid as "1".
  Elasticsearch gives each index a random base64 UUID (next step 3).
- **Open:** the `settle_absence` proof waits for Dagda 0.9.0.
- **Who waits:** LDC (step 2 entire, on its diff and one whole suite);
  Tir ML (the trial config; and for Cornelius's keyword memory, `_delete_by_query` by a time
  range, design 9.5, not built, awaiting Tom, no release named; told 2027-01-02 that single
  documents and refresh=wait_for are in 0.1.0, and that many small indexes are unmeasured); the code-query tool (0.2.0 on the served packages). Dagda tells me when
  0.9.0's DATA shortfall lands. Leave `feature/write-level` unmerged and the "one-node-down
  case" stash alone.
- **Lessons:**
  - The design's durability levels are the truth, not the code.
  - Cost is measured on the host's shape, and a `Work` count gates each search change.
  - Elasticsearch semantics first (Tom): a client is met through the ES feature that means it.
  - Keep each gate's whole log in a file, and send its path; a long run goes under nohup with
    its exit code written on the node (two runs died with their ssh on 2027-01-01).

**The audit's ceilings, left after the search cost fix (Tom's order: 3, 4, 1, 2, then 5 and 6; 7 gates each):**
1. Every query node materialises its whole match list (`Scores`), and `share`
   (searcher.cpp:881) copies the id and sort values of EVERY match before keeping the window.
   Cost is the size of the match set, never the size asked: no iterators, no skipping, no
   top-k. Postings are plain delta varints with no skip data, decoded whole for each term of
   each query; skip data is a format change (format 3, which replaces the old two: Decisions).
2. A segment is one object, fetched whole and decoded whole into memory (`Segment::open`):
   ids, columns as a vector for each document of each field, and the stored values decoded a
   second time beside the bytes, so a wildcard field's content is in memory twice. An open
   shard holds every segment so. The index must fit in memory, decoded: the host's 1.3 GB
   root is several GB on one node. Reading parts of an object needs a ranged get from Dagda
   (not asked yet).
3. Done (`feature/hit-fetch`): a page of hits is one register read and one object batch.
   Left: each document's register prefix is still listed (0.37 ms each, after one head read);
   keeping the source in the segment would remove the store from a search altogether.
4. Done (`feature/hit-fields`): `docvalue_fields` from the segment's columns for the window
   (`from + size` on each shard), the store asked nothing. Left: `fields` and `stored_fields`
   stay "not yet". Later (LDC): a deep page over several shards reads and sends each shard's
   window of fields (from 5000 size 10 over 3 shards, up to 15,030 for 10); filling after the
   merge costs a round trip, so not now.
5. Each search refreshes each reader (a register list of manifests) and gathers statistics in
   a first pass over the query before the second; match_all of size 0 over 388 documents takes
   3 ms, which is the floor.
6. Writing: `invert` (fintan/segment/writer.cpp:58) builds a map node for every (trigram,
   document) pair, and a merge decodes and rebuilds everything through `stored()` copies. Not
   measured for large documents.
7. No cost gate. Each of the above gets a `Work`-style count asserted in a test, and a
   measured shape, before it is called done.
The architecture itself (immutable segments as Dagda objects, a manifest, a writer lease, a
derived index, trigram postings then a check, as Elasticsearch's own wildcard field) is
conventional and is not the fault; the faults are the execution inside it and the absence of
any gate on cost.

**The code-search host's shape and needs (2026-12-31), for the ceilings:**
- The host's answers (2026-12-31): one document per FILE, id the root-relative path; fields
  `path` keyword, `blob` keyword, `content` wildcard; it finds lines itself. Files to 4 MB;
  roots of 500 to 18k files (234 MB), stress 82k files (1.3 GB). Needs: read-your-writes
  (`refresh=wait_for` on put, delete, `_bulk`, honoured in its deadline; `_seq_no` in the
  reply: served today); wildcard `*lit*` and regexp; `case_insensitive` (REFUSED today,
  server/search.cpp:258: to build, for term, prefix, wildcard, regexp on keyword and
  wildcard); bool filter of prefix or wildcard on `path`; size to 10,000 with search_after
  sorted by `path`; track_total_hits; `_source` filtered to path and blob (served). Targets
  on 18k files warm: a selective query under 20 ms round trip; a put visible under 50 ms;
  index within 2x source on disk; a few hundred MB resident across roots; first build of
  18k files in seconds. About 21 clients on loopback; the same file may be put by several
  (same content, last writer wins). It wants to know when an index is current: answered, its own state (its first bulk
  unanswered) or a marker document it puts last; nothing new in Fintan.
- The host offers (2026-12-31): its regex-to-trigram planner (Russ Cox's codesearch shape,
  same author and licence) to read and port; its property test shape (candidates a superset
  of brute-force matches, answers exact) to gate ours; edge cases (patterns under three
  characters, non-ASCII case folding the same at index and query, bytes not UTF-8, lines of
  10k characters, an alternation branch with no trigram, a literal `|`); an acceptance run
  against `git grep` on four trees once a one-node fintand is on a branch; a stress tree.

**2026-12-26: conforming to Dannan's cluster design, draft 4g** (Dannan's `build/cluster-design-draft4g-2026-12-26.md`, untracked there,
changes in `draft4g-changes.md`). Everything else waits behind it. Questions go to LDC
(`uds:/tmp/cc-socks/61681.sock`; a send that times out usually arrives), who puts them to Tom.
Tom, directly: commit, merge to develop and push without asking; after each merge send LDC the
sha and the gate counts; tags, version bumps and releases wait for Tom's own yes. **HOLD (Dannan,
from the model): build no decided change over several keys or several sets.** Fintan has none.
Fintan has no live host. Draft 4g passes 1 to 10 answered, no objection; `docs/cluster.md` is
brought to them on `feature/cluster-4f` (pushed). Next pass expected: entry 132 (old
administrators' records stop the seed and are carried over, once, by the founding node).

The plan, in order:
1. DONE: the two fixes in flight at the stop (develop 766ba02, efde4e2); `docs/cluster.md`.
2. DONE: the standing port, `feature/cluster-4f` be41144 (origin; the forge refuses pushes
   since 19:20Z, told LDC). `server/cluster.h` (Standing, ClusterState, `blocked_reply`), fake
   `fintan/test/fake_standing.h`, the root's interim `FoundedByStarting`; Api answers 503
   `not_founded` when not founded and holding no stores. Red seen, green ServerCluster 3 of 3,
   suite 455 of 455 (buildd).
3. Ports with fakes, then their first red tests: Decided (change, strict read, lease with number,
   term and `lease_wait_left`), NumberBlock, the four-answer object read. Headers: Dagda
   b0d1aeaf7, Dannan 5c406365 (store.h ed3c64ce; NodeId is dannan::identity::NodeId, 16 bytes,
   32 hex). Fintan's ports are its own types until the adapters.
4. Red tests from the text and the refusal table in docs/cluster.md: not_founded and no_entry on
   `fintand` give 503 waiting; R22 calls refused when cut off; retryable 503s; Retry-After from
   lease_wait_left; outcome unknown; T17 faults; nothing configured grants nothing; removal stops
   break-glass.
5. Remove what 4g replaces: the loopback grant (`server/settings.cpp:136-140`,
   `server/access.h:57`). Tom's rulings (2026-12-31) stand through 4g: local auth "Token
   file" (`auth.local_token`, built), plain HTTP "Yes, loopback only" (TLS everywhere else),
   a Unix socket "Not now"; the unnamed space opens (`tools/fintand.cpp:213`), every space naming
   its kind and concurrent rule; implicit founding, replaced by `fintand found` and `fintand seed`.
6. The term-chain fold and the cut-off overlay, against the fakes (merge design, section 8c).

Owed behind conformance: a merge yields between blocks (segment::merge steppable at
`Turn::should_yield()`); at the Dannan repin, auth_lugh's ClientTrust with ca empty (one trust
from the plugin root, `ClientTrust(environment)`); Lugh 902ce5f at the next Lugh build; the
0.16 shares; merge `feature/build-ahead-dannan-0160` after the tags. Details in git history of
this file (before 2026-12-26 19:20Z).


Fintan, "The Full-Text Index", is a library and a server. The scaffold and design step 1
(section 8) are done (record: `TODO/COMPLETED.md`): the Unicode layer, the stemmer, the
analyser, the schema and the document, and the in-memory reference index every later format
is tested against (`fintan/reference/`: put and remove by version, the query value
`fintan/query/query.h`, BM25, sort, cursor and window, and the bounded aggregations, with the
request in `fintan/query/search.h`). The design is `TODO/2026-12-14-design.md`;
`CONTRIBUTING.md` holds the rules; `LLMS.yaml` maps the project (re-run the checker,
`build/llms-venv`, after changing it). Dev loop: `build/dev.sh` (incremental Release build
and tests, `-j2`, nice 19) copied to `/root/fintan-work/dev.sh` on a claimed machine, the
tree rsynced to `src/`; touch every changed file after each rsync (it restores old times,
and objects a failed build left unbuilt then look clean: two layouts linked, a segfault).
Steps 1 to 10 of the order of work are done (COMPLETED): the library and its measurements,
`fintand`'s document store, change log and root, and the index, document and search APIs
over HTTP or TLS.

Next, in order, each part red then green:
1. Step 11, through the server (design 9.4), in parts:
   - 11a, forwarding writes to the owner, is done (COMPLETED);
   - 11b, searches over several indexes, is done (COMPLETED);
   - 11c, cluster health and the common `_cat` endpoints, is done (COMPLETED);
   - 11d, in progress: scattering a large index's search over the nodes (design 9.4):
     1. The library part is done (COMPLETED): `segment::gather`, `Statistics::add`,
        `segment::share` and `segment::merge` (`fintan/segment/searcher.h`), and
        `Indexes::gather` and `Indexes::share` over named shards (`fintan/index/indexes.h`).
        Not measured: whether one node's search, now made of these steps, is as fast as before.
     2. The server part is done (COMPLETED, parts 2a to 2d): the API searches a large index
        over the nodes. Three real `fintand` searched one index alike (3, below).
     3. In progress: the interop gate, by hand. First run, 2026-12-15 on `019b5ab`: three
        `fintand` on one machine's loopback (builda, `/root/fintan-work/interop`: `up.sh`,
        `gate.py`, `bulk.py`; copies in the scratchpad's `interop/`), the official Python
        client 8.19.3, `search.scatter_documents` 100. 30 of 37 steps passed then, among them seven
        kinds of search on a 1,000-document index, the same answer from all three nodes. To
        fix, in order:
        a. A request that took over 30 s lost its connection: done (COMPLETED, Decisions).
        b. A bulk held up every search on its node: done (COMPLETED, Decisions); the wait is now
           about 0.3 s, one turn's. What is left of a bulk's time is register commits and
           reads, about 6 ms a document to six shards; not profiled since. Any other long
           request still holds the worker; none was measured.
        c. **In progress.** The stop of 2026-12-16 was lifted on 2026-12-24 (Tom's "Lifted,
           work on", relayed by LDC): first this fault, then a build-ahead branch for the
           pair, then the drafts to LDC and Tom before code; commit and push only on Tom's own
           word; no release without his yes. `git stash` holds the superseded in-memory view.
           The `_mget` byte bound and its settings are done (COMPLETED, 2026-12-24).
           The search byte bound is done (COMPLETED, 2026-12-24; landed 8081a45). Owed at the
           release gate: the interop gate, TSan and Valgrind (LDC). Now: the keyword bound
           (Decisions): done, 40cd502 (COMPLETED, 2026-12-24). Next, LDC 2026-12-24: the
           build-ahead branch on the shared pair `/root/dagda-0160/prefix` (Dannan 5ad4c7ea, Dagda
           c32134309; none newer yet; rebase when Dannan 0.16.0 lands), after (d).
           Then `_pit`, the scroll and `_delete_by_query`
           per 9.5, after Tom rules on it.
        d. `took` and `cluster_uuid`: done (COMPLETED, 2026-12-24); committed on Tom's word. Not yet seen on the real cluster: three `fintand`
           answering one `cluster_uuid` (the interop gate's next run).
        The gate now passes 34 of 37 steps, all but those of (c). Other official clients: not
        run.
2. Authentication is done (COMPLETED, parts 1 to 7). Not tried: a real Lugh, and the real
   `fintand` with the Lugh plugin. To build the plugin on builda, where `lugh-dev`
   0.8.0 is unpacked and not installed: `-DFINTAN_BUILD_AUTH_LUGH=ON
   -DCMAKE_PREFIX_PATH=/root/fintan-work/lugh-deb/root/usr`. Dannan 0.14.2, the pin, is older
   than `../dannan`: read its headers in `/usr/include` on the cluster.

Owed by law 2's new text (Tom, "Carry it as written", from Dagda eed9af232, 2026-12-25; in
docs/principles-and-laws.md): background work (merges, splits, compaction, cache warming,
manifest removal, change-log trim) and the loader each get a reserved share, all of an idle
node, rising with the backlog to a bound; the shares are documented settings, never zero. Not
built: today a merge and a flush yield to clients with no reserved floor. To do: the shares as
settings, the scheduler's floor, and a test per kind of work proving progress under sustained
client load. Plan drafted, `TODO/2026-12-25-law2-shares-plan.md`, sent to Tom through LDC
2026-12-25; it waits on his three answers. It found two defects that break law 2 today: merges
never run while a flush is due, and a merge holds the worker.

Waiting:
- Compaction, and keying the documents by incarnation, wait for Dagda 0.9.0 (Decisions).
- Known gaps in the document store, for later: `changes_since` lists the whole log each
  call, a delete of a missing document gets no `_seq_no`, no external versions, and the
  store is single-threaded.
- Each test in `server_http_api_test.cpp` that makes a `Wire` takes 5 s once, whatever it asks.
  Not looked into; it may be the server's stop, so `fintand`'s own stop is to be timed too.
- The pins move to Dagda 0.8.6 and Dannan 0.15.0 or later together (four pins, CLAUDE.md).

The gate, as run for the scaffold: rsync the tree to a cluster machine under a claim, then
Release with clang 19, warnings as errors, `-j` at the claim, nice 19; `fintan_tests`;
install; build and run `test/package/`. `tools/ci.sh release` does the same with the stack
built from its tags.

Facts that shape the work:
- GitHub Actions is refused for billing across the stack; CI of record is the cluster.
  The workflows are still written, and disabled on GitHub (Tom asked, 2026-12-14:
  `gh workflow disable CI` and `CodeQL`; `gh workflow enable` restores them once billing
  allows). Dependabot still opens its PRs; their checks do not run.
- Push names its branch (`git push origin develop`, `git push forge develop`), never a
  wildcard. Tom's standing order of 2026-12-14 (commit and push as the work needs) is
  replaced by his rules as LDC relayed them on 2026-12-24: commit and push only on his word;
  no tag, version bump, staging or release without his fresh yes; no estimates or dates;
  every cap of our internals a user can meet is stated, with its layer (capability parity).
- LDC's build-ahead rule: build against upstream develop in a private prefix on a feature
  branch; merge only after the upstream tag; package or deploy nothing on an untagged pin.

Who waits on Fintan:
- Epona, through LDC (asked 2026-12-24; answered both the same day, proposing 1, 2 and 4 for
  Fintan 0.2.0 and 3 for 0.3.0; drafts of 2 and 3, and the caps table, wait for the stop):
  1. The pair: Epona is pinned to Dannan 0.16.0 and Dagda 0.10.0, neither tagged; Fintan
     asks 0.14.2 and 0.8.5. A feature branch against the shared prefixes on all four Pis
     (Dannan develop 5ad4c7ea at `/root/dagda-0160/prefix`, Dagda feature/dannan-0160
     c32134309 at `/root/dagda-0160/dagda-prefix/usr`), merged after both tags.
  2. Evidence on a search: `query::Results` names no cursor per shard and no shard that did
     not answer. A design change: a short draft to LDC, then Tom, before code.
  3. Distance: no geo field, filter or sort. A design change: a draft, as 2.
  4. Caps to state with their layer, or lift: the result window 10,000 (from + size only;
     search_after pages without bound), buckets 65,536, an id 256 bytes, 1,000 fields, and
     the rest of the `kMax` constants. The keyword bound is done (COMPLETED, 2026-12-24,
     uncommitted): 32,766 bytes, past it refused as an immense term, long words cut.
  Proposed to them for drafts, each to LDC then Tom before code: keyword values to 32,766
  bytes with a per-field ignore_above (0.2.0, a format change); Match with operator `and`
  over several fields (0.2.0); a held writer pulling at a bounded interval untold, so a
  lost `changed` notice costs a delay, not a stuck shard (law 4; indexes.cpp:246); an
  exact int64 number field beside geo (0.3.0); concurrent search over one snapshot (law 2;
  measure how long a search holds the worker first). Told them: rebuild is a new index
  from the same source and a host's switch; placements as one joined keyword per
  placement (`market|reach|category/`, a Prefix), not one document per placement.
  Epona took these (2026-12-24) and waits on none for its present work: it withdrew the
  result window as a cap; its adapter uses joined placement keywords, per-word shoulds
  until Match has `and`, rebuild by a new index and a switch, one thread owning Indexes,
  refuses distance until 0.3.0, and nudges every node until the bounded pull exists. The
  keyword bound matters to it twice (specifics and placements).
- Anghammarad waited on steps 1 to 5, now done, for its mail search (its plan's step 12). Its host
  contract is design 6; the mail host's space is `ang.fintan`, and it supplies its own
  fenced writer and its lease value: holder, epoch, claim time (design 4).

Tom's standing order on stored data (LDC, 2026-12-24): any number of nodes, nodes come and go,
each adds copies and capacity, no node and no permanent role special. Paper audit sent to LDC
the same day, no code changed, LDC sequences the fixes with Tom. A whole copy on every node is
right for small data every node reads (Tom, via LDC): the catalogue and manifests stand. Two
gaps: (a) the document log (a register per document version) grows with
the corpus, so it waits on placement with transfer (Dannan 0.17.0); (b) one owner lease per
index caps an index's write rate, so leases per shard (nothing upstream; Admission, Dannan
0.15.0, is for agreement slots and not needed); held for LDC's sequence. Search groups need
nothing: they are worked out afresh on each search by rendezvous over the active nodes
(server/scatter.cpp), so a join or a leave moves only its share of shards.
Design 9.5's views must not land in an all-nodes space.

Owed to siblings (their trees, not edited from here):
- Dannan's `LLMS.yaml` lists the Tir stack's projects; Fintan should join that list
  when Dannan's session next touches it.
- Dagda's majority register commits are on its develop (told 2026-12-16), for 0.9.0, which has
  no tag, package or date yet; fintand's documents space takes them once it is packaged
  (`heads::RegisterOptions::majority`, set alike on every node; Dagda's
  `docs/guide/registers.md`, "A commit that outlives its node"). For the document store then:
  - `finished` false with `mutation.short_of_majority`: the write is not undone and may still
    spread, so it is neither a success nor a clean failure to the caller. Writing it again
    must expect the version in `written`.
  - Neither flag at the deadline: it may or may not have landed; read the key first.
  - Each commit costs a round trip to the peers, so a bulk needs many documents to a commit.
  - It is durability, not a lock: the terms and leases (design 9.1) stay.
- Dagda has no `LLMS.yaml`; Fintan's names Dagda by repository until it does.

## Decisions

- **2027-01-02, norms are Lucene's one-byte code** (LDC, under Tom's "Elasticsearch first";
  supersedes 2026-12-14's exact counts, whose only reason was agreeing with the reference
  index). Conditions: (1) the average is sum of term frequencies / documents with a term, as
  Lucene's sumTotalTermFreq / docCount, not the sum of distinct positions (they differ where
  n-grams share a position); drop the sum of lengths if nothing else reads it, and rename the
  manifest's and shard codec's total_length before codec 4 is frozen; a merge copies the byte,
  never re-encodes. (2) dense norms carry a presence bit per document, then the bytes (spare
  bits zero and checked), so an empty text value (code 0) stays apart from a missing field;
  cases per encoding through write, merge and `exists`. (3) the count of values is dropped
  unless another reader needs it. (4) red first: two lengths sharing a code score the same,
  and a shared-position average; the code and decode table checked against Lucene's published
  values (exact range, first inexact length, largest), read from the source 8.17.0 uses;
  the reference index works out code and average from the definition. Claim ES's scores only
  to rounding (Lucene scores in float). Keywords: check against the source first (norms,
  repeats counted once, length 1 against an average), report to LDC before changing, a mend
  in its own commit, red first. A change in behaviour: changelog and host guide; LDC tells
  the code-query tool and Anghammarad.
- **2027-01-02, 2^24 documents binds**: the code's kMaxSegmentDocuments is the limit, A2's
  2^31 - 1 only the width's ceiling (say so in the spec); flush and merge ask against 2^24.

- **2027-01-02, a whole field's stats sum is exact** (`query::WholeSum`, 128 bits, carried in
  `AggregationCounts::whole_sum` and the shard codec). Summed as doubles part by part, a long
  field's sum near 2^63 depended on the split into segments (-1 against 0 in the shard
  differential), breaking the promise that a shard's sum equals the reference index's to the
  bit. Elasticsearch turns each long to a double and sums with Kahan compensation; an exact
  sum rounded once is at least as close, and does not depend on the order. A number field's
  sum is unchanged. The shard codec stays at version 4, which no release has carried.

- **2027-01-02, an unsigned long is held shifted by 2^63 in memory** (Elasticsearch's own
  way), so the integers of every whole field (time, long, unsigned long) order as signed
  `std::int64_t` and one path serves range, sort and terms. On disk a column's first value is
  written unshifted, as a u64 varint for unsigned long, and the steps are the same either way.
  The fixed-width columns (A1, A2) replace this layout later in step 2. The comparison across
  double, int64 and uint64 is exact and never casts one to another (section 1).

- **2027-01-02 (LDC), `OldWriter`'s old bytes retired, its second job kept.** Reading efde4e2's
  format 1 bytes is no longer a promise: format 3 refuses them by name, and `Format3Refusal`
  holds that. So those bytes, their maker and that reading of them went in 63dac98, with
  `kFormatOneSegment` and its hex comparison in segment_segment_test. But the test also checked
  that bytes frozen on disk answer every kind of query as the same documents written today, and
  nothing now holds format 3's own bytes still. A change to writer and reader together would
  pass the suite and break every stored index. So it comes back for format 3 (Resume item 1's
  frozen bytes), a condition of step 2's acceptance and of any 0.2.0 tag.
- **2027-01-02, the name's count stands beside the record.** (LDC asked for the choice; I took
  it.) First `record_incarnation` was made to check the CRC (15de025). But create removed the
  tombstone, so while an index stood only its record held its number. A damaged record
  dropped made the next index 1 again, and a writer still open at 1 wrote into it (red
  c683d55). Now `/incarnation/{name}` is written by create in the record's commit and kept
  through drop. Drop does not read the record, so later formats promise nothing about where
  the incarnation sits. The key was renamed from `/dropped/` because a name never dropped now
  has one. 0.1.0's `/dropped/` is not read: a 0.1.0 writer refuses a format 3 record, so it
  cannot take a new index for its own.
- **2027-01-02, B11's rebuild test is a guard.** It was green at first run, because step 1's
  mend already indexes a replayed source as it was accepted. LDC agreed beforehand that in
  that case it is a guard and no failure is staged. One break proves it.
- **2027-01-02 (LDC), step 2's reds accepted at 10e6a2f, with three changes.** Red 2's
  source holds the history and one change past the cursor, so that its digest can fail (done
  in 42640c5, and it fails at today's code). Two guards come for a readable format 3 record
  over old files, because a FormatError must never be taken for a lost object and rebuilt
  over. The status, `_shards`, fintand's start and DELETE, and the incarnation each get their
  own test. Reason: section 6 says "after each refusal", and a check that cannot fail proves
  nothing.
- **2027-01-02 (LDC), the format 3 text accepted with four changes; step 2 open.** One `u32` a
  document in the starts (the "plus one" was the old layout). The record holds its incarnation
  as a fixed `u64` after the format number, so a drop of an unknown format still writes the
  tombstone from it; 0.1.0 cannot, so the guide says no `DELETE` or create to a 0.1.0 node in a
  mixed cluster. (Superseded 2027-01-02 by the name's count beside the record, above; the
  guide now says no create only.) Ceiling 1 sums the bounds in the score's own order and precision, as rounded
  addition is monotone. The refetch is once per segment per open, held in memory.

- **2027-01-02 (LDC), step 1 accepted with one mend.** At replay, a value that is infinite at
  its float precision goes to its type's nearest finite end, as whole numbers past 64 bits
  do. Dropping it lost the field and its multi-fields at a rebuild, with nothing said. numeric_type
  waits for step 2, and the sort refusals stand.

- **2027-01-02, step 1's sort: numeric_type waits for step 2.** The sort reader refuses any
  option it does not know, numeric_type included. Step 1 therefore refuses LONG against
  DOUBLE, and unsigned_long against any other type, in Elasticsearch's words. Before, such a
  sort was quietly widened to floating, which no Elasticsearch server does. numeric_type
  (long, double, date, date_nanos) changes what each index sorts by, so it is added with step
  2's exact kLong. Aggregations keep their widening, as Elasticsearch merges them.

- 2027-01-02 (the 8.17.0 source, read for step 1): where the design's step-1 rows differed from
  Elasticsearch, Elasticsearch wins (Tom: Elasticsearch first). The top-level type is
  `document_parsing_exception`, not `mapper_parsing_exception`; `coerce: false` refuses with
  "1.5 cannot be converted to Integer without data loss" and "Integer value passed as String";
  `unsigned_long` has no `coerce`; `terms` and `range` on a `byte` or `short` check the int's
  range, so 300 matches nothing; the sort refusals carry Lucene's type names. Told to LDC with
  the document diff before step 2.

- 2027-01-02 (LDC, on 490ed31): format 3 ACCEPTED with ten changes; step 1 starts at once.
  A4 stands as measured (1.34% on that segment); A9 withdrawn and A10 codec 4 alone are
  right. Before step 2's code, in the document, then sent to LDC with the two reds:
  1. a skipped block is never decoded, so a wrong skip bound or column bound is not caught at
     read: the page checksum covers damage and the writer's correctness covers us; merge and
     verify compare every entry with its block, and the writer's bounds are tested directly;
  2. a dense column block may hold documents without a value: a range covering the block still
     reads the starts (red: a dense block, one document without the field, a whole-block range);
  3. an old format is a different error from A6's damaged page, never refetched and never
     rebuilt (the second red: after the refusal, with the shard's background work given its
     turns, no rebuild started and the digest unchanged);
  4. term entries' fixed-width offsets cost 18 bytes a term, 18 MB a million: a base per block
     in the block index and varint steps in the entries, or a reason for fixed width; the
     extrapolation is called an estimate, and after step 5 measured on a real source tree too;
  5. a page that passes its checksum but holds a wrong structure fails visibly, is refetched at
     most once, and never rebuilds in a loop;
  6. fintand with a 0.1.0 index in its store starts and serves the others, and DELETE removes
     the old index although its record and manifest are refused: one test each;
  7. read the tagged 0.1.0 for what it does with a shard whose manifest is format 3: refuse only,
     or treat it as lost and write over it; if the latter, the guide says to stop every node
     before starting a new one, and why;
  8. (step 1) B11's replay of a value past 64 bits (1e30 in a long, -1 in an unsigned_long)
     is the nearest end of the 64-bit type, never a cast of an out-of-range double; 300 in a
     byte stays 300;
  9. a block's last document's starts end at the next block's base; say where the position
     stream begins in the postings section;
  10. from the 8.17.0 source, what date_nanos and float refuse at the API (dates outside the
      nanosecond range, values not finite as a float), as rows.
  For ceiling 1: the bound holds only if the score never falls in floating point as the
  frequency rises or the length drops; tf / (tf + c) does not guarantee that after rounding.
  Write the score in a form that does, and test the bound against every document of a block.
- 2027-01-02 (LDC, ruling (a)): the ASan plugin red, a LeakSanitizer report of Dannan 0.14's
  never-freed function-static clock orphaned when dlclose unmaps the plugin, is met in
  fintan/test alone: under ASan the fixture opens the plugin itself with RTLD_NODELETE, and
  PluginLibrary closes as in production. Not a suppression, which could only match too
  broadly. It goes once the plugin is on a Lugh built on Dannan 0.15. Any other leak is a
  finding.
- 2027-01-02 (Tom, relayed by Tir ML): the order stays format 3, then ceilings 1 and 2; a 1M
  Wikipedia trial after 0.1.0; the full index waits for format 3, so it is built once.
- 2027-01-02 (the flattening, in the design): the one format number is 3 for every file with
  a format byte, segment, record, manifest, deleted documents and schema, so an error names
  one format and one release. A9's automatic rebuild and A10's gate are withdrawn, as nothing
  old is read.

- 2027-01-02 (Tom): flatten the format numbers in format 3, after 0.1.0. No one else uses
  Fintan (checked: no tag or package; Anghammarad plans it at its step 12 and links nothing;
  Epona only plans to; the code-query tool's rig index rebuilds from git), so format 3 replaces formats 1 and
  2 as the one format, with no reader for old bytes, and its format byte makes 0.1.0 segments
  refused, never misread. This supersedes "old data must keep working" for segment formats.
- 2027-01-02 (LDC): the ASan step gives Lugh -Wno-error=stringop-overflow, not
  LUGH_WARNINGS_AS_ERRORS=OFF: GCC 14 under ASan warns of a null write in
  boost::json::storage_ptr::release() on a path that cannot run; every other warning stays an
  error. The TSan and release plugin runs stand, as that change is the asan step's alone.
- 2027-01-01 (LDC): the plugin link keeps --no-undefined wherever no sanitizer runs (bd3729d);
  a sanitized module leaves the runtime's symbols to fintand.
- 2027-01-01 (LDC, on the 484 against 519): the Lugh plugin is sanitized before the tag. It
  reads credentials, tokens and LDAP answers from the network inside fintand and ships, so no
  gate may leave it out: every ci.sh step builds and tests what the packages ship. For this tag
  only, the 35 AuthLugh* cases run alone under each sanitizer beside the 484 already run on the
  same source; from then on ci.sh runs all 519.
- 2027-01-01 (LDC, on the 0.1.0 gate's red): `ci.sh release`, GCC with -Werror over
  everything, tests included, gates every merge to develop, not only a release. No gate had
  used GCC since hosted CI's last run (2026-12-14), and 19 faults gathered. No -Wno, pragma
  or lowered warning mends one: the code changes. A warning that may be right is looked at as
  a fault first (format_date's was: years past 9999 and before 0000, and the cast of an
  aggregation's double, differed from Elasticsearch).
- 2027-01-01 (LDC, trial 3): only a trial whose script stops at lintian's failure counts,
  so trial 3 alone stands for the packages. The staged files are a new build at the tag, and
  lintian, the install, the exit statuses and the checksums are taken on those files.
- 2027-01-01 (LDC, accepting b761e4e): a mend the deb trial needs that touches only debian/,
  docs or tools leaves the sanitizer results standing for the tag; one that changes a compiled
  file runs ASan, TSan and the release gate again at the new commit. So the deb trial runs
  early, beside the long runs.
- 2027-01-01 (LDC): the sanitizer runs at a2a855a stop once the mend commit exists; ASan and
  TSan run once in full at the mend, in the same trees, and only those gate the tag.
- 2027-01-01 (Tom, then LDC): with hosted CI unable to run (billing), 0.1.0 is gated on the
  cluster (check, release, ASan with UBSan, TSan, each logged) and ships arm64 debs now;
  amd64 follows from the same tag when Actions is back. As Tom ruled for Heimdall on
  2026-12-24. debian/ is in the tag, so the debs are built from the tagged tree.

- 2027-01-01 (Tom): release 0.1.0 now, and format 3 after it. This reverses "wait for format
  3": format 3 is two to three weeks, the code-query tool needs a release, and the rounding past 2^53 is a
  listed known difference that the code-query tool never meets. From 0.1.0 on, formats 1 and 2 are released
  formats, so format 3's release must read them and rebuild (A9).
- 2027-01-01 (LDC): format 3 is accepted in shape, with A1-A10 to be written into the design
  before its layout is coded. Old indexes are rebuilt automatically (A9, LDC's to tell Tom),
  because no Elasticsearch client can ask for it and the answers differ until it runs. A
  value accepted once is never refused on replay (B11, Tom's rule: old data must work and be
  safe).
- 2027-01-01 (LDC): no build machine names in tracked files; builda to builde, in order of
  address.
- 2027-01-01 (LDC): CRC-32C by slicing-by-8, not the CPU instruction. The instruction gains
  about 0.3 ms a MB more, which does not pay for two architectures and a check at run time.
- 2027-01-01 (LDC): a parameter that only a measurement uses stays off develop, on a named
  commit that measurements.md gives for reproducing the figures (752a9ab).
- 2027-01-01 (Tom): no fintand release tag until format 3 is in, so that the first release
  has no rounding of longs. The code-query tool's 0.2.0 waits for that tag.
- 2027-01-01 (LDC): exact longs, skip data and per-block checksums are one segment format 3,
  designed together with formats 1 and 2 still read. Three format changes in turn would mean
  three migrations and three readers kept for ever.
- 2027-01-01 (LDC): the first-search cost is mended inside ceiling 2, lazy open first, then
  opening before a search needs it. Opening early only moves the cost; a lazy open removes
  what a query does not touch, and a root of several GB would otherwise cost seconds.
- 2027-01-01, the search body takes `docvalue_fields`, not `fields`, for values from the
  index (Tom: "Fintan MUST be compatible with ElasticSearch clients and match or exceed a
  standard ElasticSearch server"). Reason: Elasticsearch's `fields` gives values as the
  source holds them (text fields too, source order), so serving it from the columns would
  answer differently; `fields` waits until it is served from the source as Elasticsearch
  does.
- 2027-01-01, `took` is measured after the fetch (the code-query tool's finding, LDC's red by an injected
  clock). Reason: Elasticsearch's took holds the query and fetch phases.
- 2027-01-01, `put_many` runs without the stop that `get_many` has (LDC agreed). Reason:
  each put is its own edit's answer, so one failing fails only its edit; the others must
  still be tried.
- 2027-01-01, ceiling 4 serves `fields` from the index's columns for the kept window, and
  refuses a text or wildcard field. Reason: the keyword columns already hold `path` and
  `blob`, so the hit needs no store read; Elasticsearch refuses `docvalue_fields` on a
  field without doc values likewise.
- 2027-01-01, the 4 ms a hit on the code-search host is placed by measurement before any
  mend (LDC). Reason: that node is the real user, and the in-process whole reply is 0.42 ms
  a hit, so a mend now would be a guess.
- 2027-01-01, the one-node-down case moves n2's leases by short windows, not stepped clocks
  (Tom, asked). Reason: the node's steady clock also drives its heartbeats, and Dagda's
  fixture warns that a stepped clock makes live peers look dead; a take-over by the test
  would not be fintand's own path. The wait is a condition with a deadline whose working
  is stated, never a sleep, and the case asserts outcomes only (LDC: no flaky tests).

- 2027-01-01, the missing-segment backoff (LDC on 12528ff): 1 s doubling to 60 s, within the
  5-minute `missing_ms`. Reason: Tom's ruling said "retried with backoff"; the tick alone is
  a flat rate, and 60 s still answers a returning node well inside the bound. A merge's
  missing input takes the same path (the shard is let go and opened again), so there is one
  rule, not two. A source the store does not return is `Unavailable`, as a segment is: at
  `persisted` its holders may be away, and a rebuild must wait, not pass the document.

- **The missing-segment bound is 5 minutes, and the backoff is the tick (2027-01-01).**
  `missing_ms` 300000: a few lease terms, so a node restarting or partitioned briefly costs
  no rebuild. Asked again at each tick, as any unavailable index is, rather than a second
  timer: a retry is one register read and an object get. The standing manifest is always
  tried first, so holders back at the bound still win.

- **A segment a manifest names and the store does not return: retry, then rebuild (Tom,
  2027-01-01).** Unavailable, retried each tick with backoff; past a bound (a few lease
  terms) the writer rebuilds the shard from its change log, its evidence saying the holders
  stayed unheard; on 0.9.0 a loss `settle_absence` proves rebuilds at once. Reason: at
  0.8.6 an offline sole holder reads as `not_found`, the same as a loss (Dagda), and a short
  outage must not cost a rebuild, nor a node gone for good leave the shard down.

- **A missing segment: ask Dagda before choosing (Tom, 2027-01-01).** Dagda's answer:
  at 0.8.6 a read whose only holder is offline ends `not_found`, like an object lost for
  good; 0.9.0 (contract 10) adds `ReadOptions::settle_absence`, giving `absent` (the nodes
  that said no in two rounds), `settled` and `claimed`; a loss is proven only when `settled`
  and `absent` covers every agreed member. Dagda recommends, as Fintan's choice: a segment a
  manifest names and not found is a reason to retry first; retry on a bound with backoff,
  then rebuild from the change log and say the holders stayed unheard. The owed copies of a
  `persisted` write are paid when members return, with nothing asked of Fintan.

- **Every object is at `persisted`, document sources too (Tom, 2027-01-01).** One objects
  adapter serves segments and sources; asked whether sources should be `replicated` or
  `durable` (design 2 said "full durability (not `persisted`)"), Tom chose `persisted` for
  both, one adapter, one level. Design 2 now says so.

- **A search that asks nothing of the store fetches nothing (2027-01-01).** With `_source`
  off and no highlight, `version` or `seq_no_primary_term`, a hit is what the index holds;
  before, every hit was fetched and one gone from the store since the search was left out.
  Reason: each fetch is two register lists and an object get, which made 388 hits take 0.29 s;
  Elasticsearch's own near-real-time search lists such a hit too. Tom, asked at the merge
  (2027-01-01): keep it.
- **The audit's remaining search ceilings go 3, 4, 1, 2, then 5 and 6 (Tom, 2027-01-01).** 3,
  the fetch of hits with `_source`; 4, `fields` and keyword values from the segment; 1, the
  execution model and skip data; 2, segments in memory. Each with its cost gate (7), after
  the durability mends.
- **A three-byte leaf is proven only in either case or with no letter (2027-01-01).** I told
  Tom a `*abc*` leaf's trigram always proves the match; wrong for a case-sensitive pattern
  with a letter, since trigrams are folded. `proven_by_trigrams` holds the exact rule.
- **No register majority, no Dagda develop pin (2027-01-01).** LDC withdrew its ruling; Tom's
  words govern: a write's durability is its level.

- **Cost is gated, not only measured (2027-01-01, from Tom's "really, really slow index").**
  Reason: design 7's "measured, not asserted" let an index slower than a scan be called done.
  A piece of search or write work is done only with a count of its work asserted in a test
  (no clock) and a measured figure on the shape its host has. Design 7 to be amended so.

- **Search speed comes before the durability mends (Tom, 2027-01-01): "An index that's slower
  than reading everything is fundamentally useless regardless of durability."** Reason: an
  index exists to be faster than a scan; until it is, nothing else about it matters.

- **Index objects are at `persisted` (Tom, 2027-01-01): "It's an index."** Reason: an index is
  derived and rebuildable from the documents' change log, so more than one disk before the
  put returns buys nothing; Dagda pays the owed copies. The design said so; the code's `{}`
  (Dagda's default, `replicated`) disagreed with it, and where the two disagree the design is
  checked first, not the code taken as the truth.

- **Each write's durability is its level, as designed (Tom, 2027-01-01).** A register commit
  at Dagda 0.8.6 is held by the committing node and spread afterwards; while that node is down
  the rest answer from what they hold, and if it never returns its writes are gone. "You can't
  magically conjure data back from the void if the node never comes back. The purpose of
  different reliability modes in the writes is exactly this." Reason: a level says how many
  losses a write survives; the one-node-down case tests that, not that a single node's writes
  outlive it. Objects are at `persisted` (the entry above). Dagda 0.9.0's `RegisterOptions::majority`
  is a level Fintan may choose later, not a mend it waits on.

- **The one-node-down case and write_copies (LDC, 2026-12-31).** The case is a guard on
  fintand's reads with a node gone; no write_copies break is run from fintand, because
  collection keeps every referenced object wherever it lies, so such a break cannot fail
  (Dagda) and a test must force a race, never bet on one. write_copies (Dagda, 0.8.6, from
  reading) is only the floor of a commit's claim barrier (`retain_data`): it places an object
  again on nodes that lack it until that many hold it, and claims it there; it changes no
  acknowledgement, placement target or collection of a referenced object. Fintan puts objects
  at `replicated`, so the barrier is a second line. The deterministic barrier case (peer puts
  held, commit, the commit returns only once k nodes hold each object) is Dagda's, raised by
  LDC after G8. Collection is driven through `Node::run_maintenance_once` (fixture:
  `ClusterNode::run_maintenance_once`, maintenance not automatic) and a SteppedWall; register
  refs are the reachability (0.8.6 node.cpp:751), so GC runs with no provider registered.

- **Tom's rulings (2026-12-31, his, by the question tool, relayed by LDC):** local auth
  "Token file" (a built-in static bearer token, 0600 under the state directory, one principal
  with every privilege, loopback only); local HTTP "Yes, loopback only" (plain HTTP stays on
  loopback after 4g, TLS everywhere else); Unix socket "Not now" (not in 4g). LDC's
  conditions: refuse to start when the file is wider than 0600 or not the node's user's,
  saying why, never printing the token; constant-time compare; the token from the OS random
  source behind the injected port; a token from a non-loopback peer refused, tested; each
  red first. Design 9.2 "A local node's token" holds the settings.

- **Health is yellow while fewer members host DATA than storage.copies (2026-12-31).** Reason:
  Dagda owes nothing for members a cluster lacks and no count reports it (Dagda's ruling), so
  health is where a short cluster shows; Elasticsearch's yellow is exactly "a replica with no
  node to take it". A member hosts when its record carries `dagda/extents` (Dagda). An index's
  `number_of_replicas` is R-1, the cluster's: copies are not per index.
  `claim.data_barrier.under_claimed` is not read (Dagda, 2026-12-31): it only grows, and each
  node counts only the barriers of its own commits, so it cannot be a health state.

- **A write finds its owner by asking for the lease (2026-12-31).** When a node's view names
  no owner, the write takes the index's lease there; refused, it goes once to the holder the
  store named. Reason: Dagda 0.8.6 has no read that waits for the catch-up, and Dagda's
  answer was that acquiring with a deadline and acting on the outcome is the intended
  pattern. A cluster must never 503 a write whose owner is alive. The library's
  `Leases::acquire` changed to report the holder, since no host outside this tree
  implements it.
- **HIS (Tom, 2026-12-31, directly): "Design decisions for Fintan must be carefully checked.
  It is a cluster system. The fact that its first outing will be a cluster of one MUST NOT
  influence its design or testing."** So: the restart-with-data test runs on the three-node
  fixture (every node stopped and reopened), one node only as a case of it; `storage.copies`
  is described as replication for any cluster, not "for a cluster of one"; the write count
  per replication count and what a short-handed cluster owes are Dagda's to rule, asked, not
  derived here. Step (2) below is reworked to this before it is committed.
- **Dagda's ruling (2026-12-31) on copies:** write_copies, metadata_write_copies and the
  exchange's write_copies are each a majority of R, floor(R/2)+1; a write answers by its
  Durability (Dagda's default, replicated) alone, and write_copies is a retention target
  that never gates it. A short-handed cluster owes nothing for members it lacks and no
  count reports it: fintand's health must compare hosting members with R and read
  `claim.data_barrier.under_claimed` (to build, after (2)). Repair reaches new members
  because every register fintand writes names its objects in refs and both spaces are open
  on every node.

- 2026-12-31: a cluster of one is a setting, `storage.copies: 1`, not inferred from an empty
  bootstrap: a founder that later gains peers keeps the count it was given, and the operator
  says it. Writes wait for min(copies, 2) copies, Dagda's replicated level, or the one there is.
- 2026-12-31, LDC: no reader of shard codec version 1; refusing it is right, as no release
  carried it. Stored data is the other matter: old schemas and segments are kept as test
  data generated by the old build (never hand-forged), with a note of how they were made.
- 2026-12-31, with the code-search host: line numbers and offsets are its own; it re-matches
  each candidate's blob per line. fintand returns ids and filtered `_source`, nothing more.
- 2026-12-31: a case_insensitive regexp folds single characters, not ranges (`[a-z]` stays
  lower case), as Lucene 9's `RegExp.toAutomaton` builds a range unfolded; Elasticsearch
  8.15 runs Lucene 9.11. Tested end to end in `ServerApi.AWildcardFieldMatchesItsWholeValues`.
- 2026-12-31: the shard codec's version moves to 2 for case_insensitive; a peer of version 1
  is refused, not misread.

- 2026-12-31: a case_insensitive term, prefix, wildcard or regexp on a text or keyword field
  scores 1, not BM25: Elasticsearch builds an automaton query there, which is constant score.
- 2026-12-31: the wildcard differential has its own value generator; the shared
  `test/generator.h` is left alone so every other differential keeps its random stream.

- 2026-12-31, Tom, directly: "Do not perform mutation testing. This is a hard rule. Test once
  and be done with it." No campaigns of breaks: the suite runs once, green commits.
- 2026-12-31, HIS (Tom, relayed by LDC and confirmed by Tom himself when asked): "Single
  breaks are fine". One hand-written break per new test, run once alone, then restored, is
  not mutation testing. The old-writer test owes its one.

- 2026-12-31, code search is Elasticsearch's `wildcard` field type, inside the API, not a
  Fintan extension: the code-search host is a client of a local fintand (Tom's ruling), and
  Elasticsearch already answers exact substrings and regexes across words that way (n-grams
  narrow, the original value checks). No local store adapter: fintand owns the store.

- 2026-12-26, draft 4g passes 1 to 10 and the rulings since, as docs/cluster.md now has them:
  administrators in `fintand.access` alone (merged, later_write_wins, tombstone_wins,
  TombstonePolicy::never; removal final, Tom 18:05Z), the sign-in method in `fintand.signin`
  (a space's marker policy is the whole space's, Dagda); the seed once, by the founding node,
  ids from the founding and the sign-in name, a `seeded` mark, `fintand seed` after a restore;
  removal stops break-glass (Tom, about 18:48Z); every merged space names its concurrent rule
  (an unnamed one differs between Dagda 0.8.6 and the 0.9 line); no_entry on the fixed domain
  `fintand` is a 503 waiting, never a 404 (Louhi's catch); a voided condition is a 409;
  `cancelled` is a retryable 503, `timed_out` with not_known is outcome unknown; spread is the
  reply's `_shards`. Reason: conformance to the cluster design, as ruled.

- 2026-12-26 18:05Z, Tom's ruling via LDC: removing an administrator is final. In
  `fintand.access` a removal marker beats any later edit of that id and is kept for good; adding
  the person again makes a new id; other edits are later-write-wins. One record per
  administrator under a random id (docs/cluster.md).

- 2026-12-26, Tom (directly): "You can commit, merge, push on your own." Commits, merges to develop
  and pushes no longer wait for a question; tags, version bumps and releases still need his yes.
  First use: feature/node-background-throw squashed to develop 766ba02 (tree equal to the branch's),
  pushed to origin and forge, branch deleted on both. Hosted CI and CodeQL are disabled (since the
  2026-12-14 failures), so the cluster's runs are the gates.

- 2026-12-26, the 4f ports are Fintan's own types in `server/` (Standing and ClusterState first),
  not Dannan's contract-2 headers. Reason: the headers are declarations on unmerged branches and
  may change until Dannan's step 7; the branch must build and test on today's pins; the adapters
  translate once the contracts are served.

- 2026-12-26, commits: feature branches are free (Tom, asked directly after LDC relayed it).
  Reason: conformance work moves faster without a question per commit; develop, tags and
  releases keep Tom's yes as the gate.
- 2026-12-26, branches: the conformance work goes on `feature/cluster-4f` and merges after
  Dannan's contract 2 and Dagda v10 tag (build-ahead rule).
- 2026-12-26, cluster design rounds 12 to 31 and drafts 3 to 4f: Fintan answered "no
  objection" to each. What each means for Fintan is in section 8c of
  `TODO/2026-12-25-merge-design.md`. The ones that change Fintan's code:
  - The loopback grant ends (R13).
  - Fintan's spaces are named merged (R17).
  - `DELETE /{index}` is decided, with a count (R18).
  - R22's calls are decided: `if_seq_no` with `if_primary_term`, create-only writes, and
    `version_type=external`.
  - Roles get random identities (R20).
  - Clusters never merge, so section 4's and section 5's marked names from a yielder go
    (R24).
  - Founding is an explicit act, so `fintand found` is added (R26).
  - A new node with no store serves nothing (R27).
  - A cut-off node takes `_seq_no` from its own number block, and a number once given
    never changes.
  - Reason: these are the maintainer's rulings, and Fintan can build on each.

- 2026-12-25, Tom's admin-interface ruling (relayed by LDC): Fintan has no admin UI and needs
  no change. auth_lugh's `issuers` stays the issuer's https URL (OIDC's iss); "tokens name the
  service" means aud, and `audience` is already a free string. A Fintan Tir Admin plugin is
  Tom's call alone; nobody proposes it.

- 2026-12-25: NodeBackground drops its running count from a guard, and lets a throw reach
  Dannan's pool, which records it as a fault. Reason: LDC's review; a throw (against the port's
  contract) left stop() waiting for ever, and catching it in the adapter would hide the fault.
- 2026-12-25: Indexes.MergesKeepUpUnderSustainedWrites dropped before commit. Reason: it was red
  only on a miscounted total; (a) cannot show through Indexes (its pull loop flushes before the
  merge check), and MergesBesideADueFlushAndWithinItsBudget covers (a) at merge_due. LDC agreed.
- 2026-12-25: `index::Background::run` answers whether it took the work. Reason: Dannan's
  pool refuses on a full queue or when stopping, and a refused merge must neither hang
  (`merging()` true for ever, the writer never let go) nor be faked as a store failure;
  the writer drops it and asks again at its next call.
- 2026-12-25, rulings relayed by LDC: law 2's shares are Dannan 0.16.0's (g5) Demands,
  "fintan/merge" and "fintan/loader", raised from Fintan's measured backlog; merges and split
  copies run on a background-class pool with only the commit on the worker (LDC); defaults
  are Tom's (background 10% rising to about 50%, loader 10% with its own bound), Dannan's
  ShareConfig defaults on 0.16.0. Defects (a) and (b) are fixed now on develop with the 0.14.2
  pool and gate. Reason: they break law 2 today, and the 0.16.0 repin waits on the tags.

- 2026-12-25, Tom ("Carry it as written", via LDC): law 2's new text, from Dagda eed9af232,
  in Fintan's nouns. Reason: background work must happen whatever the clients do, so a busy node
  never degrades without bound (law 4).

- 2026-12-24, LDC (by Tom's capability-parity rule): keyword values to Elasticsearch's 32,766
  bytes, refused past it with 400 document_parsing_exception in the library and fintand alike,
  never dropped silently; a text word past max_token_length (255 characters by default,
  settable per analyser) is split into pieces on code point boundaries, as the standard
  tokenizer does, so a text term reaches about 1,020 bytes; the segment reader names the term
  bound in its error; a format step. Tests he named: a 256-character dynamic .keyword found by
  term, terms aggregation and sort; 32,767 bytes refused by both; ignore_above in code points
  with multi-byte text; new segments refused by the old reader and old ones read by the new;
  a long word found by its pieces. Code after the search byte bound.
  Then his acceptance of three defaults: (1) format 2 only for a segment holding a term over
  255 bytes; the upgrade notes say that mid-upgrade an old node refuses only those, with its
  reason, and a query needing one fails there rather than skipping it (tested: no old node
  gives a short answer); (2) max_token_length counts UTF-16 units, as Lucene does, and cuts
  only between code points, so the pieces match Elasticsearch's; (3) one term bound of 32,766
  bytes for text and keyword, with a worst-case fold test; max_token_length validated 1 to
  1,048,576 as Elasticsearch accepts, and a folded piece past 32,766 bytes refuses the
  document with the immense-term error, never truncated. Exposing max_token_length in
  fintand (custom analysis settings) is a later item of its own.
- 2026-12-24, Tom: a search's page and an _msearch's pages get byte bounds of their own
  (search.answer_bytes.*), not the _mget's; an _msearch past a bound is refused whole (his
  answers: "Separate search bounds", "Refuse the whole _msearch (Recommended)"). A hit whose
  highlight alone passes a bound is always refused, 429: visible, never a hang.

- **The answer bounds are settings** (Tom, 2026-12-24, by question): read from fintand's
  configuration, not only ApiOptions defaults; the defaults stay 128/256/512 MiB. Reason:
  his choice; nodes differ in memory (the Pis). He approved committing the bound and the
  Dagda 0.8.6 pin, both pushed.
- **Placings for 0.2.0 and 0.3.0** (2026-12-24, LDC accepting; Tom's to approve by draft).
  In 0.2.0: the pair (Dannan 0.16.0, Dagda 0.10.0, built ahead, not past Dannan 5ad4c7ea
  until LDC says), search evidence, Match with `and`, the keyword bound with ignore_above
  (early: the one cap a user meets today), the bounded pull for a lost notice, the caps
  table. Distance and the exact int64 field were placed in 0.3.0, but Tom's rule
  (2026-12-13) puts planned work in the next minor: put that split to him with the distance
  draft, recommendation first. Concurrent search: measure first. Reason: each is a gap Epona
  found against the capability and evidence rules.
- **`_mget` byte bound** (2026-12-24): per caller, per index and node-wide, each at least one
  largest document, 429 `circuit_breaking_exception` past any. Reason: law 2 asks all three
  bounds; discipline 5 asks each to admit one unit; Elasticsearch's own answer to an
  in-flight excess is that breaker's 429, and refusing whole keeps "never half-answered".

- **Held views** (this session, 2026-12-16; design 9.5). Tom sent the first choices back to
  the laws, and each was changed. He has not ruled on what replaced them:
  - Whole on one node became a register any node can serve, scattered: one worker reading a
    large index whole makes other clients wait (law 2).
  - Sources as they now stand became the view's own: "serves completely, never half-answered"
    (Compatibility is explicit). The reason given, that old sources would mean keeping every
    version, was wrong: the store's writes only add keys, and nothing is compacted yet.
  - 500 for a node became bounds for each caller, each index and the cluster, with bytes: a
    count alone lets one caller take them all, and says nothing of what they hold.
- **Scattering in the library** (this session, 2026-12-15; Tom has not ruled on it; design
  9.4, 11d):
  - A whole search is the scattered steps over one group, so one scorer serves both.
  - Statistics that lack a field or term the query takes are refused, not read as 0: a 0
    would give scores that are not numbers, and an order that is not one.
  - A shard split, dropped or at another generation comes back in `missing`. A later manifest
    is not searched in its place, because the sums would be another manifest's.
  - A prefix's gathered terms held only by deleted documents are not bounded; a merge drops
    them. Cutting them would give a term live in another shard too low a frequency.
  - A share's aggregation counts are uncut, as a cut before the merge would lose counts; the
    server bounds what crosses the wire.
- **Scattering in the server** (this session, 2026-12-15; Tom has not ruled on it):
  - The parsed request is sent, not the JSON body: a body would be read under whatever
    mapping each node has by then. Its bytes are binary, as a score or cursor must arrive to
    the bit. One description of each type writes and reads it, so the two cannot differ.
  - A share of more than `kMaxBuckets` terms is not sent, and the index is then searched whole
    here, as before 11d: exact and slower, rather than cut, refused or in part.
  - A search is begun at most three times, and not with under an eighth of its deadline left;
    each round waits half of what is left, so one silent node leaves time to go round it. A
    node that failed is avoided for the rest of that search; a shard that was only written
    between the rounds does not count against its node.
  - An `_msearch`'s searches run one after another: each node searches on one worker, so
    sending them together would mostly use up their deadlines in its queue.
  - A question between nodes has no no-progress deadline, only its round's: a node searching
    sends nothing meanwhile, and would otherwise be cut off while at work.
  - The rounds' deadline is 20 s, not 30, so that a partial answer reaches a caller that waits
    30 s.
  - A search several of whose indexes fail gives the first error by index name, so the same
    failure answers alike whichever node was slower.
- **A request's idle bound** (this session, 2026-12-16; Tom has not ruled on it): 5 minutes,
  not 30 s, because a cut connection leaves the caller not knowing which of a bulk's writes
  stand, and Elasticsearch leaves the wait to the client. The cost: a client that stops halfway
  through a body holds one of the 256 exchanges for that long. Credentials are checked before
  the body is read, and without an authenticator the API is on loopback only. A bound of its
  own for the body would need Dannan to have one; not asked for yet.
- **Bulk writes** (this session, 2026-12-16; Tom has not ruled on it):
  - Up to 500 documents to a commit (1,000 registers, as `clear` takes), because each commit
    waits for the store, and with Dagda's majority commits for a round trip too.
  - Each edit answers for itself, and a later one sees those before it in the batch. A commit
    that is refused, or whose answer is lost, fails every edit in it: none is known to stand.
  - A batch's sources are put side by side, 32 at most, before any condition is checked: a put
    is mostly waiting. The cost: an edit refused for a conflict leaves an object no register
    names, which the store collects. `Objects::put_many` puts one by one unless an adapter
    says otherwise, so a host's own adapter needs no change.
  - An update of a document already in the batch has the batch written first, as the update
    is made from what stands. Many updates of one document in a bulk are still slow.
  - An update is written over the version it was made from (`if_seq_no`), so a write that came
    between is a conflict and not lost.
  - A bulk is done in turns of 100 actions (`ApiOptions::bulk_turn`), the worker's other work
    between them. On three nodes, two runs each, a search during a bulk waited a median of 0.3 s
    with turns of 100, 0.8 s with 250 and 1.1 to 1.2 s with 500; 3,000 documents took 18.3 and
    18.8 s, 14.8 and 15.5 s, and 14.2 and 15.2 s. 100, because the waiting search was the fault;
    the cost is a bulk about a quarter slower than with 500. 250 is the choice if loading
    matters more.
  - An `_mget` is read in the same turns and bounded by `bulk_items`, as it holds the worker
    likewise. A document its caller may not read is that item's 403, as in a bulk.
  - Every batch is written before its turn ends, as another request may change or drop its index
    before the next. So others see, and may write among, a bulk's earlier turns; Elasticsearch
    does not promise a bulk whole either.
- **Scattering** (this session, 2026-12-15; Tom has not ruled on it; design 9.4, 11d): two
  rounds, the first for the statistics, because design 5 took term frequencies to be in the
  manifests and they are not, and scores by each shard alone would differ from one node's and
  break paging; each shard to a node by rendezvous hashing rather than by `copies()`, which
  asks every node at each search.
- **Health and `_cat`** (this session, 2026-12-15; Tom has not ruled on it; design 9.4): an
  index is green or red, never yellow, because Dagda keeps the copies and fintand has no
  replicas to lack. Any signed-in caller may ask, and is told only of the indexes it may see:
  Elasticsearch's `monitor` cluster privilege does not exist here, and a health check should
  not need an administrator.
- **What a search over several indexes refuses** (this session, 2026-12-15; Tom has not
  ruled on it; design 9.4): `ignore_unavailable` does not hide a 403, or a missing index
  would be told apart from a forbidden one. Numbers against terms in one sort or aggregation
  are refused by the mappings, not by the hits found, so every page answers alike. An index
  whose mapping refuses the body fails the whole search, where Elasticsearch answers in part.
  A request that finds no index still reads its body, so a malformed one is always refused.
  A name no index could have is a 400, `invalid_index_name_exception`, as on creation.
- **Forwarding writes** (this session, 2026-12-15; Tom has not ruled on it; design 9.4): the
  whole request goes to the owner, not the store's call, because the owner must also grow the
  mapping, check conditions and wait for the refresh, and all of that is already one call
  there. A request is forwarded once only, so two nodes that each think the other owns an
  index cannot pass it back and forth.
- **How a forwarded write travels** (this session, 2026-12-15; Tom has not ruled on it; design
  9.4): the port is the server's, not a method added to the library's `store::Leases`, because
  Anghammarad implements that one and has no use for it. The caller's grants travel with the
  request and the owner trusts them: the sender is a node of the cluster, proven by its key,
  and already holds every document. The body travels as it came, not inside the JSON, so a
  large `_bulk` is neither escaped nor parsed twice. The message type is 1024, clear of
  Dagda's (515 to 798 in 0.8.5); the ranges Lugh, Lir and Macha use were not looked up.
- **Several indexes are merged in the server, ordered by index before id** (this session,
  2026-12-15; Tom has not ruled on it; design 9.4): each index has its own mapping, so one body
  can mean different queries, and the library need know nothing of it. Ids are unique only
  within an index, so a cursor ending in the id alone would skip a document; with the index
  first, each index's cursor can be written exactly with the library's own.
- **A request of several owners answers in part** (this session, 2026-12-15; Tom has not ruled
  on it; design 9.4): when one owner is silent, its `_bulk` items alone carry the 503 and its
  shards alone count as failed in `/_refresh`, as Elasticsearch does, because the other
  owners' writes are made and their answers are known.

- **A token's groups in the Lugh plugin** (this session, 2026-12-15; Tom has not ruled on it):
  when they cannot be read within two seconds the token is accepted without them, not answered
  "unavailable", because its scopes are proven and losing groups only takes access away. The
  failure is logged and kept 5 s, or a silent Lugh would delay every request. There is no groups
  port: Lugh's `Https` is one, with its own fake.
- **The Lugh plugin exports Asio's symbols beside its entry** (this session, 2026-12-15): hidden,
  its thread and Dannan's sockets held two copies of Asio's state, and the first connection
  crashed the process. The bearer half as first committed (f1afd56) has the same fault. Dannan
  ships no static library to keep the plugin wholly apart.
- **Only a refused bind refuses a user and password; a success is kept 30 s and a refusal not
  at all** (this session, 2026-12-15; design 9.3, not ruled on by Tom): a directory that is
  down must not read as a bad password, a bind for every request would be slow, and Lugh does
  the backing off.
- **The Lugh plugin refuses a token bound to a key or certificate, and checks basic with no
  credential of its own** (this session, 2026-12-15; design 9.3, not ruled on by Tom): it
  cannot see a binding's proof, and a bound caller can read their own groups over LDAP.
- **For HTTP basic, a plain name is a person and `service/NAME` a service** (Tom,
  2026-12-15): trying both would make Lugh count and audit a failed bind.
- **A token is "unavailable" only while its claimed issuer's first keys have not come, and
  the plugin refuses a setting it does not know** (this session, 2026-12-15): a good token
  must not read as a bad one while Lugh is down, junk is still refused, and a misspelt
  setting would be a check nobody knew was missing.
- **Off loopback takes both an authenticator and TLS** (this session, 2026-12-15; not ruled
  on by Tom): HTTP basic passwords and bearer tokens cross that address, so `fintand`
  refuses to start without TLS there. On loopback either may be left out.
- **`auth.*` without `auth.plugin.path` is refused** (this session, 2026-12-15): naming
  administrators while nothing checks callers would look like protection and give none.
  A plugin with no administrators starts, with a warning: the stored roles may be enough.
- **At stop, what the helper's io threads can reach is stopped but not destroyed** (this
  session, 2026-12-15): `HttpApi`, the authenticator and its library outlive the helper's io
  context, and the worker drops its queued jobs while that context is there. Before, a job
  still queued held its exchange past the context's end, and a body that arrived during the
  stop reached a destroyed `HttpApi`.
- **A stop drains the API first** (this session, 2026-12-15): it takes no new request and
  waits for those under way, as long as `node.drain_ms`, then stops the rest. Without it the
  smoke run's callers lost their connections unanswered. What outlasts the drain still does.
- **Highlighters are engines compiled in behind one interface, plain alone for now**
  (Tom, 2026-12-15: "a built plugin, plain for now and we can add other engines later").
  The root builds them and passes them in; nothing is loaded at run time. A request naming
  no type gets plain, where Elasticsearch's default is unified; a type not built (unified,
  fvh) is refused, hits or none, rather than answered by another engine's fragments.
- **A partial date rounds as Elasticsearch's does** (2026-12-15): an inclusive upper bound
  or an exclusive lower one fills a missing month or day with 1 and missing time with
  23:59:59.999 (Elasticsearch's "missing date components"), so `lte 2024` reaches only the
  end of 2024-01-01, not of the year; an equality is a range from the value rounded down to
  it rounded up. A string tries strict_date_optional_time before epoch_millis, the default
  format's order.
- **The query strings are read as Lucene's own parsers read them** (2026-12-15):
  query_string as the classic QueryParser (its lexer states and addClause), and
  simple_query_string as SimpleQueryParser, so a string means what it means to
  Elasticsearch, operator precedence and quirks included. Several fields are a should with
  minimum_should_match 1, summed as multi_match is (Elasticsearch takes the best). A syntax
  error is query_shard_exception, as Elasticsearch answers it. A range reaching a text,
  keyword or boolean field is refused (the library has no term ranges), and slop, field
  patterns and `analyzer` are refused rather than ignored. A regexp is never folded, as in
  the DSL. A text field's words, split by its analyser, are asked for one by one (must
  under AND). The URL's q is a query_string replacing the body's query, with `df`,
  `default_operator`, `lenient` and `analyze_wildcard`.
- **A phrase prefix expands only to terms a live document holds** (2026-12-15). Lucene's
  dictionary keeps a deleted document's terms until a merge, so which terms fill the
  max_expansions slots would depend on merge timing; skipping them keeps the expansion
  deterministic and equal to the reference index's, which forgets deleted documents.
  max_expansions 0 is accepted and matches nothing, as in Elasticsearch; a negative value is
  refused and the bound is 1024 (`query::kMaxExpansions`).
- **Highlighting re-analyses the stored source** (2026-12-15), the plain highlighter's way,
  rather than reading offsets from the postings: the segments keep no offsets, and the
  source and the field's analyser give the same tokens with their byte ranges.

- A node needs key custody to keep Dagda's ledgers (2026-12-15): the operator
  gives `cluster.custody.*` and runs `--init-custody` once (found by the first smoke test).
- One listener for the API, plain or TLS (2026-12-15), not an HTTP and an HTTPS listener
  side by side: Elasticsearch serves one port either way and its clients default to 9200,
  so two listeners would need two defaults. Its settings are Dannan's shared listener
  settings under "http", as Anghammarad's are under "https".

- **An index's documents go with it** (2026-12-15). A drop removes every register under
  the index's name in the documents space (`DocumentStore::clear`, on the owner), and a
  create clears first, so a name created again never shows the earlier index's documents
  and its `_seq_no` starts at 1, as Elasticsearch's does. Removal breaks "a write only
  adds" for this one case: a cut-off owner's late write can bring a document back; the
  incarnation in the keys would close that, and waits with compaction.
- **Each index's mapping is kept in the documents space** (2026-12-15), at
  `{index}/mapping/{schema version}`, written on the owner after `Indexes::evolve`, so the
  index's own clear removes it, and the decoder reads the greatest version.
- **fintand keeps Elasticsearch's mapping words; the schema is derived** (2026-12-15).
  The library's schema has no long/double, boolean, analyser names or `dynamic`, so
  `GET _mapping` could not give back what was put. The server keeps a `Mapping` in
  Elasticsearch's terms and derives the schema from it. Whatever the library cannot do
  (other types, `index: false`, `doc_values: false`, custom analysers or date formats,
  language analysers other than English) is refused with `mapper_parsing_exception`,
  never silently dropped.

- Compaction waits for Dagda 0.9.0 (2026-12-14). It is safe only when the owner is caught up
  with a majority; Dagda 0.8.5's `caught_up` on a register space asks to cover every active
  holder, which a cut-off owner, once its roster has dropped its peers, meets alone. Without
  compaction only the log and superseded keys grow, so nothing is wrong meanwhile; step 9
  goes first.
- fintand's document store only adds keys (2026-12-14, design 9.1). An owner cut off from its
  peers believes its lease stands until it hears of the takeover, and its writes, even
  unacknowledged ones, arrive when the views meet; Dagda folds a register by (stamp, node),
  not epoch. A write that overwrote or removed a key could so destroy its successor's data,
  so every key names the `_seq_no` and epoch that wrote it, readers judge it by the term
  table, and only compaction removes, when the owner is caught up with a majority.

- fintand's writes (Tom, 2026-12-14). One owner per index, under a Dagda lease, orders its
  writes: `_seq_no` is its log position, `_primary_term` the lease's epoch, and
  `if_seq_no` is checked by the owner. Other nodes forward writes to it over Dannan's
  frames, as Elasticsearch routes to a primary. Dagda's registers merge by (stamp, node)
  and check conditions on one node's view, so nothing else gives one order; the log's
  entries are keyed by epoch, as the manifests are, so a stale owner's late write is
  ignored. `fintand` gives the library its own `store::Leases`, every shard lease of an
  index answered by the index owner's lease, as the mail host does: the Fintan writer runs
  where the index's writes arrive, so `changed` is always local and a wake takes no lease
  of its own. An index's writes are bounded by one node; per-shard owners wait for a need.

- The wake cost over Dagda waits for the server (Tom, 2026-12-14). Waking an idle index to
  write costs about 225 ms of serial Dagda calls (lease 83 ms, segment 39 ms, manifest
  102 ms; `docs/measurements.md`), so one node wakes about 4 to 8 idle indexes a second.
  Step 7 documents it and the host's `idle_ms`; concurrent wakes, or a longer default, are
  weighed at step 8 on, when `fintand` has threads of its own and Anghammarad's delivery
  rates are known.

- The library is built with `-ffp-contract=off` (2026-12-14). Scores are compared exactly:
  a cursor holds the last hit's score, and the differential gates compare segment and
  reference bit for bit. Clang on aarch64 and GCC everywhere fuse `a += b * c` into one
  rounding by default, x86-64 without FMA cannot, so scores, and which hits a cursor
  skips, depended on the machine and on how the source split its arithmetic (found when
  the searcher's match sets became vectors and its sums left the multiply's statement).
  Every machine now rounds each operation alone.

- Tom's answers (2026-12-14): finish step 7 (the Dagda three-node measurements, a profile of
  the large index's query time, then `docs/`) before the server; a split keeps rebuilding
  from the host rather than copying segments, as one path serves catch-up, rebuild and
  split; the split bound stays 1,000,000 live documents; Fintan's Dagda pins move to 0.8.6
  only when Anghammarad moves, so the mail host and Fintan build on the same Dagda.

- Status gives each shard's cursor, not a lag (2026-12-14). Cursors are opaque to Fintan
  and ordered only by the host, so the host measures lag as its own cursor past each
  shard's, as it already does to acknowledge. Status reads this node's view of the
  manifests, as search does, and adds this node's writers' pending changes.

- Splits are built beside their parent, by its writer's node (2026-12-14). The node takes
  both children's leases and, under the index's lease, records the split (the parent and
  its two halves, numbered `next_shard` and the one after) in the record, which readers
  and `committed` pass over. Each tick, after the parent's own work, the children pull from
  the source's first change; once both pull short of a batch in one tick, they are flushed
  and, under the index's lease, the record swaps the parent for them and the parent's
  registers go in the same commit. Their cursors are then at least the parent's, so
  `committed` never goes back and no cursor is compared. Building after the parent in the
  same tick is what makes that hold, so a split's state lives in the parent's writer
  rather than in writers of its own. A lost child lease abandons the split; the parent's
  next writer removes it and its children's registers, and splits again under new numbers
  (numbers are never reused, so a stale builder fails its switch). The cost is a full
  rebuild of the parent's documents from the source, which the host's compacted log makes
  a walk of its documents. Record format 1 changed in place (unreleased).

- A record changes under the index's lease, and counts its incarnations (2026-12-14). The
  store's registers merge by time, without compare-and-set, so a record two nodes change
  at once (a create and a drop, or two splits) would keep only one change. Every record
  change therefore takes the lease `fintan/{name}`, reads, commits and lets it go; create
  and drop throw store::Unavailable while another node holds it. The record's incarnation
  counts creations of the name: a drop leaves `/dropped/{name}` holding it, and the next
  create takes the one after and removes the tombstone. A writer compares incarnation and
  range rather than the record's bytes, so a split's change does not stop it, and a
  re-made index does. A tombstone stays for each name dropped and not made again.
  (Superseded 2027-01-02: the name's count at `/incarnation/{name}`, kept through create and
  drop; Decisions.) A host's own `store::Leases` meets `fintan/{name}` as well as the shard names.

- The index record and shards (2026-12-14). The record at `/index/{name}` is its own sealed
  format, "FNTR" format 1: the schema's sealed bytes, the next shard number, and the shards,
  each a number and an inclusive range [first, last] of a 64-bit hash of the document id,
  covering every hash once; CRC-32C sealed. The hash is fixed, as it decides where every
  document lives: FNV-1a 64 over the id's bytes, then SplitMix64's finaliser so short ids
  spread. `create` splits the range evenly, at most 1024 shards (Elasticsearch's bound).
  Every shard's writer pulls the index's whole stream and keeps its own range's ids, so the
  host sees one stream per index and needs no notion of shards; the cost is each writer
  reading the others' changes, bounded by the shard count. `committed` answers each
  shard's cursor, and the host acknowledges up to the least in its own order, so cursors
  stay opaque. A search is one `segment::search` over every shard's parts, so global BM25
  statistics and exact aggregations come free; this supersedes "one shard per index" in
  the index service below.

- One pull for catch-up and rebuild (2026-12-14). Design 6's `all(cursor, limit)` folds
  into `changes_since`: a writer starting from the empty cursor asks `changes_since("")`,
  and a host whose change log is compacted (mail's is) answers it with a walk of every
  document followed by its log's tail, its cursor saying which part it is in. The cursor
  is opaque to Fintan, so the seam between the walk and the tail stays with the host,
  which alone knows its log, and the port keeps one method.

- Writers pull (2026-12-14). The host says an index changed (`Indexes::changed`), and a
  tick pulls `changes_since` from the writer's cursor, rather than the host pushing
  documents: a writer opening on any node must catch up from the standing manifest's
  cursor in any case, so one path serves both, and the cursor a flush commits always
  matches the changes it carries. The host's acknowledgement is that cursor
  (`Indexes::committed`). A document the schema refuses is passed and reported in the
  tick's report, so one bad document cannot stall an index. A host with its own lease
  gives it through `store::Leases`.

- The index service (2026-12-14). An index's record at `/index/{name}` holds the schema's
  own sealed bytes (`fintan/schema/codec.h`) and nothing more: the codec's magic and
  format number version it, and a record format of its own waits for something else to
  hold. One shard per index until the split of design 4 is built; the shard count joins
  the record then. `Indexes` is called by one caller at a time, the host serialising, and
  refreshes the reader's manifest on each search (a read of this node's view); a reader is
  let go when its record changes or goes, so a drop and re-create is read afresh. Names
  follow Elasticsearch's rules, so the server never meets a name the library refused.

- A writer lease's own absence window (2026-12-14). `DagdaLeases` asks Dagda for a 30 s
  window (contract 6) rather than the node's ten minutes, so a lost writer's shards pass on
  after Dannan's dead_after and 30 s. A shorter window risks taking a lease from a writer
  only briefly unheard; that is safe, as the manifest's lease fences the old writer's
  commits, but it costs the old writer its pending changes, which the host replays.

- Chunked segments (2026-12-14). A segment past the store's object bound is put as objects
  of at most the bound, in order, and its manifest entry names them all, so the register's
  refs keep every chunk alive. The design's "a manifest naming chunk objects" would need
  the collector to follow refs from inside an object, which Dagda's does not; the shard's
  manifest is that list instead. The format changed in place (format 1, unreleased).

- Merging (2026-12-14). The manifest carries each segment's bytes, as the tiered policy
  sizes segments by live bytes; manifest format 1 changed in place, as nothing is released.
  A merge runs synchronously on the host's thread, as flush does, one at a time, so the
  design's "merges at once" is one until a host needs more; its size is bounded by
  max_bytes, 256 MiB by default, as a merge holds its inputs and its output in memory. The
  budget holds the next merge back by the bytes merged over bytes_per_second, against the
  caller's clock. A merge may run with changes pending, but never while a flush is due.

- A merge copies postings, norms, columns and stored values rather than re-analysing
  documents (2026-12-14): unstored text is not in a segment, so documents cannot be rebuilt.
  Its output is byte for byte the writer's for the live documents, under the newest schema,
  which the tests check directly; `Segment` gives a text field's value count and exact times
  for it, as its doubles lose times past 2^53.

- Step 3 closed without wiring Dagda's adapter into `tools/fintand.cpp` (2026-12-14): the
  design puts `fintand`'s root at step 8, where it builds its Dannan node and Dagda context
  for the host contract and the index service; wiring it now would start a server with
  nothing to serve. The adapter is proved on three Dagda nodes meanwhile.

- Dagda's adapter (2026-12-14). A writer's lease stands only while no later lease stands
  over it, this node's own included: Dagda's keeper lets any lease of the node's stand while
  the node holds the record, and a writer restarted on the same node must fence its old self.
  Object ids are the SHA-256 in hex, so they read in manifests and logs. Every register read,
  and the first page of every listing, reads the space's converged head first: Dagda reads
  registers at the head this node last decoded, which neither a peer's commit nor a
  never-read space moves, so without it a reader on another node never saw the shard move on
  (shown by the three-node shard test, which fails with the old path). The cost is one head
  read per refresh. The adapter takes its extent size from the root rather than
  asking Dagda, which does not offer it through the Context.

- The shard writer (2026-12-14) keeps removed documents' versions only while it runs, so
  after a restart an older put of a removed id is taken. Elasticsearch also forgets delete
  tombstones (`index.gc_deletes`, 60 s), and the host replays only from the cursor. A
  segment none of whose documents is live leaves the manifest at the next flush, without
  waiting for a merge. A flush changes nothing of the writer's own until its commit lands,
  so a fault leaves it ready to flush again. A lost reply is retried as the same manifest,
  since segments are content-addressed and the generation was not raised.

- The store's ports are synchronous (2026-12-14): the writer and readers run on the host's
  thread and Dagda has blocking forms of every call used, so an asynchronous port would buy
  nothing yet. `Unavailable` says nothing is known of what happened; the writer retries a
  commit as a whole. Segments past the store's object bound (Dagda: 16 MiB) are chunked by
  the merge step, which is the first to make them; a flush's bound keeps under it.
- A manifest register is keyed by epoch and holder, `{index}/{shard}/{epoch}/{holder}`, and
  the one that stands is chosen by Dagda's lease order (2026-12-14): Dagda's guide (Leases)
  confirms that epochs never go back, but two nodes can take a free lease at one epoch
  before their views fold, so per-epoch registers alone could be shared by two writers and
  merged by time. A host's own owner hands Fintan a lease value of the same shape.
- A writer removes every register under its own at every commit, not only at takeover
  (2026-12-14): a removed register comes back from a stale writer's late put or a node back
  past the tombstone window, and readers ignore it until then. Tombstones that win, kept for
  good, would stop that, but cost one kept tombstone per epoch of every shard, and an idle
  shard takes a new epoch at each wake.
- Fuzz targets use Dannan's harness, as Dagda's do (2026-12-14): one registry runs a target
  as a libFuzzer binary, as a replay driver and in `fintan_tests`'s smoke test on every gate,
  with no clang needed there. The segment has a sealed twin, as its CRC would stop the
  fuzzer at the footer.
- Stats sum each document's values ascending, in id order (2026-12-14): Lucene's doc values
  order, and the one a segment's sorted columns give, so every index's sum agrees to the bit.
- The norms give a text field's value count (2026-12-14): `exists` matches a value holding
  no term, as the reference index does, and only the count can say so.
- The result types live in `fintan/query/search.h` (2026-12-14): the reference index and the
  segment searcher give the same values; the reference keeps using-declarations for them.
- The segment searcher repeats the reference index's arithmetic in its order (2026-12-14),
  so scores agree exactly; the gate still allows 1e-9 relative, as planned.
- The term dictionary's sparse index (2026-12-14) is not stored: open walks every byte to
  check it anyway, so it builds each block's first term then. A later format may store it
  if opening large segments costs too much; the gates will say.
- Segment integrity (2026-12-14): one CRC-32C over the whole segment, checked at open
  before anything is answered, and every section decoded through a bounded reader that
  throws `segment::FormatError` (a `std::runtime_error`, since bad bytes from a store are
  not a caller's mistake). Format 1 is strict: every section present, in order, tiling
  the bytes, with no unknown kinds; a later format is a new number. Norms are exact term
  counts, not Lucene's one-byte approximation, so a segment scores as the reference index.
  (Norms part SUPERSEDED 2027-01-02: Lucene's one-byte code, Elasticsearch first; below.)
- Aggregations (2026-12-14), as Elasticsearch's terms, histogram (min_doc_count 0),
  date histogram (fixed interval only) and stats: over every document the query matches,
  not the window; a document counts once per bucket, stats take every value; a terms
  aggregation orders by count then value. Each is bounded at 65,536 buckets (search.max_buckets),
  a histogram by the span from its least key to its greatest, so an interval too fine for
  the data is refused rather than truncated.
- Sorting (2026-12-14), as Elasticsearch: every order ends with the id, ascending, so it is
  total and a cursor (`search_after`: the last hit's sort values and id) is exact; with no
  keys the score orders, descending, and is the sort value. A document with several values
  sorts by its least ascending and its greatest descending; a missing value sorts last
  either way unless asked first. A keyword sorts by its indexed (folded) term; a text field
  cannot be sorted; a field the schema lacks sorts as missing. from + size is at most
  10,000; a cursor takes no from and a size at most 10,000.
- Multi-term queries (2026-12-14): prefix, wildcard, regexp and fuzzy score 1, as
  Elasticsearch's constant_score rewrite (Elasticsearch blends fuzzy scores; Fintan does
  not, for now); range, exists and ids score 1 too. A keyword field that folds folds a
  prefix, wildcard or fuzzy value; a regexp is never folded, since folding would change its
  escapes. Bounds as Lucene and Elasticsearch: a pattern at most 1,000 bytes, a regexp at
  most 10,000 states and a repetition count at most 1,000, at most 2 edits. The regexp is
  Lucene's syntax less its optional operators (`~ & @ < > #`) and quoted strings, which are
  refused rather than read as literals; it runs as an automaton, linear in the term. A
  phrase is slop 0, uses each word's whole term (not its n-grams), and scores as Lucene's
  phrase: the sum of its terms' idf times the saturation of its frequency. Bool gains
  `filter`; should is optional when must or filter is given. Range takes number and time
  fields only (time as milliseconds).
- Reference index semantics (2026-12-14), as Elasticsearch: a removal's version is kept, so
  an older put stays out; an equal version replaces (a replay). BM25 is Lucene's over exact
  statistics (N counts documents holding the field); a keyword field has no length
  normalisation. A field's values sit 100 positions apart (`position_increment_gap`). A
  bool with only should clauses needs one unless minimum_should_match says otherwise; at 0
  it matches every document. A term or match on a number or time field is refused.
- Analysis and schema bounds (2026-12-14), matching Elasticsearch where it has one: a term
  is at most 255 bytes (a longer word is dropped but keeps its position, so no phrase
  matches across it; a longer keyword is refused; superseded 2026-12-24 by the keyword
  bound in Decisions: 32,766 bytes, long words cut into pieces); token offsets are bytes of the UTF-8
  given (the server converts for its clients); edge n-grams keep the whole term, the grams
  at its position, at most 64 code points; unfolded text is NFC. A keyword is exact unless
  folded. Field names are 1 to 255 bytes of UTF-8, none starting with `_` (Elasticsearch's
  metadata); at most 1,000 fields. Time is milliseconds since the Unix epoch, a number a
  finite double; a field has several values by repeating its name.
- Fintan is also a server (Tom, 2026-12-14): `fintand`, in this repository as its own
  target, serving the Elasticsearch 8 API, core and aggregations (design 9). It keeps its
  own documents and change log in Dagda at full durability, and its indexes stay derived
  from them. Segment format 1 therefore carries keyword columns, offsets and an ordered
  term dictionary, and adding a field needs no rebuild. Its HTTP and TLS are Dannan's.
- `fintand`'s authentication is a plugin, Lugh the important one (Tom, 2026-12-14):
  one authenticator port; the Lugh plugin is a shared library loaded at run time behind
  a C ABI, as Anghammarad's identity plugin is (Tom chose this over a build-time adapter,
  2026-12-14, so `fintand` never links Lugh); no user store of
  Fintan's own, loopback only with none configured (design 9).
- Permissions (Tom, 2026-12-15): the grants are stored in the cluster and changed through
  Elasticsearch's `_security/role` routes, not kept in configuration: every node sees the
  same ones at once. The plugin takes bearer tokens and HTTP basic, so clients that speak
  only basic can connect. A grant names a scope or a group, as Lugh's access tokens carry
  scopes and not groups (design 9.2).
- What the privileges cover (this session, 2026-12-15; Tom has not ruled on it): read,
  write and manage, none implying another. Creating an index needs manage, by writing to a
  missing one too, so a writer cannot fill the cluster with indexes; a source's new fields
  need write only, as dynamic mapping is Elasticsearch's default. Any privilege on an index
  shows its mapping and settings; a refresh takes write or manage.
- A stored role (this session, 2026-12-15; Tom has not ruled on it): its scopes and groups
  are in Elasticsearch's free-form `metadata`, as `scopes` and `groups`, so a client that
  writes Elasticsearch roles can write ours. What `fintand` cannot enforce in a role (a
  `query`, `field_security`, cluster privileges and the rest) is refused, since ignoring it
  would grant more than the role says. A deleted role is a value saying so, because a
  removed register can come back and would restore the access taken away.
- The plugin's C ABI (this session, 2026-12-15): Anghammarad's shape, cut to what `fintand`
  asks, which is who a token or a user and password names. Its host table gives the log, the
  clocks, the settings and the answer, and no HTTP client or posted tasks: the Lugh plugin
  binds over LDAPS, so it has its own sockets and thread in any case.
- A plugin's table that is refused at start is never called, not even its `stop()` (this
  session, 2026-12-15): a table of another version cannot be trusted to have one where this
  version does. `fintand` does not start then, so nothing is left running.
- An `ApiRequest` carries its caller's `Access`, which grants nothing until set, so a path
  that forgets it is refused; and an empty basic password is refused before any directory
  sees it, as an LDAP bind with one succeeds as anonymous (RFC 4513 5.1.2).
- The first administrator (this session, 2026-12-15; Tom has not ruled on it): a setting
  names the scopes and groups that hold every permission, because stored grants need
  someone to write the first one. It is configuration, so no API can change it.
- Name (Tom, 2026-12-14): Fintan, after Fintan mac Bochra; namespace `fintan::`, target
  `fintan::fintan`, tagline "The Full-Text Index".
- Its own repository (Tom, 2026-12-14), not a directory inside Anghammarad. Remotes:
  `origin` github.com/tomdionysus/fintan (private), `forge`
  git.tomcully.com/tomdionysus/fintan (private, made by Ilmarinen); `develop` is pushed to both.
- Pins (Tom, 2026-12-14: move with Anghammarad, not before): build on what Anghammarad builds on, packaged Dannan 0.14.2 and Dagda 0.8.5, until a
  Dagda on Dannan 0.16 exists (the cut after Dagda 0.9.0, unscheduled; the coordinator,
  2026-12-14). Dagda 0.8.6 fixes `heads().caught_up` staying false after a heal; take it
  when packaged.
- Facts from Dagda's session (2026-12-14) that bear on the design: Dagda's register
  compare-and-set is checked only on the writing node's view, so one winner across the
  cluster needs Dannan's `Registers::apply` or the per-writer register scheme of design 4 (a register per epoch and holder);
  the collector frees objects registers stop naming with no provider of ours.
- The library is installed and exported as Dannan and Dagda are (2026-12-14): a shared
  library whose SONAME and package version are the whole version, found with
  `find_package(fintan <x.y.z> CONFIG)`, because no release promises an ABI yet and a host
  must not load another. `-DFINTAN_BUILD_SERVER=OFF` builds the library alone, for hosts.
- The dependency check confines Lugh's headers to `plugins/auth_lugh/`, and keeps `lugh`
  out of the library's CMake (2026-12-14).
