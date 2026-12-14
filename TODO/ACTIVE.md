# Fintan: active plan

## Resume here

Fintan, "The Full-Text Index", is a library and a server. The scaffold and design step 1
(section 8) are done (record: `TODO/COMPLETED.md`): the Unicode layer, the stemmer, the
analyser, the schema and the document, and the in-memory reference index every later format
is tested against (`fintan/reference/`: put and remove by version, the query value
`fintan/query/query.h`, BM25, sort, cursor and window, and the bounded aggregations, with the
request in `fintan/query/search.h`). The design is `TODO/2026-12-14-design.md`;
`CONTRIBUTING.md` holds the rules; `LLMS.yaml` maps the project (re-run the checker,
`build/llms-venv`, after changing it). Dev loop: `build/dev.sh` (incremental Release build
and tests, `-j2`, nice 19) copied to `/root/fintan-work/dev.sh` on a claimed machine, the
tree rsynced to `src/`; touch a file rsync restored to an older time, or Ninja skips it.
Next, in order:

1. Design step 2 (section 8), done: the segment format, its writer and reader, and queries on one
   segment, tests first and differential against the reference index. Pure domain code in
   `fintan/segment/`, bytes in and bytes out, no port: Dagda (objects, chunking past 16 MiB,
   delete bitmaps as objects) is step 3. In three slices, each red then green and committed:
   - 2a, the container and the per-document parts: done (COMPLETED). The format is
     described in `fintan/segment/segment.h`; the reader decodes the per-document parts
     into memory at open (the term dictionary, 2b, is read in place).
   - 2b, terms: done (COMPLETED). Sections 6 (terms) and 7 (postings), keyword ordinals in
     section 4; the term API (`term_count`, `document_frequency`, `postings`, `term`,
     `walk`, `ordinals`) on `Segment`.
   - 2c, queries on one segment: done (COMPLETED), with the segment reader's fuzz target
     (`fintan/fuzz/`), which closed step 2.
2. Next, design step 3 (section 8): manifests, the writer lease, flushes, deletes and the
   host cursor; one shard on Dagda. In four slices, each red then green and committed:
   - 3a, the manifest and the delete bitmap: done (COMPLETED). `fintan/index/manifest.h`
     holds the format, the lease order, the register key and the standing choice.
   - 3b, the store's ports: done (COMPLETED). `fintan/store/store.h`: `Objects`,
     `Registers` and `Leases`, synchronous, `Unavailable` for no answer; the fake in memory
     with faults (`fintan/test/fake_store.h`) and the contract every implementation meets
     (`fintan/test/store_contract.h`). Dagda's adapter moved to 3d, where its fixture is.
   - 3c, one shard over the store's ports: done (COMPLETED). `fintan/index/shard.h`:
     `ShardWriter` (pending puts and removes by version, `due` at its bounds, `flush`
     committing one manifest under its lease and removing every other register of the
     shard) and `ShardReader` (`refresh`, `search`). The differential gates' parts are
     shared in `fintan/test/differential.h`.
   - 3d, in progress. Done: Dagda's adapter (`fintan/store/dagda_store.h`: DagdaObjects,
     DagdaRegisters, DagdaLeases over `dagda::Context`, in the IoC check, through the store
     contract on Dagda's installed fixture `dagda/test/fixtures/cluster.h`,
     `dagda::test::Cluster`; test `fintan/test/store_dagda_test.cpp`). Next, in a new test
     file over the same fixture, three nodes, a ShardWriter and ShardReaders on the adapter:
     (1) writer loss mid-flush, a successor taking over and the reader agreeing with the
     reference; (2) a stale writer's commit ignored (lease taken over with
     `api().leases().take_over`); (3) a node stopped, the shard moving on, the node started
     again with old manifests and refreshing to the new one. Dagda's use of the fixture:
     `dagda/test/context_test.cpp` from line 420. Then the root wires the adapter
     (`tools/fintand.cpp`).
3. Then the rest of section 8: library steps 4 to 7, server steps 8 to 11.

Design checks before step 3: both settled (Decisions, 2026-12-14); the design's section 4
says what changed.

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
  wildcard. Tom's standing order (2026-12-14): commit and push as the work needs.

Who waits on Fintan:
- Anghammarad, on steps 1 to 5, for its mail search (its plan's step 12). Its host
  contract is design 6; the mail host's space is `ang.fintan`, and it supplies its own
  fenced writer and its lease value: holder, epoch, claim time (design 4).

Owed to siblings (their trees, not edited from here):
- Dannan's `LLMS.yaml` lists the Tir stack's projects; Fintan should join that list
  when Dannan's session next touches it.
- Dagda has no `LLMS.yaml`; Fintan's names Dagda by repository until it does.

## Decisions

- Dagda's adapter (2026-12-14). A writer's lease stands only while no later lease stands
  over it, this node's own included: Dagda's keeper lets any lease of the node's stand while
  the node holds the record, and a writer restarted on the same node must fence its old self.
  Object ids are the SHA-256 in hex, so they read in manifests and logs. A register read on a
  space nothing has decoded yet reads its converged head first, rather than answering
  Unavailable for an empty shard. The adapter takes its extent size from the root rather than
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
  matches across it; a longer keyword is refused); token offsets are bytes of the UTF-8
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
- Name (Tom, 2026-12-14): Fintan, after Fintan mac Bochra; namespace `fintan::`, target
  `fintan::fintan`, tagline "The Full-Text Index".
- Its own repository (Tom, 2026-12-14), not a directory inside Anghammarad. Remotes:
  `origin` github.com/tomdionysus/fintan (private), `forge`
  git.tomcully.com/tomdionysus/fintan (private, made by Ilmarinen); `develop` is pushed to both.
- Pins: build on what Anghammarad builds on, packaged Dannan 0.14.2 and Dagda 0.8.5, until a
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
