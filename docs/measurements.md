# Measurements

Measured, not asserted (design 7): figures to compare one change with the next, not gates.
`tools/fintan_measure [seed]` (built with `FINTAN_BUILD_TESTING` and the server) wires the
index service over the in-memory store and a source of generated corpora (the differential
gates' generator, `fintan/test/generator.h`), and measures three shapes:

- mail-shaped: 1,000 indexes, a corpus of 50 asked for each, one shard each;
- one large index: a corpus of 50,000 asked for, four shards;
- code-shaped (`fintan_measure [seed] code` alone): 400 source files of about 36 KB in a
  wildcard field, each search beside the plain scan of every file that it must beat.

It ticks a second of the host's clock apart until every shard has committed its whole
stream, then runs generated requests (scored, with aggregations) round the indexes. A
generated request the searcher refuses is counted and timed as the others. The in-memory
store costs nothing, so these are the library's own costs: analysis, segment writing,
merging and search. The figures on Dagda's three-node fixture are still to come.

## 2026-12-14, the first run (e721235), corvus-venus (4 cores, nice 19), seed 1

| Shape | Changes | Indexing | Ticks | Segments | Bytes | Queries | p50 | p99 | Max |
|---|---|---|---|---|---|---|---|---|---|
| mail-shaped | 39,858 | 0.988 s, 40,356/s | 2 | 1,000 | 3,441,022 | 5,000 (182 refused) | 33 us | 201 us | 275 us |
| one large index | 40,240 | 1.162 s, 34,632/s | 5 | 16 | 3,127,529 | 2,000 (73 refused) | 14.4 ms | 122 ms | 198 ms |

## 2026-12-14, the searcher's match sets as sorted vectors, same machine and seed

A profile of the first run put about half of the large index's query time in
`std::map<uint32_t, double>`, the match set every query node built: a tree node and a
malloc per match, at every level. Match sets are now vectors in document order, merged
linearly, and only the window asked for is sorted.

| Shape | Changes | Indexing | Ticks | Segments | Bytes | Queries | p50 | p99 | Max |
|---|---|---|---|---|---|---|---|---|---|
| mail-shaped | 39,858 | 0.983 s, 40,536/s | 2 | 1,000 | 3,441,022 | 5,000 (182 refused) | 27 us | 175 us | 251 us |
| one large index | 40,240 | 1.276 s, 31,528/s | 5 | 16 | 3,127,529 | 2,000 (73 refused) | 5.8 ms | 57 ms | 121 ms |

Indexing moves by a few per cent between runs; the query figures are the change. What
remained in the profile was allocation: decoding a posting built its positions and offsets
even for a query that needs only the document and its frequency.

## 2026-12-14, postings without positions, same machine and seed

Term, match, prefix, wildcard, regexp and fuzzy queries read postings through
`Segment::documents`, which steps over positions and offsets without keeping them; a
phrase still reads them.

| Shape | Changes | Indexing | Ticks | Segments | Bytes | Queries | p50 | p99 | Max |
|---|---|---|---|---|---|---|---|---|---|
| mail-shaped | 39,858 | 0.926 s, 43,032/s | 2 | 1,000 | 3,441,022 | 5,000 (182 refused) | 25 us | 160 us | 244 us |
| one large index | 40,240 | 1.173 s, 34,313/s | 5 | 16 | 3,127,529 | 2,000 (73 refused) | 4.4 ms | 39 ms | 130 ms |

The generator gives fewer changes than asked (its ids repeat).

## 2026-12-14, over Dagda on three in-process nodes, same machine, seed 1

`MeasureDagda.*` in `fintan/test/measure_dagda_test.cpp`, disabled in the gate (run it
with `--gtest_also_run_disabled_tests --gtest_filter=MeasureDagda.*`): the index service
on node a over Dagda's adapter, every store call counted and timed, and the searches on
node b once it has seen every commit. Smaller shapes than the tool's. The machine was
shared, and the small indexes' time varied from 31 s to 59 s between runs.

| Shape | Changes | Indexing on a | Ticks | b saw it | Queries on b | p50 | p99 | Max |
|---|---|---|---|---|---|---|---|---|
| 200 indexes, 1 shard | 7,951 | 58.8 s, 135/s | 2 | 0.05 s later | 2,000 (69 refused) | 265 us | 653 us | 1.0 ms |
| one index, 4 shards | 16,077 | 1.45 s, 11,101/s | 3 | 0.03 s later | 1,000 (28 refused) | 2.5 ms | 19 ms | 37 ms |

Where the 200 small indexes' time went (their creation included):

| Call | Calls | Time | Each |
|---|---|---|---|
| leases.acquire | 400 | 33.3 s | 83 ms |
| leases.release | 200 | 15.4 s | 77 ms |
| objects.put | 200 | 7.7 s | 39 ms |
| registers.commit | 400 | 40.7 s | 102 ms |
| registers.read | 1,802 | 0.5 s | 0.3 ms |
| registers.list | 1,002 | 0.2 s | 0.2 ms |

Searching and reading are cheap. A woken index costs three of Dagda's round trips
(its writer's lease, its segment, its manifest), each tens of milliseconds and made one
after another on the host's thread, so a tick wakes about 5 to 10 small indexes a
second whatever their size. That bounds a mail host with many mailboxes changing. An
index already awake keeps its lease for `IndexesBounds::idle_ms` (60 s by default) and
pays only the segment and the manifest. Whether to wake indexes concurrently, or to
lengthen the default, waits for the server (ACTIVE, Decisions).

## 2027-01-01, the wildcard check and the hit fetch, code-shaped, buildd, seed 1

buildd (4 Cortex-A76 cores, shared, nice 19), Release. Before is develop b784050's
library with the same tool; after is the fix on `feature/search-cost`. 400 files, 14.4 MB
of content, one shard, one segment. Each figure is the median of five runs; no hits are
asked for unless said. A leaf is a case-insensitive `*abc*` unless said, and "a leaf for
each trigram" is how the code-search host asks for a run of text: one such leaf per
trigram, all required. The scan is `std::string::find` over every file in memory, the
least a search must beat.

| Search | Files | Before | After |
|---|---|---|---|
| scan of every file, common phrase | 400 | 0.27 ms | 0.30 ms |
| scan of every file, rare phrase | 8 | 1.6 ms | 1.8 ms |
| scan of every file, absent phrase | 0 | 16 ms | 26 ms |
| match_all | 400 | 0.08 ms | 0.08 ms |
| one leaf `*std*` | 400 | 459 ms | 0.089 ms |
| one leaf `*std*`, 10 hits | 400 | 414 ms | 0.093 ms |
| one leaf `*quo*` | 8 | 8.2 ms | 0.008 ms |
| one leaf `*std*`, this case (checked) | 400 | 409 ms | 0.17 ms |
| a leaf for each trigram, common phrase (22 leaves) | 400 | 9,253 ms | 0.56 ms |
| a leaf for each trigram, rare phrase (25 leaves) | 8 | 608 ms | 0.11 ms |
| a leaf for each trigram, absent phrase (11 leaves) | 400 | 4,600 ms | 0.31 ms |
| common phrase between stars, either case | 400 | 1,090 ms | 2.3 ms |
| common phrase between stars, this case | 400 | 1,084 ms | 0.82 ms |
| rare phrase between stars | 8 | 26 ms | 0.12 ms |
| absent phrase between stars, either case | 0 | 731 ms | 22 ms |
| absent phrase between stars, this case | 0 | 723 ms | 17 ms |

The scans varied between the runs (the machine was shared): the absent phrase's scan read
every byte both times, 16 and 26 ms. Indexing was 2.2 s before and 2.6 s after, the
same code, so that too is the machine.

What changed: a leaf the trigrams prove (stars around three ASCII bytes, either case, or
stars alone) reads no value; any other wildcard reads each candidate's value in place,
not copied, and a pattern of ASCII runs and stars is matched on the bytes, with no
decoding and no table over every character. The host's absent phrase shows what is left:
every file holds each of its trigrams, so the leaves prove 400 candidates that the host
must then confirm, and the long wildcard reads every file, as a scan does. Positional
trigrams or skip data would narrow that (design 10, the audit's ceilings in ACTIVE).
The server's hit fetch is not in these figures: a search with `_source: false` and
nothing else of the store now fetches nothing (`ServerSearch.FetchesNoHitThatAsksNothingOfTheStore`).

## 2027-01-01, the hit fetch over Dagda, buildd

Three in-process Dagda nodes (`MeasureDagda.DISABLED_HitFetch`), Release, one run. 171
documents of about 36 KB (6.2 MB) written on a, then fetched on b as a search's hits are,
each store call timed. One by one is what `DocumentStore::get` does for each hit: two
register lists (the index's terms and the document's registers, each first reading the
space's converged head) and an object get. A page is `DocumentStore::get_many`: every
register read after one head read, then the sources got 32 at once.

| Fetch | A hit | Whole | Register calls | Object calls |
|---|---|---|---|---|
| one by one, before (develop 4a7e985) | 3,472 us | 594 ms | 342 lists, 434 ms | 171 gets, 155 ms |
| one by one, after | 3,126 us | 535 ms | 342 lists, 379 ms | 171 gets, 150 ms |
| pages of 10 | 804 us | 137 ms | 18 list_many, 101 ms | 18 get_many, 34 ms |
| one page of 171 | 541 us | 92 ms | 1 list_many, 63 ms | 1 get_many, 28 ms |

The register reads were 73% of the cost, not the object gets: a list costs its head read,
and each hit had two. A page now reads the head once and the terms once for each index; the
document prefixes (0.37 ms each) are what is left, and the sources come back in a fifth of
the time side by side. The whole reply as the code-search host asks it (one page of 171 sorted by path,
`_source: ["path", "blob"]`, each source parsed and filtered) took 0.46 ms a hit on three
nodes and 0.42 ms on one, the fetch about 72% of it; writing the 30 KB answer, under 1 ms.
The work count is `ServerDocumentStore.APageOfHitsIsOneListAndOneGet`
and `ServerSearch.AnswersInElasticsearchsShape` (one fetch for the page).

## 2027-01-01, ceiling 4, doc values from the index, buildd

The same run's last step (`MeasureDagda.DISABLED_HitFetch`), Release, best of 20. The 171
documents' path and blob, as keywords, in one segment. Each reply is built by
`segment::search` and `search_reply`, with a store that counts what it is asked: it was asked
nothing. This is the code-search host's new request, `_source: false` and
`docvalue_fields: ["path", "blob"]`, set against the same search without fields and against
the same values read from the sources.

| Reply, one page of 171 sorted by path | Whole | A hit | Bytes |
|---|---|---|---|
| `_source: ["path", "blob"]`, fetched (one node) | 69 ms | 409 us | 30,501 |
| `_source: ["path", "blob"]`, fetched (three nodes) | 115 ms | 681 us | 30,501 |
| `_source: false` | 0.97 ms | 5.7 us | 16,076 |
| `_source: false`, `docvalue_fields: ["path", "blob"]` | 2.02 ms | 11.8 us | 31,014 |

The doc values cost about 6 us a hit over the plain search: two ordinal reads and a term
each, and the JSON. That is about 34 times less than the fetch on one node and 55 times
less on three. The work count is `SegmentFields.GivesEachHitItsValuesReadForTheWindowOnly`
(8 values read for a window of 3 from 5 among 50) and
`ServerApi.DocValueFieldsAskNothingOfTheStore`.

## 2027-01-01, the first search that meets a segment, buildd

`MeasureDagda.DISABLED_FirstSearch`, Release, one run, three in-process Dagda nodes. The
index holds 400 code-shaped files (5.3 MB of content, about 13 KB each as the code-search
host's are) as one shard of one segment, 5.85 MB indexed. It is written on a. On b, a fresh
`Indexes`, as a started server has, runs the host's narrowed grep six times: a wildcard on
the content, sorted by path, with `docvalue_fields` path and blob. Then a second fresh one
runs it six times more.

| Search | Start 1 | Start 2 | Store calls |
|---|---|---|---|
| first | 73.3 ms | 114.1 ms | 1 object get (17 ms; 37 ms), 1 list, 1 read (1.2 ms) |
| second | 1.4 ms | 2.0 ms | 1 list, 1 read (1.1 ms; 1.7 ms): the refresh |
| third to sixth | 0.5-1.0 ms | 0.5-0.9 ms | |

The first search is 50 to 80 times the later ones, as the host saw (161-221 ms, then 2-4).
This is not only the first search after a start. Any search meets a segment its reader does
not hold, and opens it inside the search, in `ShardReader::refresh`: after a start, after a
flush or a merge (a merge's is the largest), or after the reader bound lets the index go.
Opening the segment costs:

- It reads the segment from the store whole: one 5.85 MB object, 17 to 37 ms.
- It decodes it (`Segment::open`): the rest, about 55 to 75 ms. This is inferred as the
  remainder, since the search itself is under 1 ms after; it is not timed alone.

A search that finds the segment held pays only the refresh, a register list and read.
Measured only; nothing is changed.

## 2027-01-01, `Segment::open` by stage, buildd

`MeasureDagda.DISABLED_SegmentOpen`, Release, one run at each size. The segments are built
from the code-shaped files of the first-search measurement, with path and blob as keywords
and content as a wildcard. Each stage is timed as it ends, through a `passed` function on
`open` that only this measurement uses. It is therefore kept off develop, on commit 752a9ab
(branch `measure/segment-open`); run the figures again from there.

| Stage | 400 files, 5.85 MB | 4,000 files, 57.9 MB |
|---|---|---|
| checksum (CRC-32C of every byte) | 23.1 ms, 67% | 227.9 ms, 67% |
| fields, ids, norms, columns | 0.3 ms | 1.5 ms |
| stored (the wildcard's values, decoded and copied) | 1.8 ms, 5% | 19.2 ms, 6% |
| dictionary (every term, every posting checked) | 9.3 ms, 27% | 91.8 ms, 27% |
| whole | 34.4 ms, 5.9 ms a MB | 340.4 ms, 5.9 ms a MB |

- The cost is linear in the segment's bytes. At this rate the code-search host's 1.3 GB root
  costs about 7.7 s to open and its 234 MB one about 1.4 s.
- Two thirds of it is the checksum. `crc32c` (fintan/segment/encoding.cpp) goes a byte at a
  time through a table, about 250 MB/s.
- Opened alone, a segment costs 34 ms. That is less than the 55-75 ms inferred from the first
  search on three loaded nodes, so part of the remainder there was elsewhere.


## 2027-01-01, CRC-32C by slicing-by-8, buildd

`MeasureCrc32c.DISABLED_Throughput` (fintan/test/segment_encoding_test.cpp), Release, 64 MiB
of random bytes, best of five runs of each. buildd is a Raspberry Pi 5, four Cortex-A76 cores,
shared, at nice 19. The format is unchanged: both give the same checksum.

| `crc32c` | Throughput | Per MB |
|---|---|---|
| a byte at a time through one table (before) | 224 MB/s | 4.47 ms |
| slicing-by-8, eight tables, bytes read one at a time | 1006 MB/s | 0.99 ms |

- 4.5 times the speed. At the stage shares above, `Segment::open` falls from about 5.9 to
  about 2.8 ms a MB, with the dictionary now the larger part.
- At 1 GB/s on this machine, the CPU's own CRC-32C instruction is not needed yet.
