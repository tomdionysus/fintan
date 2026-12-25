# Fintan principles and laws

These principles and laws govern every part of Fintan: the library `fintan::fintan` as any host
runs it, and the server `fintand`, which hosts the library on a cluster of its own and serves the
Elasticsearch API. They set the product's boundary and the priority contract every component
must keep. They are constraints on design and implementation, not performance aspirations.

The four scheduling laws and five self-healing disciplines keep the numbers and order every
project in the stack cites them by, so "law 2" or "discipline 5" means the same here as in
Dannan, Dagda or Lugh. They are stated here in a search index's terms. Each change that touches
scheduling, admission, priority, retry or recovery says which law it serves and which discipline
it follows.

## The principle behind the laws

Fintan is built for the people who search and for the systems that hand it documents. Someone
typing a query, a host asking for results and a client indexing a document through `fintand`
come before Fintan's own work: merges, rebuilds, splits, compaction and cache warming, which is
nonetheless never left undone. The laws below say who goes first so that this holds.

Fintan is built to an elite standard of engineering practice. It recovers by itself: a writer
lost mid-flush, a node rejoining with old manifests and a shard split cut short all come back
without an operator's hand. It proves what it claims: Unicode's test files, a worked BM25
reference, a differential gate against a plain in-memory index and Elasticsearch's own documented
requests and responses are its specification. It is bounded in every resource and every wait:
terms per document, query clauses, result windows, buckets, cache bytes, fan-out and deadlines.

For an index, the two meet in one place: an answer never claims more than it knows. Every answer
carries the cursor it reflects and names the shards that did not answer, so a search that is
behind or partial says so, and is never shown as whole.

## Conceptual principles

### Fintan is a full-text index

Fintan indexes documents and answers queries over them: terms, phrases, prefixes, ranges,
relevance, sorting and aggregations. Through `fintand` it also keeps the documents it is given,
because an Elasticsearch client expects its source back. It is not a general database, a log
pipeline, a dashboard or an identity service. A feature outside search is added only by the
owner's decision, never because a neighbouring product has it.

### The index is derived, never the truth

The host owns its documents and its order of change; the index is built from them and can always
be rebuilt from them. A commit records the host's cursor, so a writer that loses its newest work
resumes from there and the host replays. In `fintand` the same holds within one program: the
document store and its change log are the truth, the index is derived from the log, and a
document is acknowledged once the store holds it, never because a segment does.

### Authority and presentation remain separate

The host, or `fintand`'s document store, owns which documents exist and at which version. The
index owns only what it has seen up to its cursor. A host's screens and a client's results are
presentation: they show what an answer says, including its cursor and missing shards, and never
infer a document's absence from an index that is behind.

### Control, data and cache are distinct

Fintan separates control (leases, epochs, manifests, schema versions, health, status), immutable
DATA (segments and delete bitmaps in Dagda's objects; in `fintand`, documents and the change log)
and optional, non-authoritative CACHE (a node's warm segments, decoded term blocks). Every
component keeps the distinction:

- control and status stay answerable whatever flushes, merges or rebuilds are doing;
- an answer is computed from segments a manifest names, never from a cache's idea of them;
- a cache is an optimisation, evicted at will, never proof of what an index holds.

### Work is bounded and event-driven

A new manifest reaches readers as a notice from `heads().watch`, never by polling. A flush is
woken by its document or byte bound or its age bound; a merge by the segments a commit leaves
behind. Every queue, cache, buffer, scatter and wait has a configured bound, and a request past
its bound is refused with the interface's own error. A failure or a degraded state is visible in
`status` and actionable, never an indefinite wait.

### Compatibility is explicit

Compatibility with Elasticsearch clients is defined by the API as Elasticsearch documents it and
by named tests, not assumed. Every endpoint, query and aggregation `fintand` accepts is one it
serves completely; what it does not serve is refused with Elasticsearch's error shape, never
half-answered. A compatibility path never weakens TLS, authentication or the priority contract.

## The classes of work

- **Control** is health, status, leases and their hand-over, manifest commits, configuration,
  cancellation, the drain and shutdown, and the bounded control work needed to admit a request.
  It must stay answerable whatever else is happening.
- **A client** is a person or a system waiting right now: a query from a host or through
  `fintand`, and, through `fintand`, a document write up to its acknowledgement. Clients are
  equals: a search does not wait for a write because it is a write, nor a write for a search.
- **A loader** is durable work somebody asked for that must finish but need not finish first:
  taking documents from the host's change source into the in-memory segment and flushing it, the
  work that keeps the "searchable soon" promise; a rebuild a host asked for; `refresh` and
  `refresh=wait_for` waiting on a flush.
- **Speculative** work is everything nobody is waiting for: merges, splits, compaction, cache
  warming, removing old epochs' manifests, trimming `fintand`'s change log and diagnostics. It may
  be deferred, but it must happen: none of it is switched off or starved because the node is busy
  (law 2). A shard past its segment-count bound, a shard past its size bound awaiting a split,
  deleted documents not yet merged away, lower epochs' manifests not yet removed and a change log
  every index has committed past are all owed progress (law 4).

Work has exactly one class, read from Dannan's work classes; no part of Fintan keeps its own
notion of which work is which. A request's class is the class of answering it; the work it starts
has its own. A `_bulk` request is client work up to its acknowledgement; flushing what it brought
is loader work, and merging the segments that leaves is speculative.

## Scheduling laws

1. **Thou Shalt Not Make Control Wait.** Health, status, lease hand-over, manifest commits,
   cancellation, the drain and shutdown never queue behind queries, flushes or merges. Control
   has its own reserved admission and execution capacity, which lower classes never occupy. That
   reservation is a floor, set aside first, not a share of the clients'.
2. **Thou Shalt Not Make The Client Wait. And no client may be allowed to make another client
   wait.** Queries and acknowledged writes have priority over everything but control, to a point,
   and equal priority among themselves. Maintenance and background work must happen: a share of
   the node's CPU, store bandwidth, memory and time is always reserved for it, an idle node gives
   it all of them, and its share rises as its backlog grows (segments past their bound, shards
   awaiting a split, deletes awaiting a merge), up to a bound, whatever the clients are doing. The
   loader has a reserved share of its own. Within what is left the client comes first, and loader
   and background work may cost a client no more than their shares: a query is never queued
   behind a merge beyond the merge's share. The shares are options with documented defaults, not
   part of the law; none of them may be zero. One caller must not consume a shared resource to the point where
   another cannot start: query memory, the segment cache, scatter fan-out, result windows,
   aggregation buckets or a shard's writer. So every per-client resource has a bound per index,
   a bound per caller and a bound over the whole node. A query built to be expensive cannot lock
   others out of search.
3. **Thou Shalt Not Make The Loader Wait, Unless It Would Make A Client Wait.** Without client
   contention, flushes and rebuilds use the CPU, memory and store bandwidth available. They may be
   paced by hard limits (memory, a segment's bounds, the store's own pace) and are not paced by an
   artificial quiet period or by the mere existence of other loader work. A flush is never
   delayed behind a merge. Loader work yields to a client rather than negotiating with one, down
   to its reserved share and no further.
4. **Thou Shalt Not Shoot Thyself In The Foot.** No operation, code path or subsystem may leave a
   node, an index or the cluster in a state it cannot recover from on its own. Laws 1 to 3 decide
   who goes first; this one decides what may not be done at any priority. It vetoes all three,
   and where it conflicts it wins.

   "Non-recoverable" is deliberately broad, and for Fintan it means any of these:

   - it needs physical access to fix: on a remote node, an outage until somebody travels;
   - it needs manual state surgery: a manifest edited by hand, a register deleted by an
     incantation only one operator knows;
   - it loses something already acknowledged: through `fintand`, a document answered as indexed
     or stored; in the library, a commit whose cursor the host was told of;
   - it breaks an index's promises: a manifest naming a segment that is gone, a stale writer's
     manifest standing over its successor's, a cursor that claims documents the index has not
     taken, an older version of a document overwriting a newer one;
   - it cannot be stopped or restarted cleanly, so the ordinary remedy is unavailable;
   - it locks out the people who would fix it: status and the operator's tools stay usable
     whatever an index is doing;
   - it degrades without bound and offers no path back: segments that are never merged,
     old epochs' manifests never removed, a cache or a delete bitmap that only grows.

   The last is the easiest to ship by accident and the hardest to see, because the node stays up
   and reports itself healthy the whole time.

   Its test: *if this goes wrong on the node furthest away, does it come back without me?* If the
   honest answer is no, it does not ship in that form.

These laws define priority, not polling. Client demand, completion, manifest notices and pressure
thresholds wake or pace work through events.

They also define priority, not exclusion. The strict order is:

```text
control > client >> loader > speculative
```

Capacity is used work-conservingly where safe. When a higher class arrives, a lower class may have
only a bounded amount of work outstanding that cannot be pre-empted: a merge yields between
blocks, never holding a query's memory or a writer's flush. Flushes must still be shown to keep
the "searchable soon" bound under a sustained run of queries. The loader's share and the
background share must each prove continued progress under sustained client work, for every kind
of work in the class: flushes and rebuilds, merges, splits, compaction, cache warming, removing
old manifests and trimming the change log alike. A gate that waits for the node to be quiet
breaks this.

## Self-healing disciplines

Law 4 comes with five disciplines for how a component behaves when something is wrong. They exist
because failures that do not fail loudly cause outages that surface one at a time, each hiding the
next. They are cited by number like the laws.

1. **Re-derive, don't assert.** A check that fails against recorded evidence probes the ground
   truth and re-stamps the evidence. It never retries the stale assertion. The index is itself
   re-derivable bookkeeping: a shard whose segments disagree with its manifest, or whose
   statistics do not add up, is rebuilt from the host's documents, never trusted. The standing
   manifest is found by reading the epochs present, never from a cached belief about who writes.
2. **One work-item policy.** Every retried unit of work has backoff, a failure budget, a visible
   parked state and an operator action: a flush the store refused, a merge that failed, a
   rebuild batch, a scatter to a shard that did not answer. No loop retries at a fixed interval,
   and no wait on another node lacks a deadline. "Not yet" must never silently become "forever":
   a shard that cannot flush says so in `status`, with its lag behind the host's cursor.
3. **Recover by resolving.** Recovery does not throw on an inconsistency that has a deterministic
   resolution. It resolves it, logs one line, records the outcome so the next start does not see
   it again, and counts it. A manifest from a lower epoch is removed; a segment no manifest names
   is left to Dagda's collector; a split that stopped half way serves from the old shard and goes
   on; a writer that finds a cursor behind the host's replays from it. Only a genuinely fatal
   condition may refuse to start. A configuration the node cannot work with is refused at startup
   for the operator to correct. A component that stays up with a counter to read beats one that
   exits correctly.
4. **Compact history out of the hot path.** The size of live state depends on what is live, not on
   its history. Merges drop deleted and superseded documents; a delete bitmap is replaced, not
   appended to; lower epochs' manifests are removed; in `fintand`, the change log is trimmed once
   every index has committed past it. Query, merge and rebuild cost scales with the live
   documents, not with how many times they changed.
5. **A bound smaller than one unit of its own work is not a bound.** A cache whose eviction can
   evict what a running query needs converts a linear operation into a quadratic one, silently.
   The same holds for any budget: one that cannot admit one item does not degrade gracefully, it
   fails superlinearly and without a log line. The segment cache admits the largest segment
   chunk a query must hold; a merge's budget admits one merge of the policy's smallest tier; a
   writer's memory admits one document of the largest size the schema allows; a request body
   admits one bulk batch of the configured size. Prefer a bound derived from the unit's observed
   size, make a budget that cannot admit one item a visible error at startup, and count pinned
   entries against the budget.

## Non-bypassable end-to-end invariant

Classifying a request at the boundary is necessary but not enough. Its priority travels with it
through every resource it can wait for or occupy:

```text
query intent -> host call or HTTPS (fintand) -> admission -> throttle -> executor
             -> manifest read -> segment cache -> store read -> scatter to shards
             -> merge of results -> answer with cursor and evidence
```

No function called from bounded work may hide an unbounded operation. While waiting for slow work,
a lower-priority operation may not hold a shared lock, executor slot, buffer, cache pin or a
shard's writer if doing so can block control or a client.

Priority inversion is a correctness failure, not merely a poor benchmark. Flushes, merges, splits,
rebuilds and cache warming must not delay a query, a write's acknowledgement or a health answer.

These are software scheduling invariants, not a promise that failed hardware or an unreachable
peer has zero latency. When a required resource is unavailable, a query answers from what the node
holds, with the cursor that shows how far behind it is and the shards that did not answer, where
its contract permits. Otherwise it fails within an explicit deadline with the interface's own
error. It never waits indefinitely while lower-priority work goes on against the same resource.

## Review gates

Any material change is reviewed against these questions, beside the gates in `CONTRIBUTING.md`.

- Can health, status, a lease hand-over, a manifest commit or shutdown queue behind queries,
  flushes or merges? (Law 1.)
- Can a query or a write's acknowledgement wait for a merge, a rebuild or another caller's work?
  Can one caller exhaust memory, the cache, fan-out or a writer that another needs? (Law 2.)
- Can any loader or background work be switched off, given a zero share or starved because the
  node is busy? Does an idle node give background work everything, and does its share rise with
  its backlog? (Laws 2 and 4.)
- Is a flush held back by anything other than a client or a hard limit? Does it still keep the
  "searchable soon" bound? (Law 3.)
- If this goes wrong where nobody can reach it, does it come back on its own? Can an acknowledged
  document or commit be lost, a stale writer's manifest stand, or a cursor claim what was not
  taken? (Law 4.)
- Is any retry, queue, buffer, cache, scatter or in-flight request unbounded, or bounded below one
  unit of its own work? (Disciplines 2 and 5.)
- Is polling being introduced where a notice or owned state transition exists?
- Is a cached segment or a stale manifest being taken for what an index holds?
- Does an answer that is behind or partial say so?
- Does a compatibility path silently change TLS, authentication or the priority contract?

If any answer is uncertain, add characterization or regression coverage before changing the
mechanism.
