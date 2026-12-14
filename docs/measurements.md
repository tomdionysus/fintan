# Measurements

Measured, not asserted (design 7): figures to compare one change with the next, not gates.
`tools/fintan_measure [seed]` (built with `FINTAN_BUILD_TESTING` and the server) wires the
index service over the in-memory store and a source of generated corpora (the differential
gates' generator, `fintan/test/generator.h`), and measures two shapes:

- mail-shaped: 1,000 indexes, a corpus of 50 asked for each, one shard each;
- one large index: a corpus of 50,000 asked for, four shards.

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
