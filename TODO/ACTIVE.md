# Fintan: active plan

## Resume here

Fintan, "The Full-Text Index", is a library and a server. Step 1, the scaffold, is done
(record: `TODO/COMPLETED.md`): both targets build, `fintan_tests` holds the version test,
the IoC check and the dependency check, and the installed package is proven by a host in
`test/package/`. The design is `TODO/2026-12-14-design.md`; `CONTRIBUTING.md` holds the
rules; `LLMS.yaml` maps the project (re-run the checker, `build/llms-venv`, after changing
it). Next, in order:

1. Design step 1 (section 8): the schema, the analysers (UAX #29 word segmentation, NFKC
   case folding, stemming and n-grams as options) with the UCD tables generated at build
   time from data files kept in the tree, and the in-memory reference index every later
   format is tested against. Tests first, from UAX #29's and UAX #15's own test files.
   Part 1a, the Unicode layer, is done (COMPLETED). Dev loop: `build/dev.sh`
   (incremental Release build and tests, `-j2`, nice 19) copied to
   `/root/fintan-work/dev.sh` on a claimed machine, the tree rsynced to `src/`.
   Part 1b, the stemmer, the analyser, the schema and the document, is done (COMPLETED).
   Part 1c, tests first: the in-memory reference index every later format is
   tested against (`fintan/reference/`): put and remove documents (the host's version
   wins), term, phrase, prefix, wildcard, regexp, fuzzy and range queries with `must`,
   `should` and `must_not`, BM25 or a field sort, a window and a cursor, and terms,
   histogram, date histogram and stats aggregations, each bounded.
   In three slices, each red then green and committed; next is 1c-iii:
   - 1c-i: `ReferenceIndex(schema)`: `put(document)` (validated; a version lower than the
     one held is ignored and reported), `remove(id, version)`, `size()`; queries as a
     plain value (`fintan/query/query.h`: term, match (the field's analyser applied to the
     query text, any term), bool with must, should, must_not and minimum_should_match);
     `search(query, from, size)` gives hits {id, score} by BM25 (Lucene's: k1 1.2, b 0.75,
     idf ln(1 + (N - n + 0.5)/(n + 0.5)), field length as term count), ties by id.
     Done (COMPLETED).
   - 1c-ii: done (COMPLETED).
   - 1c-iii, in two parts. Sort, cursor and window: done (COMPLETED). Next, the
     aggregations: terms, histogram, date histogram (fixed interval in milliseconds) and
     stats, on number, time and keyword fields, over the hits a request's query matches
     (not its window), each bounded at 65,536 buckets (Elasticsearch's search.max_buckets),
     a terms aggregation by its size (most documents first, then the term). Add them to
     `query::Request` (`fintan/query/search.h`) as named aggregations and their results to
     `reference::Results`. Tests first, red on stubs, then green, COMPLETED and this list.

2. Before step 3: settle the two design checks below.
3. Then the rest of section 8: library steps 2 to 7, server steps 8 to 11.

Open design checks (before step 3, manifests and the lease):
- A stale writer's register can reappear after removal and pin its segments: the current
  writer removes lower epochs whenever it sees one, not only at takeover.
- Confirm with Dagda that a lease's epochs only increase across holders.

The gate, as run for step 1: rsync the tree to a cluster machine under a claim, then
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
