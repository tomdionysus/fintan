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
