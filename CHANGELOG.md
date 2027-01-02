# Changelog

## Unreleased

- **Exact whole numbers.** `long`, `integer`, `short` and `byte` are held as 64-bit signed
  integers and `unsigned_long` as an unsigned one, so a value past 2^53 is exact in doc values,
  sort values, `search_after`, `term`, `terms`, range bounds, `terms` aggregation keys and the
  merge of shards' hits. The library gains `FieldType::kLong` and `kUnsignedLong`.
  `min`, `max`, `sum`, `avg`, `stats` and `histogram` stay doubles, as in Elasticsearch.

## 0.1.0 (2027-01-01)

The first release: the library and `fintand`, the Elasticsearch 8 compatible server, on
Dannan 0.14.2 and Dagda 0.8.6.

- **The library, `fintan::fintan`.** Indexes and searches a host's documents on the host's own
  cluster: immutable segments kept as Dagda objects, a writer per shard under a Dagda lease,
  readers that follow each committed manifest, merges run on the background the host hands
  it, and an index rebuilt from the host's source when it is lost (`docs/host-guide.md`).
- **The server, `fintand`.** The root, the index APIs, the document APIs, `_mget`, `_bulk`
  and refresh; `_search`, `_count` and `_msearch` over one index, a list, patterns or `_all`,
  with the common Query DSL, `query_string`, `simple_query_string` and the URL's `q`, sort,
  `from` and `size`, `search_after`, `_source` filtering, `docvalue_fields`, the terms,
  histogram, date_histogram and metric aggregations, and the plain highlighter. A large
  index's shards are searched over the cluster's nodes. `_cluster/health` with its waits and
  the common `_cat` endpoints, as text or JSON. Answers being built are bounded in bytes per
  caller, index and node, and refused past that as Elasticsearch does (429).
- **Sign-in.** An authenticator plugin (C ABI version 1), Lugh's the main one, and the
  `_security/role` routes. With none configured fintand listens on loopback only; off
  loopback it serves TLS 1.3 only, with an ECDSA or Ed25519 certificate. A single-user node
  takes a token kept in its state directory, from loopback only.
- **Stored formats.** Every format is version 1, except the segment, which is written as
  format 1, or as format 2 when a term is longer than format 1 allows (`docs/formats.md`).
  **The next minor release does not read 0.1.0's indexes:** it replaces these formats with
  one new format, and refuses an index of 0.1.0, naming its format, without changing its
  files. An index kept with 0.1.0 must be rebuildable from its source (`docs/host-guide.md`),
  as every index is after a loss.
- **Packages** for Debian 13 from the tomcully.com apt source: `libfintan0.1.0`,
  `libfintan-dev`, `fintand` and `fintand-auth-lugh`, built from this tag with their tests
  run in the build. arm64 comes with the release; amd64 follows, built from the same tag,
  once hosted builds run again.
- Dates are written as Elasticsearch writes them over a long's whole range: a plus sign past
  year 9999, a minus sign and four digits before year 0000, and an aggregation's value on a
  date field cut toward zero, not rounded.

**Known differences from Elasticsearch**, to be removed (README):
- A whole number past 2^53 in a `long` is rounded in doc values, sort values and term queries;
  `_source` keeps it exact. Segment format 3 makes it exact, and the release that brings it
  rebuilds the indexes written before it.
- `fields` and `stored_fields` in a search body are refused as "not yet"; `docvalue_fields`
  is served.
