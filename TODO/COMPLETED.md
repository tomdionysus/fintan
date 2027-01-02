# Fintan: completed

The record, newest first.

## 2027-01-02: format 3's columns (step 2, part)

Columns under A1 (all, dense, sparse, by exact size, dense on a tie) with A2's starts, u64
counts, fixed-width values and per-block bounds (-0.0 least, 0.0 greatest; an empty block
holds the type's greatest then least); open checks every count and start against the bytes
left, order, finiteness and bounds. `segment::Limits` for the writer and merge. Also e's
server terms tests, g's fuzzer seed, ci.sh listed() mended. 511/511 (5 disabled); 9 breaks,
each failing once; fuzz build 60 s, no crash. Range skipping moves to step 4 (LDC).

## 2027-01-02: exact long and unsigned_long (31bc6a7, reported to LDC; not yet accepted)
- `FieldType::kLong` (5) and `kUnsignedLong` (6). `schema::Value`, the segment's columns
  (`Segment::integers`), `query::Bound` (`query::Number`) and `SortValue` hold int64 and
  uint64, compared exactly (fintan/query/search.cpp). An unsigned long is held shifted by 2^63
  in memory (Decision 2027-01-02). The mapping, term, terms, range, search_after, JSON out,
  the merge and shard codec 4 carry them; histograms and stats stay doubles.
- `ServerApi.ALongPast2To53IsExact` enabled (red in 07c6e92);
  `WholeNumbersAtTheEndsOfTheirTypesAreExact` new (one shard and three), its break failing it
  once. Eight tests now expect exact integers where they expected doubles.
- Gate: 499 of 499 on neptune Release, 5 disabled. segment_fuzz.cpp is not compiled yet
  (fuzzing off).

## 2027-01-02: format 3 step 2, the first part (accepted by LDC through ec8167d)
- 10e6a2f and 42640c5: the 0.1.0 fixture (`fintan/test/data/store_0_1_0.h` and its maker),
  `FakeCluster::hold` and `format3_refusal_test.cpp`: six refusals by kind, with the store left
  as it was. a76e878: B11's whole-shard rebuild, a guard proved by one break.
- 63dac98, stage A: every file writes `segment::kFileFormat` = 3, and `check_format` gives
  section 6's refusal for 0.1.0's formats and "format N is not known" for others. The record
  holds a fixed u64 incarnation after its format. `OldWriter` was retired with its data and
  maker. Whole suite with -Werror: 493 pass, 6 disabled.
- c683d55 (red) and bca0c6f (mend): the name's count at `/incarnation/{name}`. Create writes it
  in the record's commit, and drop leaves it without reading the record. Touched suites: 90 pass.
- b3b7833: LDC's two guards beside red 2, each proved by one break. ec8167d: the design texts.

## 2027-01-02: format 3 step 1, the number and time types in Elasticsearch 8.17.0's words
- The mend (LDC, on acceptance): at replay a float infinite at its precision goes to its type's
  nearest finite end, its multi-fields kept; before, the field was dropped. The replay test
  gained a half_float and a multi-field, red on the old code (f, f.k and h missing), then green;
  whole suite 488 of 488 (6 disabled) on buildc.

- At the API, a byte, short, integer, long or unsigned_long value outside its type's range is
  refused. So is a fraction or a string under `coerce: false`, a float or half_float that is
  infinite at its precision, and a date_nanos before 1970 or after 2262-04-11T23:47:16.854775807.
  Each refusal is `document_parsing_exception`, with Elasticsearch's own reason after fintand's
  "failed to parse field [f] of type [t]: ".
- `coerce` is parsed (not on unsigned_long), written back, read back, and may change in a merge.
- Replay (B11) checks nothing. It truncates, and clamps to the 64-bit type's ends.
- float and half_float values are kept at their own precision.
- Queries:
  - term and match: a fraction, or a value past the type, matches nothing.
  - terms: fractions are dropped, and a value past the long's range (the int's, on the
    smaller types) is a 400. unsigned_long drops such a value.
  - range and query_string ranges: an out-of-range bound is a 400.
- A sort across indexes refuses LONG against DOUBLE, and unsigned_long against any other type.
  Aggregations still widen.
- Tests:
  - Four new tests, each red on its own break, run once.
  - The whole suite on buildc: 488 of 488 (6 disabled).
  - On the way, a range on a field one index lacks dereferenced a null field, caught by
    `Several.AggregatesAsOneIndexHoldingEveryDocument`.

## 2027-01-02: the 0.1.0 arm64 packages staged for signing

- Built at the tag in a fresh trixie container on buildd: 519 of 519 tests in the build (6
  disabled), lintian clean. Nine files (seven .debs, .buildinfo, .changes) staged in
  `tomcully-apt/incoming/fintan/0.1.0/`, their sha256s checked on both sides and sent to LDC
  for Tom's signing. Logs on buildd in `/root/fintan-deb-0.1.0/`.
- Installed in a second fresh trixie against the served repo: the runtime packages resolve
  to libdannan0.14 0.14.2 and libdagda0.8.6 0.8.6; `--version`, `--help`, the man page and an
  unknown option (rc 2) as fintand(1) says. A single node: 401 without the token, 200 with
  it; a taken HTTP port rc 1; SIGTERM rc 0.
- `libfintan-dev` needs `libdannan-dev=0.14.2` named while 0.15.0 is the candidate (apt 3.0
  does not go back by itself).

## 2027-01-02: release 0.1.0 tagged (2b3553a on b3396be)

- `feature/debian` merged (b3396be): debian/, the pins, the GCC -Werror mend, dates as
  Elasticsearch writes them, the Lugh client at LUGH_TAG 0.8.1 and the Lugh plugin in every
  gate but coverage (0429574), --no-undefined only without a sanitizer (bd3729d), the plugin
  kept mapped under ASan (a63c26e), 0.1.0's notes on the next minor refusing its indexes
  (17ecd03).
- Gates on the cluster (hosted CI cannot run): release 484 of 484 with the consumer linked
  (buildd `gate-0.1.0-release.log`); ASan+UBSan 484 of 484 (builda `gate-0.1.0-asan.log`);
  TSan 484 of 484, 0 warnings (`gate-0.1.0-tsan.log`). The Lugh plugin's 35: TSan 35 of 35,
  four libraries instrumented; release 35 of 35 under -Werror; ASan+UBSan 35 of 35, rc 0
  (`gate-0.1.0-asan-plugin.log`), with the real-dlclose run kept as
  `gate-0.1.0-asan-plugin-lsan-red.log` (35 of 35, no ASan or UBSan report, only the 8-byte
  orphan). At the tag commit the release tree, plugin on, built all 145 steps with 0 warnings
  and the 35 passed.

## 2027-01-01: CRC-32C by slicing-by-8, no machine names, release 0.1.0 prepared (9bca01a)

- `crc32c` by slicing-by-8, format unchanged: 1006 MB/s against 224 on buildd (Pi 5). The
  tests compare it with a bit-by-bit reference and the old one-table function at every length
  0-64 and start 0-7, and split it anywhere. Break (tables 6 and 7 swapped): the three Crc32c
  tests red. Gate: 518/518, 6 disabled, buildd:/root/fintan-work/gate-crc-slicing.log. LDC
  accepted 34ebaa7 and left the CPU instruction closed.
- Build machines are builda to builde in tracked files; private paths out (cef190a).
- CHANGELOG.md's first entry; README, docs/formats.md and the map say 0.1.0 is released.

## 2027-01-01: the long past 2^53 as a known difference, open timed by stage, the format 3 draft (07c6e92)

- `ServerApi.DISABLED_ALongPast2To53IsExact` confirms LDC's finding: ...993 reads as ...992
  in doc values and sort values, and a term query matches both. It is disabled until format
  3, and the README lists it among the known differences.
- `Segment::open` costs 5.9 ms a MB, linear, at 5.85 MB and 57.9 MB. 67% of that is the
  CRC-32C, 27% the dictionary, and 5-6% the stored values. The timing hook is kept off develop,
  on 752a9ab, branch `measure/segment-open`. segment.h now says open reads formats 1 and 2.
- The format 3 design was drafted in `TODO/2027-01-01-format-3.md`.
- Gates: 516 of 516 on buildd, 5 disabled; `tools/ci.sh check` clean; LLMS.yaml passes.

## 2027-01-01: ceiling 4, `docvalue_fields` from the index, and `took` holding the fetch (`feature/hit-fields`)

- Tom: Fintan is an Elasticsearch server first. So the body takes `docvalue_fields` (doc
  values, which is what the index holds), and `fields` stays "not yet".
  - The library: `query::Request::fields`, `query::Hit::fields` and `Work::fields_read`.
    `fill_fields` reads the window's hits alone (`from + size` on each shard), each from the part holding it live; a text or
    wildcard field is refused. The shard wire is at version 3, and 1 and 2 are refused.
  - The server: strings or `{"field": x}`. A pattern, `format` or a wildcard field is "not
    yet", and a text field gets Elasticsearch's fielddata error. The reply's `"fields"` asks
    nothing of the store.
  - `took` is asked after the fetch, as Elasticsearch's holds its fetch phase (the code-query tool's finding).
- Measured (docs/measurements.md): 171 hits of the code-query tool's shape take 2.02 ms from the index,
  against 69 ms fetched on one node (115 ms on three).
- Gates:
  - `SegmentFields.*` (4): by count, 8 values read for a page of 3 from 50.
  - `ServerSearch.GivesDocValueFieldsFromTheIndexWithoutTheStore`.
  - `ServerShardCodec` (fields round trip; versions 1 and 2 refused).
  - `ServerApi.ASearchsTookHoldsItsFetch` and `ServerApi.DocValueFieldsAskNothingOfTheStore`.
- Breaks, run once:
  - Fields filled before the page is cut: red, 50 reads for 8.
  - `took` measured before the fetch: red, 0 for 30.
  - Both restored.
- Suite 516 of 516, 3 disabled; `tools/ci.sh check` clean.

## 2027-01-01: a page's reads stop at the first failure (LDC on 416ad65, `feature/get-many-stop`)

- `DagdaObjects::get_many` kept starting reads after a failure: a page of N failed after
  ceil(N/32) deadlines. `store::at_once` (fintan/store/at_once.h) now runs both batches: with
  `stop` (get_many) nothing is started once a failure is seen, what is under way is drained,
  and the failure given is the first by position; `put_many` runs without it, each put being
  its own edit's answer.
- Gates: `StoreAtOnce.*` (4, by count: at most a window started when the first fails, more
  than two windows asked; the first's failure given). Break run once (the stop dropped):
  red, 71 started for 32; restored. Suite 509 of 509, 3 disabled; `tools/ci.sh check` clean.
- The hit-fetch measurement gained the whole reply on one node and three (docs/measurements.md).

## 2027-01-01: ceiling 3, the batched `_source` fetch (`feature/hit-fetch`)

- Measured first: a hit's fetch was two register lists (the index's terms, the document's
  registers), each reading the space's converged head first, and an object get. On three
  nodes, 171 hits of 36 KB: 3.47 ms a hit, the lists 73% of it.
- The ports gained `Registers::list_many` (one view for several prefixes) and
  `Objects::get_many` (serial by default; the Dagda adapter reads 32 at once, as `put_many`
  writes). `DocumentStore::get_many` reads each index's terms once and each document's prefix
  from one head read, then the sources together. The search reply's `Fetch` takes the page.
- After: 0.80 ms a hit in pages of 10, 0.54 ms as one page of 171 (docs/measurements.md).
- Gates: `ServerDocumentStore.APageOfHitsIsOneListAndOneGet` (one list, one get for a page
  of seven over two indexes; each answer as `get` gives it) and `ServerSearch.Answers...`
  (one fetch for the page). Breaks, run once: a get per source in `get_many` (red, 4 gets
  for 1) and a fetch per hit in `search_reply` (red, 2 for 1); restored. Suite 505 of 505,
  3 disabled; `tools/ci.sh check` clean; LLMS.yaml passes.

## 2027-01-01: step 4's follow-ups, for LDC (`feature/node-down-window`)

- The window is stated in design 9.4, "After an owner stops". A node forwards only to an owner
  in its active roster (`NodeOwners::node_of`). So after the owner stops, a write forwarded to
  it answers 503 "may have been made" for at most that node's `dead_after` after it last heard
  the owner. After that the write is tried here. The client reads the document again before
  it retries.
- Its step in ServerClusterOneDown: a `_bulk` of e and f through n1 straight after n2 stops.
  Each item answers 201 or 503, either. Once n2 is back, each document is whole on every node
  or on none: its get, its source, and its search by its own word agree. An item answered 201
  is there. The break marked a silent owner's items 201 in `Gathered::take`, and the case
  went red ("e was answered created"); the source was then restored.
- A finding from that run, read rather than rerun: the search straight after n2 stopped
  answered 200 with no hits on both left nodes. A small index is read on the node itself, and
  that node's view follows the owner's a little later (design 9.4). The test never waited for
  the left nodes to search n2's writes, though the plan said they read them back. It now
  waits for that before n2 stops, within the default bound.
- Gates: 504 of 504 on buildd, 2 disabled; `tools/ci.sh check` clean; LLMS.yaml passes.

## 2027-01-01: step 4, the one-node-down case (`feature/node-down`)

ServerClusterOneDown.TheTwoLeftAnswerAndWriteOnAndTheThirdBackAnswersTheSame, R=3. n2 makes
/code and writes a, b and c; every copy is paid; then n2 stops. The two nodes left answer
search and get at once, never an error. The wait is a condition with a 30 s bound; its
working is in the comment (dead_after 0.5 s, plus absence 0.5 s, plus a majority commit, is
about 1.5 s, times 20). It ends when both left nodes see n2's owner lease taken. Writes then
come from each of the two. n2 returns and all three answer the same; n2's old lease no longer
stands, and the copies owed to it are paid. The windows are short by Tom's ruling: the
fixture's `Fintand` and `Processes` take the lease absence; `down_last` and `back` were added.
The test asserts outcomes only.

- The first run was red, and that was read as a finding, not rerun. n0 had taken the lease,
  but n1 still saw n2's record, so it forwarded a write to n2 and got 503 ("may have been
  made"). That is an answer the level allows, so the wait now covers both left nodes' views.
- The break: an absence window of 10 minutes in `DagdaLeases::acquire` turned the test red
  at the wait (31.9 s). The source was restored afterwards.
- Gates: 504 of 504 on buildd, 2 disabled; `tools/ci.sh check` clean; LLMS.yaml passes.

## 2027-01-01: the missing-segment backoff, source and merge (3b, LDC on 12528ff)

`feature/missing-backoff`. A shard whose manifest names an object the store does not return
is asked again `missing_retry_ms` (1 s) after it was found so, the wait doubling to
`missing_retry_max_ms` (60 s); within its wait it is not asked and its index stays in line,
unavailable (12528ff asked at a flat rate, and only when the host said the index changed).
A running writer's merge that meets a missing input lets the shard go, to be opened again
by the same rule and rebuilt past `missing_ms`. fintand's document store answers
`store::Unavailable`, not `runtime_error`, for a source it does not get back, so a rebuild
(a walk of the live documents from the empty cursor, never the log alone) waits for it
rather than failing the tick or passing the document; the port's comment says so. Three
tests, each red under its one break: AShardWhoseSegmentsAreAwayIsAskedOnABackoff,
AMergeWhoseInputIsAwayIsAskedAgainThenRebuilt, ASourceTheStoreDoesNotReturnIsUnavailable.
Index and store suites 80 of 80; whole suite 503 of 503, 2 disabled (buildd).

## 2027-01-01: a segment the store does not return: retry, then rebuild (Tom's ruling)

- `index::MissingObject`, a `store::Unavailable`: shard.cpp's `fetch` throws it for an
  object a manifest names and the store does not return, in place of `FormatError`, so the
  writer, a reader and a merge treat it as unavailable. At Dagda 0.8.6 such a read answers
  not found when the only holders are away, so it is not proof of a loss.
- `Opening::afresh` for `ShardWriter`: the standing manifest's lease order and generation,
  with no segments and no cursor. `Indexes::open_writers` tries the standing manifest
  first. Once `IndexesBounds::missing_ms` (300000) has passed since a shard was first found
  so, it reopens the shard afresh from the source's first change and reports it in
  `TickReport::rebuilt`. fintand logs a rebuild at warn.
- Tests: `IndexesWriting.AShardWhoseSegmentsAreAwayIsAskedAgain` (one break, `fetch`
  throwing `FormatError` again: red) and `IndexesWriting.AShardWhoseSegmentsStayAwayIsRebuilt`
  (one break, never reopen afresh: red, the other test green). Fake: `hide_objects` and
  `bring_back_objects`. Index suites 62 of 62; whole suite 500 of 500, 2 disabled (buildd).

## 2027-01-01: every object at `persisted` (durability mend, step 1)

- `DagdaObjects` names `Durability::persisted` for put and put_many (one helper), never
  Dagda's default, `replicated`: a segment or a source is acknowledged on the disk that took
  it and Dagda pays the owed copies afterwards (design 2 and 4; Tom, 2027-01-01, sources
  included). The `write_copies` settings comment is in Dagda's words: a target, never a gate.
- Tests: `StoreDagda.APutIsTakenOnTheOneDiskLeft` (three nodes, two stopped: put and
  put_many taken; one break, `replicated`, run once: red, the put refused) and
  `StoreDagda.APutNoDiskCanTakeIsUnavailable` (the one member up hosts no extents: put
  throws `store::Unavailable`, each put_many item fails). StoreDagda 5 of 5; whole suite
  498 of 498, 2 disabled (buildd).

## 2027-01-01: the search cost fix: the wildcard check and the hit fetch

- `segment::Work` (documents_checked), an optional `Work*` through `search`, `share` and
  `Run`: a search's cost held by a test with no clock. `Segment::stored_of`: a document's
  stored values in place, not copied. `query::proven_by_trigrams`: stars alone, or stars
  around one run of three ASCII bytes, letters in either case, read no value (the host's
  `*abc*` leaf). `query::WildcardPattern`: the pattern read once; ASCII runs and stars
  matched on the bytes (ends anchored, not overlapping; runs leftmost in order), any other
  on code points as before. Term and Prefix on a wildcard field compare without copying.
  `search_reply` fetches a hit only when the reply shows something of the store (source,
  highlight, version, sequence number); otherwise a hit is what the index holds.
- Tests: `SegmentWildcard.ReadsNoValueWhenTheTrigramsProveTheMatch`,
  `ServerSearch.FetchesNoHitThatAsksNothingOfTheStore` (both red by assertion on the
  plumbing alone), `TermMatch.AWildcardOfPlainRunsIsAnchoredAtItsEnds` (one break: the
  overlap guard dropped), `Trigram.ALeafOfThreeBytesBetweenStarsIsProvenByItsTrigram` (one
  break: every pattern proven). Whole suite 496 of 496 (buildd).
- `tools/fintan_measure [seed] code`: the code-shaped shape. Before and after on buildd
  (docs/measurements.md): one `*std*` leaf 459 ms to 0.089 ms; a leaf for each of 22
  trigrams 9.3 s to 0.56 ms; a long wildcard whose trigrams every file holds 731 ms to
  22 ms, about a scan.

## 2026-12-31: a local node's token (Tom's ruling)

- `auth.local_token: true`: `<cluster.state>/local-token`, made at the first start from the
  CSPRNG (32 bytes, 43 base64url characters) through the injected random function, mode 0600
  (O_EXCL, O_NOFOLLOW, fchmod whatever the umask; its directory 0700 when missing), read with
  the settings. A file not regular, another user's, wider than 0600, or holding anything but
  one token stops the start; no message holds the token. `server/local_token.h` (the
  TokenFile port, `local_token()`, `is_loopback()`), the adapter `server/posix_token_file.*`
  (IoC check). `HttpApiOptions::local_token`: a Bearer equal to it in constant time
  (`dannan::identity::constant_time_equal`) is `local` with everything from a loopback peer
  (127/8, ::1, mapped 127/8), refused 401 from any other before the body and never handed to
  the plugin; other credentials go to the plugin, 401 without one.
- Tests: `LocalToken.*` (5), `PosixTokenFileTest.*` (3), `ServerHttpApi.ALocalToken*` (2),
  `ServerSettings.ALocalNodesTokenIsAskedForByAuthLocalToken`. Reds first: the eight over the
  domain, HTTP and settings failed on stubs; each adapter test had one break, run once alone
  and restored (mode 0644 without fchmod; no 0700 on the directory; stat for lstat). Whole
  suite 492 of 492 (buildd).

## 2026-12-31: health is yellow while fewer members hold data than the copies kept

- `ApiOptions::copies` (R, storage.copies); `ClusterNode::hosts` from Dagda's `dagda/extents`
  advert. `_cluster/health`, `_cat/health` and `_cat/indices`: each shard a primary and R-1
  replicas over the hosting members, the rest unassigned, yellow; `wait_for_status` tells
  yellow from green; an index's `number_of_replicas` is R-1. Test
  `Copies.IsYellowWhileFewerMembersHostDataThanTheCopiesKept` (three nodes, one and two
  gone, a wait for green met when a member returns); `ServerNodeOwnersDagda` checks real
  members carry the advert. write_copies's comment says it is a retention target (LDC
  accepted). Break, run once and restored: every copy counted as placed, failed the new test
  (lines 185 to 196). Whole suite 481 of 481 (buildd).

## 2026-12-31: a three-node cluster founds, writes, stops and opens again with its data

- `storage.copies` (1 to 16, default 3) to Dagda's ruling: replication R, write_copies and
  metadata and exchange write copies a majority, floor(R/2)+1. Test
  `ServerSettings.ThreeCopiesAreKeptOrAsManyAsGivenAndAMajorityIsSought`.
- `Nodes/ServerClusterRestart.FoundsWritesStopsAndOpensAgainWithItsData/{3Nodes,1Nodes}`
  (replacing the one-node test, per Tom's cluster-first ruling): wired as `tools/fintand.cpp`
  wires a node; found, write, delete and write through a node that is not the owner, search
  from each node, stop all, reopen all, check the UUID, mappings, documents and searches from
  each, write on.
- A FAULT it found and its fix: a write reaching a node whose view of the owners' leases lagged
  answered 503 though the owner was alive. `store::Leases::acquire` now returns
  `store::Acquired{mine, other}` (Dagda's held_elsewhere, or lost with a record, name the
  holder); `NotOwner` carries it; `Api::writer_of` takes the index when the view names no
  owner and forwards once to the named holder (`Owners::node_of`); bulk's split does the
  same; `_refresh` reads the view only. Test
  `ServerForwarding.AWriteGoesToAnOwnerTheNodesViewDoesNotYetHold` (fake fault `unseen`).
- `OldWriter.ItsSegmentsAnswerAsTheSameDocumentsWrittenToday` also checks the old segments'
  stored values against the documents given.
- Single breaks, one per new test, each run once alone and restored: A, fold_keyword not
  decoded, failed `ItsSchemasAreReadAsTheyWere`; B, replication fixed at 3, failed the
  settings test; C, a stored number read +1, did not fail `ItsSegments...` (shared reader),
  so the stored-values check was added, no second break; D, write_copies fixed at 2, did not
  fail the one-node test (write_copies never gates a write: Dagda); E, the named holder
  ignored, failed the forwarding test (lines 179 to 199); F, the stored cluster UUID ignored,
  failed both restart cases (lines 298, 312). Whole suite 480 of 480 (buildd).

## 2026-12-31: old data is read as it was

- Schemas and segments written by efde4e2's writer (before the wildcard field) are kept as
  `fintan/test/data/old_writer_efde4e2.h`, generated once on buildd by
  `fintan/test/data/make_old_writer_data.cpp` built against that commit's library, never
  hand-forged: two schemas (the second evolved, with every field type of that time), a
  segment, and a merged segment with a deletion. `OldWriter.ItsSchemasAreReadAsTheyWere` and
  `OldWriter.ItsSegmentsAnswerAsTheSameDocumentsWrittenToday`: ids, versions and stored values
  match, and 32 requests (a query of each kind, with sorts and every aggregation) answer to
  the last bit as the same documents written today. Whole suite 476 of 476 (buildd).

## 2026-12-31: the wildcard field, step (d), the server

- `{"type": "wildcard"}` in mappings (ignore_above taken, always stored, no term bound);
  case_insensitive on term, prefix, wildcard and regexp; match and query_string on a wildcard
  field as its whole value; range refused; shard codec version 2. Tests:
  `ServerSearch.ReadsAWildcardFieldAndCaseInsensitiveQueries`,
  `ServerApi.AWildcardFieldMatchesItsWholeValues`, the codec round trip. Whole suite 474 of
    474 (buildd). The segment and schema fuzzers then gained a wildcard field and
    case_insensitive queries; whole suite again 474 of 474 (buildd).

## 2026-12-25: law 2's defects (a) and (b) fixed

- (a) a merge no longer waits on a due flush, only on its budget (`ShardWriter::merge_due`), and
  the tick flushes then merges. (b) a merge reads, merges and writes on the background port
  `index::Background` (server adapter `NodeBackground` over Dannan 0.14.2's WorkerPool,
  "fintan/merge"), and commits on the worker at a later call. Red first: four ShardMerge cases,
  IndexesStatus.SaysWhenAMergeIsOwed, four ServerNodeBackground cases. Whole suite 417 of 417
  (buildb, Release). Sent to LDC for review; committed on Tom's word.

## 2026-12-25: Valgrind clean, law 2's text, build-ahead

- Valgrind once on develop 2632e22 (buildb, clang 19 RelWithDebInfo, Lugh OFF): 410 of 410
  passed, but it found leaks: 1,800 bytes definitely lost, 18,807 indirectly. The cause was in
  the tests: `call`/`call_as` (server_api_test.cpp) and `Fixture::call`
  (server_several_indexes_test.cpp) captured a local by reference, and a refresh=wait_for
  answer given at a later tick was moved into the ended frame. The slot is now shared and held
  by the callback. Rerun: 410 of 410, 0 errors, nothing lost. 1d99307, Tom's word.
- Law 2's new text (Dagda eed9af232), in Fintan's nouns, with its review gate. d3ea15c,
  Tom's word. The shares it owes are in hand (ACTIVE).
- Build-ahead on Dannan 0.16.0 and Dagda c32134309: 156811c on
  feature/build-ahead-dannan-0160, 413 of 413 on builda, not merged until the tags.

## 2026-12-24: took and cluster_uuid (interop d)

- `took` is measured: Api takes the steady TimeSource (the root's `steady_time`), and a
  search, an _msearch (each response and the whole) and a _bulk answer the whole milliseconds,
  rounded down, from their start to their answer (`ReplyOptions::took`).
- `cluster_uuid` (Tom, "Register made once"; Decisions): `server/cluster_uuid.h`, the register
  `/cluster` in the index space, made once under the owners' lease `_cluster` (read, acquire,
  read again, commit, release; none while another node holds it) with a UUID made as
  Elasticsearch makes one (16 CSPRNG bytes, version 4 and variant bits, base64url unpadded, 22
  characters). The root asks before making the Api, every 100 ms for at most 30 s. The lease is
  not `fintan/cluster`: through OwnerLeases that is the owner lease of an index named
  "cluster". Listed in docs/formats.md.
- Gate: 410 of 410 on buildc (2 disabled), 6 new; that tree builds without the Lugh
  plugin, whose tests are the 35 it lacks against buildd's 439 (`fintand` built there). Red first:
  five failed against the old code or a stub (took 0; no register; empty uuid);
  ServerClusterUuid.NoneWhileAnotherNodeMakesIt passed against the stub and was seen red by
  breaking the green code's lease check.
- Not run: the interop gate, TSan, Valgrind; the suite with the Lugh plugin.

## 2026-12-24: the keyword bound

- LDC's ruling by Tom's capability-parity rule (Decisions). One term bound for keyword and
  text, `analysis::kMaxTermBytes` = 32,766 folded bytes (Elasticsearch's); past it the
  library refuses the document with `analysis::ImmenseTerm` and fintand answers 400
  `document_parsing_exception` with Elasticsearch's "immense term" reason, where it used to
  drop the term silently (`server/mapping.cpp`). `ignore_above` still applies first.
- A text word past the analyser's `max_token_length` (UTF-16 units, default 255, 1 to
  1,048,576) is cut between code points into pieces, each at its own position, as Lucene's
  standard tokenizer does. `kMaxBytesPerUnit` (33, U+FDFA) is pinned over every code point;
  validate analyses text only when a token length could pass the term bound.
- Schema codec flag 16 carries a token length other than 255. Segment format 2 is written only
  for a term past 255 bytes or a non-default token length; format 1 stays byte-identical
  (pinned by a test on 8081a45's bytes). The reader names the bound it refuses by; a search
  needing a segment the node cannot open fails whole (whole-index and gather paths).
- Gate: 439 of 439 on buildd (2 disabled), 13 new and one replaced; red first: every new
  test failed for its own reason (pieces not cut, no ImmenseTerm, format 1 always, the term
  dropped with 200), except two whose behaviour already held: the codec's refusals (flag 16
  was unknown; seen red by removing the decoder's checks, the 255 case failing) and
  Indexes.ASegmentItCannotOpenFailsTheSearchWhole, which pins that a search lets an
  unopenable segment's error through (no code was written for it).
- Not run: the interop gate, TSan, Valgrind. Not yet exposed: `max_token_length` in fintand's
  mapping (its own item).

## 2026-12-24: a search's answer bounded in bytes

- A search's page, and every page of an `_msearch`, is held as it is built, per caller, per
  index and over the node, on a budget of its own (Tom: "Separate search bounds"): ApiOptions
  `search_answer_bytes_caller`, `_index`, `_node` (128, 256, 512 MiB), settings
  `search.answer_bytes.*`. A hit costs `kAnswerFrame` plus its stored source when the source is
  asked, plus its highlight as serialised. Past a bound the search is 429
  `circuit_breaking_exception` and its bytes let go; an `_msearch` holds its pages until it is
  answered and is refused whole (Tom: "Refuse the whole _msearch"). The Api and the settings
  refuse a search bound below one answer of a source of document_bytes.
- Gate: 427 of 427 on buildd (2 disabled; cold build, FINTAN_BUILD_AUTH_LUGH=ON), 4 new
  and one extended; red first: 4 of 37 named tests failed (pages answered 200, the settings
  flag unknown). The first green runs found two compile errors (Msearch defined after its use;
  `json::serialize` for `json::to_bytes`) and a mixed build from restored mtimes.
- Not run: the interop gate, TSan, Valgrind.

## 2026-12-24: the answer bounds and the body limit are settings

- `http.body_limit` (1024 to 2147483647, default 100 MiB) sets ApiOptions::document_bytes and,
  through the root, the HTTP body limit; `mget.answer_bytes.caller`, `.index` and `.node` set
  the three bounds. A bound below one answer of a source of http.body_limit is a ConfigError
  naming its key, so the node does not start (exit 2). ServerSettings carries `api`.
- Gate: 423 of 423 on builda (2 disabled), 1 new; red first on the unknown flag.

## 2026-12-24: an `_mget`'s answer bounded in bytes

- The bytes of `_mget` answers being built are held per caller (access subject), per index and
  over the node: ApiOptions `answer_bytes_caller` 128 MiB, `answer_bytes_index` 256 MiB,
  `answer_bytes_node` 512 MiB (chosen from the body bound, not measured). A document costs
  `kAnswerFrame` (767 bytes: its fields, the longest index name and id) plus its stored source
  when the source is asked. Past a bound the whole `_mget` is 429 `circuit_breaking_exception`
  and its bytes let go (law 2; never half-answered). `document_bytes`, 100 MiB, is the largest
  source; the Api refuses to be made with a bound below one answer of it (discipline 5), and the
  root sets HttpApiOptions::body_limit from it.
- Dagda pin moved 0.8.5 to 0.8.6 (CMakeLists and tools/ci.sh): all four Pis carry 0.8.6 and
  Dagda's package takes its exact version only; the pin comment's "at least" was wrong for Dagda.
  The builda tree's objects, built for 0.8.5, segfaulted in unrelated tests until cleaned.
- Gate: 422 of 422 on builda (2 disabled; clean build, FINTAN_BUILD_AUTH_LUGH=ON),
  3 new. Without the bound and the check, those 3 failed.
- Not run: the interop gate, TSan, Valgrind, a real 100 MiB document.

## 2026-12-16: `_mget`, and a get's source fields

- `_mget` and `/{index}/_mget` take `docs` or `ids`, at most `bulk_items`, read in turns of
  `bulk_turn`. Each document is checked against the caller's access and answered by itself.
  A get, and each `_mget` document, takes `_source` as a search does: fields, includes, excludes.
- Not taken, and refused: `routing`, `stored_fields`, `version`.
- Gate: 419 of 419 on builda (2 disabled), 3 new and one extended. With no access
  check, no turns and no filtering, those 4 failed.
- The interop gate passed 34 of 37, `mget` the new one.
- Not run: TSan; Valgrind; a large `_mget`, whose whole answer is held in memory at once.

## 2026-12-16: a bulk lets other requests in between its turns

- `Api` takes a `Later` (the root's `worker.post`). `Api::bulk` keeps a `Bulk` with its own copy
  of the body, and does `ApiOptions::bulk_turn` actions, 100, before it leaves the rest for later.
- Gate: 416 of 416 on builda (2 disabled), 1 new. With a bulk done whole, the new test
  and the one that counts a bulk's commits failed.
- Three real `fintand` on one machine, a search sent again and again during a bulk of 1,500:
  median 0.34 s and longest 0.56 s, where one search waited 10.7 s before. Turns of 100, 250 and
  500 were timed twice each on fresh nodes, the machine otherwise idle (ACTIVE, Decisions).
- The interop gate passed 33 of 37, as before; its 3,000-document bulk took 19.0 s.
- Not run: TSan; Valgrind; a bulk stopped between turns by the node's stop; several long bulks
  at once; the wait on the owner when another node forwards the bulk, measured by itself.

## 2026-12-16: a bulk's sources are put side by side

- `store::Objects::put_many`, one after another by default; `DagdaObjects` has up to 32 writes
  under way, completing on an executor it now takes. `DocumentStore::write` puts a batch's
  sources with it.
- Gate: 415 of 415 on builda (2 disabled), 1 new, and the ports' contract extended. With
  the sources put one by one, the new test failed; the contract holds either way.
- Three real `fintand` on one machine, fresh for each run, others' jobs running beside (load 5
  to 8): 3,000 documents in bulks of 500 to six shards. With no refresh: 23.5, 23.5 and 24.4 s,
  against 32.4, 33.4, 39.8 and 54.0 s one by one. Waiting for a refresh: 31.6, 34.4 and 46.4 s,
  against 38.7, 40.0, 40.0 and 51.6 s.
- The interop gate passed 33 of 37, as before. Its own bulk took 45.6 s, against 24.4 s the run
  before; the comparison above did not repeat that, and its cause was not found.
- Not run: TSan; Valgrind; a put that Dagda never answers.

## 2026-12-16: a bulk writes many documents to a commit

- `DocumentStore::write` takes up to 500 edits, reads the terms once and commits once;
  `put` and `remove` are batches of one. `Api::bulk` gathers its writes by index, reads a
  mapping once a batch, and writes the batch first when an update needs a document in it.
- Why: of 30 stack samples of the worker during a bulk, 18 waited on the register commit, 7 on
  an object put and 5 on register reads.
- Gate: 414 of 414 on builda (2 disabled), 3 new. With a commit for each document, no
  edit seeing those before it, and a failed commit not reported, all 3 failed.
- On three real `fintand` with the official Python client: a bulk of 1,500 to one shard took
  14.6 s (125.5 s before, `strace` slowing 10 s of that). The interop gate passed 33 of 37,
  its 3,000-document bulk in 24.4 s; the four that failed are endpoints not served.
- Not run: TSan; Valgrind; a bulk of many updates; searches while a bulk runs.

## 2026-12-16: a long request keeps its connection

- `HttpApiOptions::idle` is 5 minutes, not 30 s: Dannan's idle bound runs while the API is at
  work, so a bulk of 1,000 lost its connection at 30.0 s (ACTIVE, Decisions, has the cost).
- Gate: 411 of 411 on builda (2 disabled), none new: no unit test covers the bound.
  Shown on three real `fintand` instead, with the official Python client: a bulk of 1,500 with
  `refresh=wait_for` was answered whole after 125.5 s, and all 1,500 were counted.
- The three nodes, with no work left, stopped within 2 s.
- Not run: a client that stalls halfway through a body for the 5 minutes.

## 2026-12-15: step 11d, part 2d, the API searches a large index over the nodes

- `_search`, `_count` and `_msearch` go through `server/scatter`, and are answered when the
  nodes have: a request's indexes asked at once, an `_msearch`'s searches in turn. Shards that
  did not answer are in `_shards.failures`, or a 503 with `allow_partial_search_results=false`.
  The setting `search.scatter_documents`; the root makes both sides of the messages.
- The rounds' deadline went from 30 s to 20 s (ACTIVE, Decisions).
- Gate: 411 of 411 on builda (2 disabled), 7 of them new. With every index searched
  here, failures never reported and the setting ignored, 6 of the 7 failed; the seventh,
  `AnswersAVeryLongMsearch` (20,000 searches, for the stack's depth), passes either way and was
  not shown red.
- Valgrind over the 6 API tests: no error and no leak. They passed 20 times running.
- Not run: TSan; two `fintand` processes; the root's new wiring beyond its build.

## 2026-12-15: step 11d, part 2c, the scattered search's messages

- `server/node_shards`: the port over Dannan's messages, one type for each round, data frames
  on the data lane, each call bounded by its deadline alone; the answering side runs each
  question on the worker and refuses one the worker lets go of. The root registers the types
  before the node starts; nothing in `fintand` asks or answers yet.
- Gate: 404 of 404 on builda (2 disabled), 3 of them new, between three in-process
  Dannan nodes: both rounds, the failures, and a whole scattered search. All 3 were red
  against an adapter that asks nobody. The 3 passed 20 times running.
- Valgrind over the 3: no error, nothing lost; 216 bytes in 4 blocks still reachable at exit,
  whose owner was not looked for.
- Not run: TSan; two `fintand` processes.

## 2026-12-15: step 11d, part 2b, the scattered search's rounds

- `server/scatter`: which index is scattered, each shard's node by rendezvous hashing, the two
  rounds under one deadline, beginning again round a node that failed or a shard written
  between the rounds, the shards that failed at the last named, and an index whose share is
  too large to send searched here. Nothing in the API calls it yet.
- Gate: 401 of 401 on builda (2 disabled), 10 of them new, one of them 240 generated
  requests and their next pages over three nodes against the reference index.
- Valgrind over the 10: no error and no leak.
- The red run (every index searched here, the first node always chosen, no share too large)
  failed all 10, but the stub also fails the fixture's check that every node holds a shard, so
  for most it shows no more than that. The run before that check was added failed 7, one of
  them (`NamesTheShardsThatFailedAtTheLast`) on the nodes' spread too. Not shown red by
  themselves: that one, `GoesRoundANodeThatFails`, `RefusesWhatOneNodesSearchRefuses` and
  `SearchesHereWhatIsNotLargeOrHasNoOtherNode`.
- Not run: TSan; real messages between nodes, which come with the adapter.

## 2026-12-15: step 11d, part 2a, the scattered search's messages

- The port to other nodes as searchers of shards (`server/shard_nodes.h`) and its codec
  (`server/shard_codec`): the parsed request, the statistics and the shares as versioned
  bytes, numbers to the bit. Nothing calls them yet.
- Gate: 391 of 391 on builda (2 disabled), 3 of them new. The red run, with the
  codec's refusals taken out, failed all 3. Each message is also cut at every length and
  changed at every byte.
- Valgrind over the 3: no error and no leak.
- Not run: TSan, or a fuzz target for the codec, which there is none of yet.

## 2026-12-15: step 11d, part 1, scattering in the library

- Some shards' statistics for a query as a value, their sum, a share of the answer by given
  sums, and the merge (`fintan/segment/searcher.h`); the same over named shards at the
  manifests they were gathered from (`Indexes::gather`, `Indexes::share`). `segment::search`
  is now these steps over one group, so there is one scorer.
- Gate: 388 of 388 on builda (2 disabled), 5 of them new. The red run, with the sum,
  the merge, the refusals and the shards stubbed, failed all 5. One compares 1,920 generated
  requests, and each one's next page, over 1 to 4 groups, half with deletes, with one search:
  scores and sort values to the bit.
- Valgrind over the 11 tests of the two suites: no error and no leak.
- Not run: TSan, the fuzz targets, the install and package test, or the search measurements.

## 2026-12-15: step 11c, cluster health and `_cat`

- `_cluster/health`, with its waits answered from the API's tick, and `_cat/aliases` (always
  empty), `count`, `health`, `indices`, `nodes` and `shards`, as text or JSON (design 9.4).
  New: `server/cat`, the pure rendering of a table; `nodes()` on the owners port; a text body
  in `ApiReply`; a wall clock handed to the API by the root.
- Gate: 383 of 383 on builda (2 disabled), 18 of them new, and `nodes()` added to a
  test that stood. The red run, with stubs, failed all 19.
- Valgrind over the 19: no error, nothing definitely lost.
- Not run: TSan, the install and package test, or the official clients.

## 2026-12-15: step 11b, searches over several indexes

- `_search`, `_count` and `_msearch` take a list, patterns, `-name` after a pattern, `_all` or
  no index, with `ignore_unavailable`, `allow_no_indices` and `expand_wildcards` (design 9.4).
  New: `server/merge`, the pure merge of each index's results; `parse_search` turns a cursor
  across indexes into each index's own.
- Gate: 365 of 365 on builda (2 disabled), 17 of them new. The red run, with the merge,
  the cursor and the resolving stubbed, failed all 17. Aggregations over three indexes and an
  empty one are compared with one index that holds every document.
- Valgrind over the 17: no error and no leak.
- The first green run failed 2 of the 17 on the tests' own expectations: an id's limit is 256
  bytes, and `-log-a` is no index's name. The second now answers `invalid_index_name_exception`.
- Not run: TSan, the install and package test, or the official clients.

## 2026-12-15: step 11a, forwarding writes to the owner

- A write arriving at a node that does not own its index is answered by the owner (design 9.4):
  document writes, updates and deletes, mappings, an index's creation and drop, `_refresh` and
  `_bulk`, which is split by owner. New in `server/`: `api_request.h`, `owners.h` (the port),
  `api_codec`, and `node_owners`, the adapter over Dannan's messages and Dagda's lease read,
  listed in the IoC check and wired in `tools/fintand.cpp`.
- Gate: 348 of 348 on builda (2 disabled), 13 of them new; the new ones also 30 times
  over. The red run, with stubs, failed 11 of the 13. The other two passed under the stubs and
  so were not seen to fail: `ARequestIsForwardedOnce` and `AnOwnerThatHoldsItsAnswerIsGivenUpOn`.
- Valgrind over the 13: no error and no leak.
- Not run: TSan, or two real `fintand` processes forwarding to each other. The message was
  tried between in-process nodes, with a 3 MiB body.

## 2026-12-15: authentication, part 7, a token's groups in the Lugh plugin

- `plugins/auth_lugh/` (design 9.3): `token_groups`, the call to Lugh's API, the cache and the
  shared calls; `key_file`, the plugin's own key from a PEM file, an adapter in the IoC check;
  `client` in the settings. `check_token` says whether the subject is a person. The keys and
  the groups share one `HttpsClient`.
- The built library now fetches keys, its own token and groups from an HTTPS server on
  loopback in a test: the gap part 6 left.
- Gate: 335 of 335 on builda (2 disabled), the plugin's and the groups' tests also 30
  times over. The red run, with stubs, failed all 11 new tests and the start-up test that was
  extended. The library exports its entry and Asio's symbols only.
- Valgrind over the 35 tests: no memory error; the same 8 bytes a load as in part 5.
- Not run: TSan, a real Lugh, or the real `fintand` with this plugin.

## 2026-12-15: authentication, part 6, HTTP basic in the Lugh plugin

- `plugins/auth_lugh/` (design 9.3): `ldap`, the codec; `directory.h`, the port, and
  `ldaps_directory`, its adapter; `basic_check`, names, the cache and shared sign-ins; `ldap`
  in the settings. The test certificate maker is now `fintan/test/certificate.h`.
- A fault of part 5 found and fixed: with Asio's symbols hidden in the plugin, its first open
  connection crashed the process (ACTIVE, Decisions). Part 5's tests never connected.
- Gate: 324 of 324 on builda (2 disabled), the plugin's tests also 30 times over. The
  red run, with stubs, failed 13 of the 16 new tests; the other 3 expect a refusal, a failure
  or nothing kept, which the stubs gave too. Green first failed on two codec tests, one a wrong
  length in the test, one junk that was waited on until the deadline, now invalid at once.
- Valgrind over the plugin's tests: no memory error; the same 8 bytes a load as in part 5.
- Not run: TSan, a real Lugh, the real `fintand` with this plugin, or the built library
  fetching keys from a server that answers.

## 2026-12-15: authentication, part 5, the Lugh plugin's bearer tokens

- `plugins/auth_lugh/` (design 9.3): `settings`, `token_check` and `plugin.cpp`, its root,
  with one thread for fetching keys. `FINTAN_BUILD_AUTH_LUGH`, off by default, builds it as
  `fintand_auth_lugh.so`, installed in `lib/fintand/`. HTTP basic is refused; no groups yet.
- The IoC check now covers `plugins/` and lists the plugin's root.
- Gate: 308 of 308 on builda (2 disabled). The red run, the settings and the token
  check stubbed, failed all 8 new tests. The library exports its entry alone, and `fintand`
  does not need Lugh: with the option off, and no Lugh in reach, it configures and builds.
- Valgrind over the 8 tests: no memory error; 8 bytes lost per load of the library, a static
  set up once in Lugh's `HttpsClient` constructor or what it inlines. `fintand` loads it once.
- Not run: TSan, a real Lugh, or the real `fintand` with this plugin. A good token is tested
  over a fake HTTPS; through the built library, only refusals and an unreachable issuer.

## 2026-12-15: authentication, part 4, the settings and the root's wiring

- `server/settings.{h,cpp}`: `auth.plugin.path`, `auth.plugin.settings`, `auth.deadline_ms`
  and `auth.administrators.{scopes,groups}`. An address off loopback needs the plugin and TLS.
- `server/worker.{h,cpp}`: the library's one thread, taken out of the root; a stop lets go
  of the jobs still queued. An adapter in the IoC check.
- `tools/fintand.cpp`: the plugin is loaded and started before the store opens, and
  `fintand` does not start without it; callers' access comes from the stored roles and the
  administrators. Two faults at stop are fixed (ACTIVE, Decisions, "At stop"), and a stop
  now drains: no new request is taken and those under way are answered, within node.drain_ms.
- Gate: 300 of 300 on builda (2 disabled). The red run, the settings and the
  worker's letting go stubbed, failed 7 of the 8 new tests (running in order was not stubbed).
- The real `fintand` with the test plugin, over TLS on 0.0.0.0, by hand with curl: 401, 200,
  403 and 503 where each belongs; no start off loopback without the plugin or TLS, nor with a
  plugin that is missing or not one. Stopped with requests in flight, exit 0: all answered
  within the drain; with a 100 ms drain their connections close. Valgrind found no error in
  either. The two faults were found by reading and never reproduced. Not run under TSan.

## 2026-12-15: authentication, part 3, the authenticator plugin's boundary

- `server/include/fintand/plugin/authenticator.h`: the C ABI (design 9.2), installed with the
  server for plugins to be built against.
- `server/plugin_authenticator.{h,cpp}`: the authenticator port over a plugin's table. Each
  request is answered once, within its deadline, whatever the plugin does; a table that
  cannot be used is refused at start.
- `server/plugin_library.{h,cpp}`: the loader, the one caller of `dlopen`; the IoC check has
  a pattern for it and lists the adapter.
- `fintan/test/plugin/`: a plugin in C99 that misbehaves when asked, and a library that is
  not a plugin. `-Wthread-safety` is now given to C++ only, as gcc compiles the C.
- Not wired in `tools/fintand.cpp` yet: there are no settings to name a plugin.
- Gate: 292 of 292 on builda (2 disabled), the 13 new tests also 200 times over; not
  run under TSan. The red run, the authenticator and loader stubbed, failed 11 of the 13: a
  stub that always answers unavailable, once, passes the late-answer and many-threads tests.

## 2026-12-15: authentication, part 2, the stored roles

- `server/roles.{h,cpp}`: Elasticsearch's role bodies checked and kept in
  `fintand.documents` under `_security/role/{name}`; `granted()` gives `access_of` every
  role, read again only when one changed.
- `server/api.cpp`: GET, PUT, POST and DELETE on `_security/role/{name}`, and GET on
  `_security/role`, an administrator's alone.
- `tools/fintand.cpp` makes the roles and gives them to the API; nothing uses their grants
  until an authenticator is loaded, so every caller is still an administrator, on loopback.
- Gate: 279 of 279 on builda (2 disabled); the red run failed all 5 new tests.

## 2026-12-15: authentication, part 1, callers and what they may do

- `server/access.{h,cpp}`: `Principal`, `Role` (its holders' scopes and groups, its grants of
  read, write and manage on index patterns) and `Access`, what one caller may do, worked out
  by `access_of`. One made with nothing said grants nothing.
- `server/authenticator.{h,cpp}`: the authenticator port, and an Authorization field read as
  Basic or Bearer; an empty user name or password is refused.
- `server/http_api.cpp`: with an authenticator, credentials are checked before the body is
  read: 401 with both challenges, 503 when the authenticator or the roles do not answer.
- `server/api.cpp`: every index a request names is checked, in its path and in `_bulk` and
  `_msearch` bodies, before anything is said of it; lists hold what the caller may see.
- Not wired in `tools/fintand.cpp` yet: no plugin loader and no stored roles.
- Gate: 274 of 274 on builda (2 disabled); the red run, the access and credential
  functions stubbed, failed 7 of the 9 new tests (the pattern matcher was not stubbed, and
  refusing malformed credentials passes against a stub that refuses everything).

## 2026-12-15: step 10, part 10c (iii), highlighting

- `server/highlight.{h,cpp}`: the `Highlighter` interface, the engines by name with a
  default (`Highlighters`, built in `tools/fintand.cpp`), and what a query marks in a field
  (`highlight_marks`: every clause but must_not, phrases only where they stand together,
  any field's terms when require_field_match is false).
- `server/plain_highlighter.{h,cpp}`: the one engine, after Lucene's Highlighter: the stored
  value analysed again, the span and simple fragmenters, sizes in UTF-16 units, a fragment
  scored by its different marked terms, no_match_size. It never cuts inside a phrase.
- `server/search.cpp`: "highlight" read with its options, body and field, `*` in field names,
  the html encoder; each hit's "highlight" in the answer. A type not built, and the options
  `server/search.h` lists, are refused; so is a value past 1,000,000 UTF-16 units.
- Gate: 265 of 265 on buildc (2 disabled); the red run, the engine stubbed to find
  nothing, failed the 4 tests that need its fragments.

## 2026-12-15: step 10, part 10c, date round-up

- `parse_date(text, round_up)`: rounded up, a missing month or day is 1 and a missing hour,
  minute, second or fraction is 23, 59, 59 or 999, Elasticsearch's missing date components.
- `server/search.cpp`: a date bound rounds up where it is an inclusive upper bound or an
  exclusive lower one, in the DSL range and the query strings; a date's equality (term,
  match, a query string's bare value) runs from the value rounded down to it rounded up,
  so `2024-01-01` matches the whole day. A string is read as strict_date_optional_time
  before epoch_millis, as Elasticsearch's default format is, so `"2024"` is a year.
- Gate: 261 of 261 on buildc (2 disabled); the red run, rounding stubbed, failed
  the 3 tests that name it.

## 2026-12-15: step 10, part 10c (ii), query_string, simple_query_string and q

- `server/search.cpp`: query_string read as Lucene's classic parser (QueryParser.jj): a lexer
  with its token kinds and states (longest match, ties by declaration order), then its
  grammar and addClause, MultiTerm joining plain words, `field:`, `(...)`, `+ - NOT AND OR
  && ||`, phrases, prefix, wildcard, regexp, `~` fuzzy (bare `~` takes `fuzziness`),
  `[a TO b}` ranges and `>=x`, `_exists_:f`, `f:*`, `*` and `*:*` as match_all, escapes
  and `\uXXXX`, `escape`, `allow_leading_wildcard`. simple_query_string read as Lucene's
  SimpleQueryParser (never a syntax error; a change of operator wraps the tree). Both: no
  field named means every mapped field, leniently; several fields are should msm=1; a text
  field's words split by its analyser are asked for one by one (must under AND);
  prefix, wildcard and fuzzy fold on a folding text field. Syntax errors are
  query_shard_exception.
- `server/api.cpp`: the URL's `q` (with `df`, `default_operator`, `lenient`,
  `analyze_wildcard`) is a query_string query replacing the body's, in _search and _count.
- Gate: 261 of 261 on builda (2 disabled); the red run, the parsers and q stubbed,
  failed the 3 tests that name them.

## 2026-12-15: step 10, part 10c, match_all scores 1

- Library: `query::MatchAll{}`, every live document scoring 1, as Lucene's MatchAllDocsQuery;
  a `Bool` requiring nothing still matches everything scoring 0 (Elasticsearch's filter
  context). The reference index, the segment searcher, the generator (an empty ids draw
  stands for it, so the random stream is unchanged) and the segment fuzzer take it.
- fintand: match_all, and a _search or _count body with no query, answer it, so `_score` is
  1.0 as Elasticsearch's.
- Gate: 259 of 259 on builde (2 disabled); the red run, with the evaluators stubbed,
  failed the 4 tests that name it.

## 2026-12-15: step 10, part 10c (i), match_phrase_prefix

- Library: `query::PhrasePrefix{field, text, max_expansions = 50}`, bounded by
  `query::kMaxExpansions` (1024). The words before the last stand as a phrase's do; the last
  stands for the first max_expansions terms of the field in byte order that begin with it,
  across every segment searched and held by a live document, so a deleted document's terms
  crowd out none. On a keyword field the folded whole value is the one word. Scored as a
  phrase, idf summed over the earlier words and every expansion. The reference index and
  the searcher share one generalised phrase (each word a set of terms); the generator and
  the segment fuzzer produce the node.
- Server: `match_phrase_prefix` with `max_expansions` and slop 0; on a number, date or
  boolean field it is the value's equality, as match_phrase is.
- Tests: `ReferenceIndex.APhrasePrefixsLastWordStandsForTheTermsItBegins`, the wrong-type
  refusal, `ServerSearch` reading and refusals; the differential tests now draw the node.
  `IndexesSplitting.SplitsAShardPastItsBound` runs 6 seeds (was 4): the new random stream
  left its evidence floor one short, every answer agreeing. Red against stubs (3 failing),
  then green: 258 of 258 on builde.

## 2026-12-15: the API over TLS 1.3 only

- `server::http_listener` sets Dannan's `tls.minimum` to TLS 1.3, as design 9 asks (Dannan's
  listener defaults to 1.2). Test: `ServerHttpApi.AClientOfferingOnlyTls12IsTurnedAway`,
  seen red against the 1.2 default, then green.

## 2026-12-15: step 10, part 10b, the search answer and its routes

- `server/search.h`: `search_reply`, a search's answer in Elasticsearch's shape (took 0,
  `_shards`, hits.total `{value, relation: eq}` or bare under rest_total_hits_as_int,
  max_score, each hit's `_index`, `_id`, `_score` (null when sorted unless by `_score`),
  `_source` fetched and filtered, `sort` as its values then its id, `_version`, `_seq_no`
  and `_primary_term` when asked; a hit whose document has gone is left out). Aggregations:
  terms cut to the size asked with sum_other_doc_count; a boolean's keys 1 or 0 with
  key_as_string, a date's keys and values with their date; stats and single values null at
  count 0 (a sum 0); typed_keys names (sterms, lterms, dterms, histogram, date_histogram,
  stats, min, max, sum, avg, value_count). `filter_source` (dotted paths, `*` globs; an
  include takes the whole object under it, excludes apply within) and `format_date`.
- `Api`: GET and POST `/{index}/_search`, `/{index}/_count`, `/_msearch` and
  `/{index}/_msearch`. URL `size`, `from`, `sort`, `_source`, `_source_includes`,
  `_source_excludes`, `version`, `seq_no_primary_term`, `typed_keys` and
  `rest_total_hits_as_int` stand for the body's. Refused: `/_search` over every index, a
  list or pattern of indexes (step 11), and `q` (10c). Each _msearch search is answered, or
  its error put in its place with its status.
- Tests: `ServerSearch.AnswersInElasticsearchsShape`, `FiltersTheSourceByDottedPatterns`
  and `ServerApi.SearchesCountsAndMultiSearchesAnIndex`, seen red against stubs, then
  green. Full suite 257 of 257 on builde. Smoke: fintand on builde answered a
  match search with a date_histogram, and _count, over HTTP.

## 2026-12-15: step 10, part 10a, the search body read under the mapping

- `server/search.h`: `parse_query` and `parse_search`, a search body in Elasticsearch's words
  read into the library's `query::Request` under the index's `Mapping`, pure. The Query DSL:
  match_all, match_none, bool, term, terms, match, match_phrase, multi_match (best_fields and
  most_fields as a sum, phrase), prefix, wildcard, regexp, fuzzy (AUTO by code points),
  range, exists, ids, constant_score. On a number or date field term and match are an
  equality range, a date read as strict_date_optional_time or epoch millis; on a boolean
  a term "true" or "false". Sort (fields, `_score`, order, missing first or last), from and
  size within the result window, `search_after` as the hit's sort values then its id,
  `_source` includes and excludes, `version`, `seq_no_primary_term`; the terms, histogram,
  date_histogram (fixed, or calendar up to a day), stats, min, max, sum, avg and
  value_count aggregations, a terms aggregation asking the library for every bucket so its
  answer can give sum_other_doc_count. Bounds: nesting 30, 4096 queries.
- Refused (EsError, never ignored): parsing_exception for malformed bodies and unknown
  queries or keys; illegal_argument_exception for what is not answered exactly yet (boost
  other than 1, operator and, percentages, date math, a range's format or time_zone,
  query_string and the other known queries, highlight and the other body keys, `_doc` sort,
  sub-aggregations, calendar intervals past a day).
- Tests: `ServerSearch.*`, 4, seen red against a stub, then green. Full suite 253 of 253
  on builde.

## 2026-12-15: step 9, part 9d, TLS for the API

- One listener, plain or TLS, its settings Dannan's shared listener settings under "http":
  `http.listen.address` (default 127.0.0.1; any address but loopback refused until an
  authenticator comes), `http.listen.port` (9200), `http.tls.certificate` and
  `http.tls.key` (TLS when both are given; `http.tls.ca` refused, client certificates not
  asked for). They replace 9c's `http.host` and `http.port`.
- `server::http_listener(address, port, certificates)`: the listener's config, ALPN
  http/1.1 over TLS.
- The root reads the certificate with the settings, so one that cannot be served (RSA, a
  key not the leaf's) stops the start with exit 2 before any node is built, and reads it
  again on SIGHUP, keeping the one before when that fails.
- Tests: `ServerHttpApi.ServesOverTlsGivenACertificate` (a P-256 certificate the test makes,
  a Beast TLS stream over a loopback socket, verified), `ServerHttpApi.AnRsaCertificateIsRefused`,
  `ServerSettings.TheApiIsServedOnLoopbackOnly` and `TheApiIsServedOverTlsGivenACertificateAndItsKey`;
  written before the code but first built with it, so not seen red. Full suite 249 of 249
  on builde. Smoke test of `fintand` there: served over HTTPS (curl verifying the
  certificate), plain HTTP refused on that port, SIGHUP reloaded the certificate, a clean
  stop; an RSA certificate exits 2 naming it. The certificate's move into the settings
  step was rebuilt and smoke-tested, the suite not run again (the change is in the root only).

## 2026-12-15: step 9, part 9c(3), the Elasticsearch API over HTTP

- `server/http_api.h`, `HttpApi`: `/` and `/{path...}` for GET, HEAD, PUT, POST and DELETE
  on Dannan's router; the body read whole up to `body_limit` (100 MiB, Elasticsearch's
  `http.max_content_length`; past it the core's 413), then posted to the worker, which
  calls `Api::handle`; the answer goes back through the exchange from the worker.
  `target_segments` splits the raw target, then percent-decodes each segment, so an id with
  `%2F` is one segment. Every answer, the core's own included (`core_error` as
  `ServerOptions::error_body`), carries `X-Elastic-Product: Elasticsearch` and
  Elasticsearch's error shape.
- Settings `http.host` (loopback only: 127.0.0.1, ::1 or localhost; others refused, exit 2)
  and `http.port` (default 9200, 0 for any).
- The root: the listener and the HTTP server on the helper's io context, `Api::tick` after
  the indexes' tick, new ids as 20 base64url characters from 15 CSPRNG bytes (the port is
  `Api::NewId`, a function; the tests' fake counts), stopped in reverse order. The IoC check
  lists the adapter and now catches `random_bytes(` outside the root.
- The API's test node moved to `fintan/test/api_node.h`, shared with the HTTP test.
- Tests: `ServerHttpApi.*` (3, driven by Beast over `StreamListener::inject`) and
  `ServerSettings.HttpIsServedOnLoopbackOnly`, written before the code but first built
  with it, so not seen red; full suite 246 of 246 on builde. Smoke test of the built
  `fintand` on builde (one node, custody by passphrase): root, index create, POST with
  a generated id and `refresh=wait_for`, an ES-shaped 405, and a clean stop.
- `LLMS.yaml`: the Elasticsearch API is `unreleased`, its built part named (loopback HTTP,
  the index and document APIs); search, TLS and authentication planned.

## 2026-12-15: step 9, part 9c(2), the index and document APIs apart from HTTP

- `server/index_mappings.h`, `IndexMappings`: each index's mapping kept in the documents
  space at `{index}/mapping/{20-digit schema version}`, the greatest version's read (a stale
  owner's late put passed over), cached by key and bytes; a put removes earlier versions'.
- `server/api.h`, `Api`: a request as method, decoded segments, query and body, answered
  in Elasticsearch's shapes. `GET`/`HEAD /`; `PUT`/`GET`/`HEAD`/`DELETE /{index}` (settings
  `number_of_shards` 1 to 1024, `number_of_replicas` read and passed, others refused; a
  create claims, clears, creates and keeps the mapping; a drop claims, drops and clears);
  `GET /_mapping`, `GET`/`PUT`/`POST /{index}/_mapping`; `_doc` (PUT, POST with a new id),
  `_create`, `GET`/`HEAD`/`DELETE` a document, `_source`, `_update` (doc merge,
  detect_noop, doc_as_upsert, upsert; no scripts), `_bulk` (per-item errors), `_refresh`.
  A write to a missing index creates it; dynamic mapping grows the mapping and the schema
  first. `refresh=wait_for`/`true` answers at a later `tick` once every shard's committed
  cursor is past the write, or after `refresh_wait_ms`. Errors: EsError 400, conflicts
  409, NotOwner and store unavailable 503, others as Elasticsearch names them; an unknown
  route 400 "no handler found"; unknown query parameters refused.
- The root reads a source under its index's kept mapping (`read_source` over
  `IndexMappings`), so the indexes are written from what the API stores.
- Tests: `ServerIndexMappings.*` (2) and `ServerApi.*` (9), red against stubs on
  builde, then green; full suite 242 of 242 on builde.

## 2026-12-15: a shard commits a cursor moved past other shards' changes

- Found by `ServerApi.ARefreshWaitsForEveryShard`: a shard flushed only with documents
  pending, so one that pulled none of its own kept an old (or empty) cursor and no change
  after it was ever acknowledged by every shard, against the host guide's rule. A writer
  with nothing pending whose cursor stands past its manifest's now commits the cursor
  alone once it has stood for `FlushBounds::age_ms` (`Writing::moved_ms`), and is not let
  go idle before. Host guide, "Acknowledging", says so.
- Test: `IndexesWriting.CommitsACursorPastAnotherShardsChanges`. Full suite 242 of 242 on
  builde (with step 9c(2)); written with the fix, no separate red run.

## 2026-12-15: step 9, part 9c(1), an index's owner claims and clears it

- `DocumentStore::claim(index)` takes the owner's lease as a write would (`NotOwner`
  otherwise); `clear(index)` removes every register under `{index}/` on the owner, in
  commits of `kClearBatch` (1000), and forgets the owned term, so the next write takes the
  lease afresh and the log starts again at 1. A drop and a create clear the index's
  documents (Decisions, "An index's documents go with it").
- Tests: `ServerDocumentStore.AClaimTakesTheIndexAsAWriteWould` and
  `AClearRemovesTheIndexsKeysOnItsOwner` (1200 documents in three commits, a neighbour
  index kept). Written with the implementation, no separate red run; `ServerDocumentStore`
  12 of 12 passed on builde.

## 2026-12-15: step 9, part 9b, mappings in Elasticsearch's words

- `server/mapping.h`: `Mapping` and `MappedField` keep what was put (types, analyzer,
  normalizer, ignore_above, store, multi-fields, dynamic); `fields_of` derives the schema.
  `parse_mapping` refuses with `mapper_parsing_exception` whatever the library cannot keep
  (other types, `index`/`doc_values: false`, analysers other than standard, simple,
  whitespace and english, normalizers other than lowercase, date formats other than the
  default, `runtime`, other root parameters). `to_json` writes it back; `merge` refuses a
  changed field with `illegal_argument_exception`; `encode_mapping`/`decode_mapping` keep it
  in its order.
- `decode_source`, the write path: values read by type (integers truncate, strings coerce,
  booleans and dates as Elasticsearch reads them), keywords past ignore_above or the term
  bound left out, refusals as `document_parsing_exception`, `strict_dynamic_mapping_exception`
  under strict, dynamic mapping's new fields in `added`. `read_source`, the read path, is
  lenient. `parse_date` reads strict_date_optional_time.
- Tests first, red against stubs, then green: nine `ServerMapping` tests. Full suite on
  builde: 228 of 228 passed (2 disabled).

## 2026-12-15: step 9, part 9a, an index's schema grows

- `Indexes::evolve(name, fields)`: the whole field list, as an Elasticsearch mapping update
  gives it, through `Schema::evolve`; the record is committed with the next version under
  the index's lease when a field is new, and no lease is taken when none is.
- `ShardWriter::evolve(later)` takes a later schema while it writes; a writer opens over a
  manifest of an earlier schema version (its segments lack only the new fields) and refuses
  a later one. `Indexes`' writers, and a split's children, take the later schema at their
  next tick instead of letting go.
- Tests first, red against stubs (3 failed), then green: `ShardIndex.TakesALaterSchemaWhileItWrites`,
  `Indexes.EvolvesAnIndexsSchema`, `IndexesWriting.AWriterTakesItsIndexsLaterSchema`.
  Full suite on builde: 219 of 219 passed (2 disabled).
- `docs/host-guide.md` and `LLMS.yaml` say so.

## 2026-12-14: step 8, part 8c, fintand's root

- `tools/fintand.cpp` is the composition root: Dannan's node-program helper, the Dagda node
  prepared before the Dannan node starts and opened after it, the spaces `fintand.indexes`
  and `fintand.documents`, the owners' leases in the scope `fintand`, `OwnerLeases`,
  `DocumentStore` and `Indexes`, all called on one worker thread that ticks every
  `index.tick_ms`, and stopped in reverse. No API yet (step 9); the decoder answers
  `store::Unavailable` until then.
- `server/settings.h`: `storage.data.*`, `index.tick_ms` and `store.deadline_ms`, and the
  store's options. Three tests, seen red against stubs, then green.
- Full suite on builde: 216 of 216 (2 disabled). Smoke run there: one node with
  `--node-seconds 6` opened the store and both spaces, ticked with no error, and stopped,
  exit 0.

## 2026-12-14: step 8, part 8b, the document store and change log

- `server/document_store.h`: `DocumentStore`, fintand's documents and the library's
  `DocumentSource`. The owner of an index, under its lease, orders its writes: `_seq_no`,
  `_primary_term` (the epoch) and `_version`; `if_seq_no` with `if_primary_term`, and
  create, checked on the owner (`VersionConflict`); `NotOwner` elsewhere; any node reads.
- A write only adds keys, each named by the `_seq_no` and epoch that wrote it, judged by
  the term table, so a stale owner's late writes are ignored and destroy nothing (ACTIVE,
  Decisions). The cursor is a `_seq_no`; the empty cursor walks the documents written up
  to the log's top, then tails the log.
- Ten tests, seen red against stubs, then green.
- Full suite on builde: 213 of 213 (2 disabled).

## 2026-12-14: step 8, part 8a, the owner's leases

- `server/`, fintand's own components as the static library `fintan_server`, linked by
  `fintand` and the tests; the IoC and Lugh checks now read `server/` too.
- `server/owner_leases.h`: `OwnerLeases`, the library's `store::Leases` as fintand gives
  them. `fintan/{index}` and `fintan/{index}/{shard}` are both the index owner's lease, so
  the library writes where the index's writes arrive; release lets nothing go; other names
  throw `std::invalid_argument`. Four tests, seen red against a stub, then green.
- Dagda acknowledges a register commit on the committing node alone; Dagda 0.9.0 brings
  `RegisterOptions::majority` (design 9.1, "Acknowledgement").
- Full suite on builde: 203 of 203 (2 disabled).

## 2026-12-14: step 7, part 7c, the documents (step 7 done)

- `docs/host-guide.md`: linking, the ports and their Dagda adapters, a host's own leases,
  the document source and its cursor, schemas, `changed` and `tick`, acknowledging,
  searching, status, errors, and the cost over Dagda. Writing it found that `changed`
  reaches only its own node (ACTIVE, step 8).
- `docs/formats.md`: what Fintan keeps where, and the record, manifest, bitmap, segment and
  schema formats, pointing to the headers that hold each layout.
- Tom chose to defer the Dagda wake cost to the server (ACTIVE, Decisions).
- `LLMS.yaml` and `README.md` name both documents.

## 2026-12-14: step 7, part 7b, over Dagda

- `fintan/test/measure_dagda_test.cpp`: `MeasureDagda.DISABLED_ManySmallIndexes` and
  `DISABLED_OneLargeIndex`, the index service over Dagda's adapter on three in-process
  nodes, written on a and searched on b, each store call timed by a decorator over the
  three ports. Figures in `docs/measurements.md`: 200 small indexes at 135 to 255 changes
  per second, bound by three serial Dagda round trips per woken index; one index of 16,077
  documents in 4 shards at 11,101 per second; b sees every commit within 0.05 s.
- Full suite on builde: 199 of 199 (2 disabled).

## 2026-12-14: step 7, part 7b, the first profile

- The searcher's match sets are vectors in document order, merged linearly, in place of
  `std::map<uint32_t, double>`; only the window asked for is sorted (`partial_sort`, the
  cursor's hits removed first). Large index p50 14.4 ms to 5.8 ms, p99 122 ms to 57 ms.
- The library is built with `-ffp-contract=off`: the first green try failed 3 differential
  gates on cursor pages, as the reference fused `+= idf * saturation` on aarch64 and the
  new sums did not (Decisions).
- Full suite on builde: 198 of 198.

- `Segment::documents(field, term)`: a term's postings without positions or offsets, for
  every query but a phrase, so decoding allocates nothing per document. Large index p50
  5.8 ms to 4.4 ms, p99 57 ms to 39 ms. Red: 17 failed on a stub answering nothing (the
  new `SegmentTerms.DocumentsAreThePostingsWithoutPositions` and every search through it);
  green: 199 of 199. Fuzz, segment: 765,073 runs in 91 s, no finding.

## 2026-12-14: step 7, part 7b, the measurement tool

- `tools/fintan_measure [seed]`, its own root (listed in the IoC check), built with testing
  and the server: the index service over the in-memory store, a mail-shaped shape (1,000
  small indexes) and one large index (4 shards); indexing rate, ticks, segments and bytes,
  and query latency p50, p99 and max. Figures in `docs/measurements.md`.
- The differential gates' schema and `Generator` moved to `fintan/test/generator.h`, which
  needs no GoogleTest; `differential.h` includes it.
- Full suite on builde: 198 of 198. First figures: 40,356 changes per second and
  p50 33 us across 1,000 small indexes; 34,632 per second and p50 14.4 ms in the large one.

## 2026-12-14: step 7, part 7a, status

- `Indexes::status(name)` answers `IndexStatus`: the incarnation, each shard's
  `ShardStatus` (range, cursor, generation, live and deleted documents, segments, bytes,
  merge owed, written here, pending), their sums, and the splits being built.
- Tests: `IndexesStatus.CountsEachShardsDocumentsSegmentsAndBytes`,
  `IndexesStatus.SaysWhenAMergeIsOwed`, and the split test checks the building splits.
- Red: 3 failed on a stub. Green on builde: 198 of 198.

## 2026-12-14: an unreadable record no longer stops a tick

- A record not of its format threw FormatError out of `Indexes::tick` from
  `open_writers`, stopping every other index's work. The tick now reports it in
  `TickReport::unreadable` and goes on; the index is passed until the host says it
  changed again, and a writer whose record turns unreadable is let go.
- Test: `IndexesWriting.ReportsAnIndexWhoseRecordIsNotOfItsFormat`. Red on a stub (1
  failed); green on builde, 196 of 196.

## 2026-12-14: step 6, part 6c, splits; step 6 done

- The record gains building splits (`Split{parent, low, high}`, `split_of`), checked at
  decode: the parent one of the shards, once, in order, the children its halves under
  fresh numbers. Fuzz sample updated.
- `IndexesBounds::split_documents` (1,000,000 live documents; 0 never splits). A writer's
  node splits its shard past it: children's leases, the split recorded under the index's
  lease, children pulled from "" after the parent each tick, and the record switched to
  them, the parent's registers removed, once both are caught up. A lost lease abandons
  it; the parent's next writer removes a stale split and its children's registers.
- Tests: `IndexRecord.SplitsAShardIntoItsHalves`, `IndexRecord.RefusesSplitsNotOfItsShards`,
  `IndexesSplitting.SplitsAShardPastItsBound` (differential, 4 seeds, splits of splits),
  `IndexesSplitting.KeepsAnsweringWhileAShardSplits`,
  `IndexesSplitting.ALostChildLeaseAbandonsTheSplit`.
- Red: the 3 Indexes tests failed on a stub, 192 passed. Green on builde: 195 of
  195. Fuzz `fintan_fuzz_record`: 1,051,535 runs in 91 s, no finding.

## 2026-12-14: step 6, part 6b, a record's changes under the index's lease

The index record gained its incarnation (format 1 in place): a drop leaves the tombstone
`/dropped/{name}` with it, and the next create takes the one after. Create and drop take
the index's lease `fintan/{name}` for the change and let it go after, and throw
store::Unavailable while another node holds it. A writer stays while its record has the
same incarnation and holds its range. This fixed a writer of an index dropped and made
again alike between two ticks, which carried on and committed its old documents into the
new index. Red: three tests on a stub. Green: the full suite 190 of 190 on builde.

## 2026-12-14: step 6, part 6a, many shards

`fintan/index/record.h`: the index record as its own sealed format, "FNTR" format 1 (the
schema's bytes, the next shard number, each shard's number and inclusive hash range,
CRC-32C), refused as a FormatError unless its shards cover every hash once in order;
`make_record` splits evenly (1 to 1024 shards), `id_hash` is FNV-1a 64 then SplitMix64's
finaliser, `shard_holding` finds a hash's shard. Fuzz targets `record` and `record_sealed`
(about a million runs, no finding). `Indexes::create(name, schema, shards)`; a writer per
shard under `fintan/{name}/{shard}`, each keeping its own range's ids from the index's
stream; a shard another node holds is left to it, and a lost lease lets only that shard's
writer go; `committed` answers each shard's cursor; a search is one `segment::search` over
every shard's parts (`ShardReader::parts`), checked against the reference index through
`differ` with 1 to 5 shards. Red: six tests on a stub. Green: the index tests 23 of 23,
the full suite 187 of 187 on builde.

## 2026-12-14: step 5, part 5d, writers on demand; step 5 done

`fintan/index/source.h`, the host's port: `DocumentSource::changes_since(index, cursor,
limit)` answers the changes after a cursor (a put, or a remove when no document) and the
cursor after them. `Indexes` takes the store's leases and the source. The host calls
`changed(name)`; each `tick(now_ms)` opens a writer under the lease `fintan/{name}/0` (left
alone while another node holds it), pulls up to `pulls` batches of `batch` from the
writer's cursor, flushes and merges when due, and lets an idle writer's lease go after
`idle_ms`. Before each tick's work the record is read again, so a dropped or recreated
index's writer stops and commits nothing back. A document the schema refuses is passed and
reported in the `TickReport`; an index the store or source could not answer for is
reported and tried again; a lost lease lets the writer go without releasing.
`committed(name)` is the standing manifest's cursor, the host's acknowledgement. Red: eight
of nine writer tests on a stub. Green: the index tests 15 of 15 three times over, the full
suite 179 of 179 on builde.

## 2026-12-14: step 5, part 5c, the index service

`fintan/index/indexes.h`, `Indexes` over one register space: `create` (the record at
`/index/{name}` with the schema's bytes, and any register left under `{name}/` removed in
the same commit), `drop` (the record and every register under the name, one commit), `list`,
`schema`, and `search` through shard readers held within `IndexesBounds::readers`, the least
recently searched let go first, and a reader let go when its record changes or goes.
`check_index_name` holds Elasticsearch's rules. Red: six tests on a stub. Green: the full
suite 170 of 170 on buildb.

## 2026-12-14: step 5, part 5b, the schema's bytes

`fintan/schema/codec.h`: `encode` and `decode` a schema, magic "FNTS", format 1, its version
and fields (name, type, a flags byte, stemming, edge n-gram bounds), sealed with a CRC-32C.
Decoding refuses, as a FormatError, bytes that are truncated, corrupt or out of bounds, and
fields no Schema can hold. `Schema` gained a public versioned constructor (version 0
refused) and equality. Fuzz targets `schema` and `schema_sealed` are in the smoke test.
Red: the four codec tests on a stub. Green: the full suite 164 of 164 on buildb.

## 2026-12-14: step 5, part 5a, the lease's own absence window

`DagdaLeases` takes an absence window (30 s by default; not positive is refused) and passes
it to Dagda's `acquire` (contract 6), so a lost writer's shard passes on after Dannan's
dead_after and that window rather than the node's ten minutes. Tested on three Dagda nodes:
a's node stops holding the lease, and b takes it and resumes from a's manifest. Red: b
could not take it in 20 s with the window unused. Green: the Dagda suite 4 of 4 three times
over, then the full suite 160 of 160 on buildb.

## 2026-12-14: design step 4 closed, merging (4c, chunked segments)

A segment past the store's object bound goes to the store as chunks of at most the bound,
named in order by `SegmentEntry::objects` (manifest format 1 changed in place), all of them
in the register's refs; the writer and the reader read them back whole, checking the size.
`MergePolicy::max_bytes` now bounds a merge's memory, 256 MiB by default. Step 4 is 4a to
4c. Red: 3 of 3 on stubs. Green: the manifest and shard suites 21 of 21, then the full
suite 159 of 159 on buildb.

## 2026-12-14: step 4, part 4b, the shard's writer merges

`MergePolicy` and the pure `choose_merge` in `fintan/index/shard.h`: segments tiered by live
bytes (floor, then a factor of segments_per_tier a tier), the lowest full tier's smallest that
fit under max_bytes merged, else one segment past its deleted share rewritten alone.
`ShardWriter::merge_due(now)` and `merge(now)`: never while a flush is due nor before the
budget allows (input bytes over bytes_per_second), the lease checked, the merged segment
committed in place of its inputs through the commit flush now shares, changes pending kept.
The manifest records each segment's bytes (format 1 changed in place). Red: 9 of 9 on stubs.
Green: the merge suites 9 of 9 five times over, then the full suite 158 of 158 on
buildb.

## 2026-12-14: step 4, part 4a, merging segments

`segment::merge(schema, sources)` in `fintan/segment/writer.h`: segments and their delete
bitmaps to one segment's bytes, equal byte for byte to the writer's for the live documents
written whole (the writer now gathers its contents, then encodes them, and a merge gathers
the same contents from segments). Segments of older schema versions merge under the newest;
a live id in two sources, a bitmap of another size, a later schema or fields defined
otherwise are refused. `Segment` gained `value_count` and `times` (exact). Red: 6 of 6 on a
stub. Green: the segment and fuzz suites 30 of 30, then the full suite 149 of 149 on
buildb.

## 2026-12-14: design step 3 closed, one shard on Dagda

3a to 3d are below: the manifest and delete bitmap, the store's ports and their fake and
contract, the shard's writer and reader, and Dagda's adapter tested on three nodes. The root
wiring the adapter moved to step 8, where `fintand`'s root is built (Decisions). Gate at the
close: the full suite 143 of 143 on buildb.

## 2026-12-14: one shard over three Dagda nodes (3d, second part)

`fintan/test/index_shard_dagda_test.cpp`, ShardDagda, on Dagda's in-process cluster: a writer
whose lease is taken over between its checks and its commit commits nothing and its successor
resumes from the last cursor; a stale writer's register brought back is ignored by readers
and removed at the successor's next flush; a node stopped while the shard moves on rejoins
and its reader comes to the newest manifest. Each reader is checked against the reference
index. The tests showed that the adapter's register reads saw only the last head decoded on
their node; they now read the converged head first. Red: 3 of 3 at first (take_over before
the taker saw the lease, the stale read path, a test flushing by a corpus count). Green: 12
repeats of `ShardDagda*:StoreDagda*`, 72 of 72, then the full suite 143 of 143 on
buildb. `LLMS.yaml` now says what is built, and `CONTRIBUTING.md` that it moves with
the code.

## 2026-12-14: Dagda's adapter for the store's ports (3d, first part)

`fintan/store/dagda_store.h` and `.cpp`: DagdaObjects, DagdaRegisters (notices posted to an
injected executor, none after unwatch returns) and DagdaLeases (scope `fintan`), and the
lease conversions. Run through the store contract on a three-node in-process Dagda cluster.
The contract now counts its notices atomically. Seen red 3 of 3 on stubs; green 7 of 7 for
`StoreDagda*:StoreFake*`, then the full suite 140 of 140 on buildb.

## 2026-12-14: step 3, part 3c, one shard: its writer and reader

`fintan/index/shard.h`. `ShardWriter` takes the store's ports, a lease already held and
its name, the schema, the shard's name and its flush bounds; it loads the standing manifest
(refusing with `LostLease` when one under a later lease stands, `std::invalid_argument` for
another schema version) and the live ids and versions of its segments. `put` and `remove`
take a version and answer false for a stale one, as the reference index does; removed
versions are kept while the writer runs. `due(now)` checks the bounds in documents, bytes
and age, the time the caller's. `flush(cursor)` writes the new segment and the changed
delete bitmaps, drops segments none of whose documents is live, and commits its manifest at
generation + 1 with its refs, removing every other register of the shard, all only while
its lease stands; it changes nothing of its own until the commit lands, so a fault leaves
it to flush again, and a lost reply is retried as the same manifest. `ShardReader`:
`refresh` loads the standing manifest, keeping segments already open; `search` across them.
Tests first, seen red (6 of 7 on stubs): a differential against the reference index across
flushes (scores included), re-puts, removes and stale versions with the writer restarted
(all but scores), a successor resuming from the cursor while the old writer commits
nothing, a stale writer's late register ignored then removed, refusals and a lost commit
reply losing nothing, the flush bounds, and an empty shard. Green, 137 of 137 on
buildb.

## 2026-12-14: step 3, part 3c, the shard searcher

`segment::search(std::vector<Part>, request)` (`fintan/segment/searcher.h`): a request over
a shard's segments, each a `Part` (the segment and its deleted flags). BM25 takes its
statistics summed over every part, deleted documents included; hits from every part are
merged under one order and window; each aggregation is counted over every part, then
finished (truncated, bucket-checked, averaged), so its errors come in the same order as
the reference index's. The one-segment search is now this over one part. Tests first,
seen red (3 of 6): `AcrossSegmentsAnswersAsTheReferenceIndex` (scores included) and
`AcrossSegmentsLeavesDeletedDocumentsOut`, each 16 seeds over one to four segments, and
`NoSegmentsAnswerNothing`. Green, 130 of 130 on builde.

## 2026-12-14: step 3, part 3b, the store's ports

`fintan/store/store.h`: `Objects` (put by content, get, the object bound), `Registers`
(commit all or none, read, list by prefix in key order, watch) and `Leases` (acquire,
stands, release), synchronous, `store::Unavailable` when the store gives no answer. The fake
(`fintan/test/fake_store.h`): one `FakeCluster` every `FakeNode` sees, refusals, a commit
that lands and then reports no answer, and `take_over` at epoch + 1. The contract
(`fintan/test/store_contract.h`) is run against the fake now and Dagda's adapter in 3d. The
fake is test code, written with its tests rather than seen red first. Green, 127 of 127 on
builde.

## 2026-12-14: step 3, part 3a, the manifest and the delete bitmap

`fintan/index/manifest.h`, pure domain: the writer's lease value (holder, epoch, claim time)
and Dagda's lease order (`stands_over`); the manifest (its lease, the schema version, a
generation, the host's opaque cursor, and per live segment its object id, its delete bitmap
id, document and deleted counts and field statistics) and its sealed codec ("FNTM", format
1, CRC-32C); `refs` for the collector; the register key `{index}/{shard}/{epoch:020}/{holder
hex}`, which lists in epoch order; `standing`, the manifest whose lease stands over every
other's; and the delete bitmap object ("FNTD"). Tests first, red 0 of 10 on stubs, then
green. Fuzz targets in `fintan/fuzz/manifest_fuzz.cpp`: `manifest`, `manifest_sealed` and
`deletes_sealed`, each throwing only `FormatError` and round-tripping what it decodes. Green,
121 of 121 on builde; libFuzzer from the eight seeds, 180 s on two workers, the corpus
grew to 250, no finding.

## 2026-12-14: the design checks before step 3

From Dagda's guide (Leases): epochs never go back, but two nodes can take a free lease at
one epoch before their views fold. The manifest register is now keyed by epoch and holder
and chosen by the lease order; a writer removes every register under its own at every
commit, since a removed one can come back. Design section 4 and ACTIVE's Decisions say so.

## 2026-12-14: step 2, the segment reader's fuzz target; step 2 done

`fintan/fuzz/`, on Dannan's harness (`dannan/fuzz/fuzz.h`, `dannan::testing`), as Dagda's:
two targets in `segment_fuzz.cpp`, `segment` (the bytes as given) and `segment_sealed` (the
bytes with a footer computed for them, so edits reach past the checksum). Each opens the
segment, may throw only `FormatError`, then asks every question of every field and document
and runs every kind of query, sort and aggregation over it, with and without deletes and a
cursor page, refusals (`std::invalid_argument`) allowed. Seeds from the writer: an empty
segment, one document, and every field type. `fuzz_smoke_test.cpp` runs both through the
harness's smoke on every gate; `-DFINTAN_BUILD_FUZZING=ON` builds `fintan_fuzz_segment`, a
libFuzzer binary under clang (ASan and UBSan), otherwise a replay driver. Green, 111 of 111
on builde; libFuzzer from the six seeds for 180 s, 948,520 inputs, no finding.

## 2026-12-14: step 2, part 2c, queries on one segment

`fintan/segment/searcher.{h,cpp}`: a `query::Request` over one segment and a deleted set,
every query, BM25 from the segment's statistics, sort, cursor, window and aggregation. The
norms now give a text field's value count (`Segment::holds`, for `exists`); the result types
moved to `fintan/query/search.h`; the reference index sums stats in ascending value order.
The differential gate: 24 seeded corpora by 60 generated requests and their cursor pages,
the same answer as the reference index, scores included; 16 more with deletes, all but
scores; it fails if fewer than a fifth of the requests give hits or none is refused. Red
on a stub, 0 of 3; green, 110 of 110 on builda.

## 2026-12-14: step 2, part 2b, terms

The segment's term dictionary (byte order, prefix-compressed blocks of 32, the sparse
index built at open) and postings (delta document numbers and frequencies; a text field's
positions, with the reference index's gap of 100 between values; a stored text field's
offsets: value number and bytes), and keyword ordinal columns. Every posting is checked at
open. Red on stubs, 5 of 5 failing; green, 106 of 106 on builda.

## 2026-12-14: step 2, part 2a, the segment container

`fintan/segment/`: `encoding` (LEB128 varints, zigzag, little-endian fixed integers,
CRC-32C, a bounded reader throwing `FormatError`), `SegmentWriter` (documents in, format 1
bytes out, the same for any order of adding) and `Segment::open` (checks it all, then gives
fields, documents in id order, norms and their statistics, number and time columns, and
stored values). Every truncation and every flipped byte of a sample is refused. Red on
stubs, 11 of 11 failing; green, 101 of 101 on builda.

## 2026-12-14: step 1, part 1c-iii (second half), aggregations; step 1 done

Named terms, histogram, date histogram and stats aggregations on a search request
(`fintan/query/search.h`), their results on `reference::Results`, over every match and
bounded at 65,536 buckets. Red with the results left unfilled, 4 of 4 failing; green, 90
of 90 on builda. This ends design step 1.

## 2026-12-14: step 1, part 1c-iii (first half), sort, cursor and window

`fintan/query/search.h`: a search request as a value (query, sort keys, from, size, an
optional `search_after` cursor). The reference index orders by its keys then the id, gives
each hit its sort values, pages after a cursor, and bounds the window at 10,000; the
1c-i `search(query, from, size)` is now a request with no keys. Red on a stub, 6 of 6
failing; green, 86 of 86 on builda.

## 2026-12-14: step 1, part 1c-ii, the reference index: the rest of the queries

`fintan/query/term_match`: Lucene's wildcard, a bounded regexp compiled to an automaton
and run by Thompson's simulation (linear in the term, so `(a*)*b` cannot blow up), and the
optimal string alignment distance, all on code points. The query value gains phrase,
prefix, wildcard, regexp, fuzzy (prefix length, transpositions), range, exists and ids,
and bool gains filter; the reference index answers each, and refuses a query of the
wrong type for its field. Red on stubs, 15 of 24 failing (every new test); green, 80 of 80
on builda.

## 2026-12-14: step 1, part 1c-i, the reference index: term, match, bool, BM25

`fintan/query/query.h`: a query as a plain value, term, match and bool (must, should,
must_not, minimum_should_match). `fintan/reference/reference_index`: documents by the
host's version (a stale put or remove reported, a removal's version remembered), each
field analysed to term positions and a length; search scores by Lucene's BM25 over exact
statistics, keyword fields unnormalised, best first then by id, with from and size and the
total. Red on stubs, 10 of 10 failing; green, 66 of 66 on builda (incremental
Release, clang 19, warnings as errors).

## 2026-12-14: step 1, part 1b, the analyser, the schema and the document

`fintan/analysis/analyser`: UAX #29 words, folded (toNFKC_Casefold) or NFC, stemmed,
then edge n-grams after the whole term at its position; byte offsets into the UTF-8
given, by a new `decode_utf8` overload that reports each code point's byte; a word past
255 bytes is dropped but keeps its position; `analyse_keyword` folds or keeps a value
whole. `fintan/schema/schema`: text, keyword, number and time fields, names checked,
at most 1,000, `evolve` adds fields as the next version and refuses a change or a removal.
`fintan/schema/document`: an id of 1 to 256 bytes, the host's version, values checked
against their fields (a finite number, a keyword term within 255 bytes after folding).
Bounds and reasons are under the plan's Decisions. Tests first: on stubs 24 of 56 failed
(every new test but two that the stubs happen to satisfy); then 56 of 56. Run:
builda, arm64, clang 19, Release, warnings as errors, `-j2`, nice 19, after the
cluster's outage of about 17:45Z (builda rebooted; the first build after it met a clock
still being stepped, and passed when run again).

## 2026-12-14: step 1, part 1b, the English stemmer

`fintan/analysis/porter2.{h,cpp}`: `stem_english`, Snowball's English ("Porter2") stemmer
written by hand from Snowball's own `algorithms/english.sbl`, on code points. Tested on
Snowball's vocabulary (`fintan/analysis/data/`, BSD): red on a stub (both tests); a first
version from the published description failed 43 of 42,649 words, the current revision's
changes (the "inter" prefix, "ogist", "[consonant]ying", the "inning" words in step 1b);
after `english.sbl`, all 42,649 pass. Run: builda, arm64, clang 19, Release,
warnings as errors, `-j2`, nice 19: 29 of 29 tests.

## 2026-12-14: step 1, part 1a, the Unicode layer

`fintan/unicode/`: UTF-8 (`decode_utf8` replaces each maximal subpart of an ill-formed
sequence with one U+FFFD), the four normalization forms of UAX #15 and `nfkc_casefold`
(UAX #44's toNFKC_Casefold), and UAX #29 word boundaries with `words`, the segments
holding a letter or a number. The tables come from the UCD 17.0.0 files in
`fintan/unicode/data/` by `tools/ucd_gen.cpp`, run at build time (1100 word-break
ranges, 2081 canonical and 5914 compatibility decompositions, 961 compositions, 6183
case-fold ranges, a pool of 8504 code points); Hangul by algorithm. Tests first: on stubs
9 failed; then every case of NormalizationTest.txt and of WordBreakTest.txt (1944) passes,
with every code point outside part 1 invariant in all four forms and the folding
idempotent on every code point. The generator first missed UnicodeData's First/Last
ranges (Han, Hangul); `unicode_ucd_test.cpp` now pins them. Run: builda, arm64,
clang 19, Release, warnings as errors, `-j2`, nice 19: 27 of 27 tests.

## 2026-12-14: the Lugh plugin loaded at run time

Tom chose a runtime plugin over a build-time adapter: `plugins/auth_lugh/`, a shared
library behind a C ABI, loaded by `fintand`, as Anghammarad's identity plugin is. The
design (section 9), CONTRIBUTING, `LLMS.yaml` and the plan say so; the dependency check
confines Lugh's headers to `plugins/auth_lugh/` and scans `plugins/` once it exists (6
tests). Gate: builda, arm64, clang 19, Release, warnings as errors, `-j2`, nice
19: 13 of 13 tests, `fintand --version` and the package's host as before.

## 2026-12-14: step 1, the scaffold

Both targets from the start, in the stack dialect, after Anghammarad's scaffold and
Dagda's install and export:
- CMake 3.24, C++20; options `FINTAN_BUILD_TESTING`, `FINTAN_BUILD_SERVER`,
  `FINTAN_BUILD_FUZZING`, `FINTAN_WARNINGS_AS_ERRORS`; Dannan's `DANNAN_SANITIZE`.
- The library `fintan::fintan`, shared, installed and exported (`fintanConfig.cmake`,
  exact-version), with `fintan/version.h` generated and `fintan::library_version()`.
- `fintand` (`tools/fintand.cpp`, the composition root), `--version` only.
- `fintan_tests`: the version test (3), the IoC check (4, the root `tools/fintand.cpp`),
  the dependency check (5: the library includes only `fintan/`, `dannan/`, `dagda/` and
  the standard library; Lugh's headers only in its adapter; no `lugh` in the library's
  CMake). The two checks share `fintan/test/source_tree.{h,cpp}`.
- `test/package/`, a host of the installed package, run by `tools/ci.sh release`.
- `tools/ci.sh` (`check`, `stack`, `release`, `asan`, `tsan`, `coverage`), the CI and
  CodeQL workflows, Dependabot and Codecov settings; README (linking `LLMS.yaml`),
  CONTRIBUTING and the Code of Conduct, and `LLMS.yaml` naming the two (checker passes).

Gate: builde, arm64, clang 19, Release, warnings as errors, `-j2`, nice 19, packaged
Dannan 0.14.2 and Dagda 0.8.5: 12 of 12 tests; `fintand 0.1.0 (Dannan 0.14.2, Dagda
0.8.5)`; installed, and the package's host printed `consumer linked fintan 0.1.0`. A
planted `fintan/planted.h` with `#include "lugh/client.h"` and `std::getenv` failed 3
tests (both dependency checks and the IoC check), and 12 of 12 passed once it was gone.
`tools/ci.sh check` passes.

## 2026-12-14: the repository

Designed in Anghammarad's planning session and moved here at Tom's word, before any
code. In this session: `basemind init` (all capabilities; `basemind.toml` and
`CLAUDE.local.md`, both local); the server `fintand` decided and written into the design
(section 9, with format 1 widened for it); private repositories made on GitHub
(`origin`, by this session) and the forge (`forge`, by Ilmarinen, with this
repository's own token); `CLAUDE.md`, `LLMS.yaml`, `docs/principles-and-laws.md` (the laws in a search index's
terms, for the library and the server) and this record written; the design's section 9
brought into line with the stack (Dannan's HTTP and TLS, no Python in the tree, server
steps 8 to 11 numbered); `fintand`'s authentication made a plugin, Lugh the main one, at
Tom's word; `LLMS.yaml` passes the LLMS.yaml checker. Committed and pushed to both
remotes at Tom's word.

## 2026-12-31: the wildcard field, steps (a) and (b) (`feature/wildcard-field`, 1991bc9)

- `case_insensitive` in `wildcard_matches` and `CompiledRegexp`: ASCII letters only, as
  Elasticsearch 8.15 (single characters fold, in a class or out, before negation; ranges do not).
- `fintan/query/trigram.{h,cpp}`: byte trigrams ASCII-folded; plans for term, prefix and
  wildcard; `CompiledRegexp::plan()` after Russ Cox (exact sets, affixes, join trigrams);
  U+FFFD never planned as itself. Seeded property test: every value the matcher accepts, the
  plan admits. Gate: fintan_tests 464 of 464 on buildd.

## 2026-12-31: the wildcard field, step (c), the library (`feature/wildcard-field`)

- `FieldType::kWildcard` (4): refused unless stored; schema codec and segment open accept
  it, an older reader refuses it as an unknown type (docs/formats.md).
- Writer and merge: a wildcard value's distinct folded trigrams and the empty term, postings
  of frequency 1 without positions; no norms or columns.
- Searcher and reference index: term, prefix, wildcard and regexp on a wildcard field plan by
  trigrams then check the stored values (the reference checks every document directly);
  `case_insensitive` on those four queries, for text and keyword too; sort and aggregation
  refused. Gate: fintan_tests 472 of 472 on buildd.

## 2027-01-02: format 3 step 2, the columns and LDC's 31bc6a7 items

- 4282e4a (accepted by LDC): `query::check_numbers` refuses NaN bounds; query::compare's table
  test; generator fields n and u (kLong, kUnsignedLong; the red was the stats sum at seed 506,
  which led to the exact whole sum); segment merge at the ends of the whole types; the codec's
  int64 and uint64 round trip; changelog and host guide on int64 time values. ci.sh check fails
  without .git and prints its count; segment::gather refuses a NaN bound; the histogram picks
  n and u at 2^61 or 2^40.
- f9690dd (accepted by LDC, one mend owed): the columns, encodings all, dense and sparse, in
  blocks of 128 with starts, per-block bounds and a count; segment::Limits; read_column checks
  every count against the bytes left; bound_before orders -0.0 first. 511/511 (5 disabled),
  each of the 9 new tests failed once under its own break; ci.sh check 228/215; fuzz build ran
  60 s, 363,585 runs, no crash, 83 edges.
- Keywords and norms checked against Lucene 9.12.0 and ES v8.17.0 (reported to LDC).
- The mend of f9690dd: open refuses a nonzero count of values on a column with no rows
  (`OpenRefusesACountOfValuesOnAColumnWithNoRows`, a second column after the empty one; red
  seen: nothing threw). 512/512, 5 disabled.
- The fuzz run from the seeds: fintan_fuzz_segment (one binary running both targets, `segment`
  and `segment_sealed`, on every input), its starting corpus the six seeds the two targets give
  in code, written out by a throwaway program linked to segment_fuzz.cpp.o that walks
  dannan::fuzz::targets() (nothing committed). 60 s: 197,341 runs, no crash, 1,136 edges at the
  end (1,101 at INITED) against 83 from an empty corpus; 124 new units.
