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

1. Design step 2 (section 8): the segment format, its writer and reader, and queries on one
   segment, tests first and differential against the reference index. Pure domain code in
   `fintan/segment/`, bytes in and bytes out, no port: Dagda (objects, chunking past 16 MiB,
   delete bitmaps as objects) is step 3. In three slices, each red then green and committed:
   - 2a, the container and the per-document parts. `segment/encoding.{h,cpp}`: LEB128
     varints, zigzag, a little-endian fixed reader and writer, CRC-32C (Castagnoli,
     constexpr table), and a bounded `Reader` over a byte view that throws
     `segment::FormatError` (a `std::runtime_error`: bad bytes from a store are not a
     caller's mistake) on any overrun. `segment/writer.{h,cpp}`: `SegmentWriter(schema)`,
     `add(document)` (validated as the reference index does; a repeated id throws),
     `finish()` gives the bytes. `segment/segment.{h,cpp}`: `Segment::open(bytes)` checks
     everything before it answers. Format 1, little-endian: magic "FNTS", format 1, the
     schema version, then sections (kind, length, body), a directory of sections, the
     CRC-32C of all before it, and the magic again. Documents are numbered in host-id order,
     so number order is id order. Sections: the field table (name, type, options, as the
     segment was written: a segment is self-describing under schema evolution); the
     document map (prefix-compressed ids, versions); norms (each text field's term count
     per document, exact, as the reference index scores; with per field the documents
     holding it and the sum of lengths); columns (number and time: each document's values,
     ascending; keyword: each document's ordinals in the field's term order); stored
     fields (each document's stored values in order). Tests: round trip of every part,
     and every truncation and every single-byte flip of a sample refused.
   - 2b, terms. Per text and keyword field a term dictionary, terms in byte order in
     blocks of 32, each prefix-compressed (shared length, suffix, document frequency,
     postings offset), with a sparse index of each block's first term; postings as
     delta-varint document numbers and frequencies, positions (text only, delta, with the
     reference index's gap of 100 between values), and for a stored text field each
     position's value number and byte offsets (for highlighting, step 10). The reader
     gives exact lookup, an ordered walk from a prefix, and a full walk a predicate filters
     (wildcard, regexp and fuzzy through `query/term_match`). Tests against the
     reference index's terms on sample documents.
   - 2c, queries on one segment. `segment/searcher.{h,cpp}`: a `query::Request` over one
     segment and a set of deleted document numbers: every query, BM25, sort, cursor,
     window and aggregation, with the reference index's semantics and bounds. BM25 takes
     its statistics from the segment, deleted documents included (as Lucene; step 3 sums
     them in manifests). The differential gate: generated corpora (a seeded generator in
     the test, over small vocabularies so terms repeat) and generated requests, the same
     answer from both: ids, order, sort values and aggregations exactly, scores within
     1e-9 relative; with deletes, all but scores (the reference index forgets a removed
     document's statistics). And the first fuzz target, the segment reader
     (`fintan/fuzz/`, libFuzzer, built under `FINTAN_BUILD_FUZZ`).
2. Before step 3: settle the two design checks below.
3. Then the rest of section 8: library steps 3 to 7, server steps 8 to 11.

Open design checks (before step 3, manifests and the lease):
- A stale writer's register can reappear after removal and pin its segments: the current
  writer removes lower epochs whenever it sees one, not only at takeover.
- Confirm with Dagda that a lease's epochs only increase across holders.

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
  fenced writer and epoch (design 4).

Owed to siblings (their trees, not edited from here):
- Dannan's `LLMS.yaml` lists the Tir stack's projects; Fintan should join that list
  when Dannan's session next touches it.
- Dagda has no `LLMS.yaml`; Fintan's names Dagda by repository until it does.

## Decisions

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
  cluster needs Dannan's `Registers::apply` or the epoch-per-register scheme of design 4;
  the collector frees objects registers stop naming with no provider of ours.
- The library is installed and exported as Dannan and Dagda are (2026-12-14): a shared
  library whose SONAME and package version are the whole version, found with
  `find_package(fintan <x.y.z> CONFIG)`, because no release promises an ABI yet and a host
  must not load another. `-DFINTAN_BUILD_SERVER=OFF` builds the library alone, for hosts.
- The dependency check confines Lugh's headers to `plugins/auth_lugh/`, and keeps `lugh`
  out of the library's CMake (2026-12-14).
