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

## 2026-12-14, commit after 82705c4, corvus-venus (4 cores, nice 19), seed 1

| Shape | Changes | Indexing | Ticks | Segments | Bytes | Queries | p50 | p99 | Max |
|---|---|---|---|---|---|---|---|---|---|
| mail-shaped | 39,858 | 0.988 s, 40,356/s | 2 | 1,000 | 3,441,022 | 5,000 (182 refused) | 33 us | 201 us | 275 us |
| one large index | 40,240 | 1.162 s, 34,632/s | 5 | 16 | 3,127,529 | 2,000 (73 refused) | 14.4 ms | 122 ms | 198 ms |

The generator gives fewer changes than asked (its ids repeat). Where a large index's query
time goes (its aggregations run over every matching document) is not profiled yet.
