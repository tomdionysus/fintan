# Fintan on the cluster design

This maps Fintan onto Dannan's cluster design, draft 4f
(`dannan/build/cluster-design-draft4f-2026-12-26.md`), and the maintainer's rulings it rests
on, rounds 1 to 31. Where this page and the design differ, the design wins and this page is
wrong. What Fintan will do at a merge of term chains is in
`TODO/2026-12-25-merge-design.md`. This page says only what Fintan holds, of which kind, and
what each call is.

Status: a plan being built. Nothing below is code yet unless it says so.

## Founding and waiting

- A node founds only by the operator's explicit act (R26). `fintand found` runs Dannan's
  found act. On the member event with cause `founded`, the node that ran the act, and only
  it, seeds the administrators and the sign-in method from its settings into
  `fintand.access` and `fintand.signin`, once: the seed is never read into the spaces again
  (draft 4g entries 124 and 128). Each administrator's id is derived from the founding's id
  and the sign-in name; the sign-in method is one record under a fixed key. A run writes only
  ids that have neither a record nor a marker, so a seeding cut short runs again without
  harm, and a removal made since is never undone. When it ends, the run writes a `seeded`
  mark into `fintand.access`, kept for good. A node restored, or whose stores were lost,
  never seeds of itself: the operator starts the seeding again with `fintand seed`. At a
  founding over old stores, Fintan does not seed where those stores held administrators in
  any form, and carries them over instead, once, by the node that ran the act; it seeds once
  where none had (entry 132). Fintan before the cluster design kept administrators only in
  settings, never in a store, so Fintan says of such stores that they hold none. That is judged once, from every named node's copy,
  and written down before anything else. The act is on the operator's
  loopback route (entries 113 and 114: an Ed25519 key, registered behind the same key check).
  A lone fintand no longer founds by itself.
- A node that was never founded and holds no store serves nothing (R27). Every call is
  answered 503 `cluster_block_exception`, with the reason "waiting for the cluster" and
  Dannan's `not_founded`.
- A node that holds stores from before, waiting for found-over, serves merged reads and
  writes from them, alone and at one copy. A decided call is refused, `not_founded`. Its
  writes follow the cut-off rules: a local term, no owner lease, no forward.
- With nothing configured, nothing is granted (R13). The loopback grant ends. Once the node
  is founded, the administrators and the sign-in method are cluster data. A node's own
  setting is then a logged break-glass, and it never crosses a join. Removal stops it (the
  maintainer's ruling, 2026-12-26): a node's settings never let in a token, credential or
  administrator that the node's copy of the cluster data shows as removed; an operator who
  needs break-glass puts a new one in the file. A node cut off still honours its own setting
  until the removal reaches it.

## Domain, spaces and objects

Fintan has one domain, fixed, named `fintand`. Spaces are opened at start, before any call,
and each names its kind (R17). Every merged space names its concurrent rule at opening,
`later_write_wins`, starting from Dagda's `Registers::defaults()`: an unnamed rule is
`later_write_wins` for a space founded by Dagda 0.8.6 or before but `keep_both` for one founded
on the 0.9 line, so code that left it out would give an upgraded cluster one rule and a new
cluster the other. A test cluster's space founded on the 0.9 line's defaults is founded again.

| Space | Kind | Holds |
|---|---|---|
| `fintand.documents` | merged, `later_write_wins` by Dagda's order | documents' records (`{index}/doc/...`), mappings |
| `fintand.indexes` | merged, `later_write_wins` by Dagda's order | shard records, manifests, writers' term chains, the fold's marks |
| `fintand.access` | merged, opened naming `ConcurrentRule::later_write_wins`, `tombstone_wins` and `TombstonePolicy::never` (a space's options are fixed at its founding; the default rule is `keep_both`) | the administrators only, nothing else ever (R13, R16; the maintainer's ruling of 2026-12-26: administrators kept as cluster data live in a merged space); one record per administrator under a random identity; other edits are later-write-wins, but a removal is final (the maintainer's ruling, 18:05Z): its marker beats any later edit of that identity and is kept for good, and adding the person again makes a new identity. An edit of an administrator this node holds as removed is refused by Dagda (the conflict names the key and what was found is the removal); Fintan answers 404, the administrator is gone, and writes one key a commit so no other edit is refused with it. An edit whose removal was made elsewhere and has not arrived is saved here and lost at the merge: Fintan answers it as saved on this node (the reply's `_shards`), watches the space, reads the key again on each head move, and logs the edit as lost to a removal when it shows the marker. Fintan never removes an entry it meant to expire: expiry leaves no marker, removal leaves one for good. The marker policy is the whole space's, so anything else kept here could never be written again once removed |
| `fintand.signin` | merged, opened naming `ConcurrentRule::later_write_wins`, with the default markers | the sign-in method (R13), a record that is replaced and may be removed and set again |
| `fintand.decided` | decided | caller conditions' state, index births and ends with their counts (R18), roles by random identity (R20) |

Objects: a document's source and a segment chunk. Both are immutable and named by content,
and both are kept alive by the registers that name them. Both are written at `persisted`,
never Dagda's default (`replicated`): on the disk that took the put before it returns (the
design, sections 2 and 4; the maintainer's ruling, 2027-01-01). The copies beyond the first
are owed, and Dagda pays them afterwards: the commit that names the object claims it toward
write_copies (a target, never a gate), places it first on nodes that lack it (Dagda's
`retain_data`, 0.8.6), and the owed pass finishes when members return. What only a lost
node held goes with it, and that is the level. A read of an object gives one of four
answers: the bytes; none; `copies_unreachable` (a retryable 503, or a failed shard);
`named_and_gone` (a named answer, and the shard is rebuilt from its documents). At Dagda
0.8.6 an object whose only holder is down reads as gone, so a segment a manifest names and
the store does not return is retried first, with backoff, and the shard is rebuilt only past
a bound, its evidence saying the holders stayed unheard; from 0.9.0 a loss `settle_absence`
proves is rebuilt at once (the maintainer's ruling, 2027-01-01).

For an operator, in plain words: a write that a node acknowledged just before it stopped
may be unsearchable, and unreadable, on the other nodes until that node returns or the
copies it owed land. If the node never returns, that write is lost. That is what the
`persisted` level promises, and it is not a fault.

Identity (R20): an index is a space-like name inside Fintan's own spaces. It is identified by
the cluster, the name and its count, and the count is kept in `fintand.decided`, never as
Dannan's `space_ended`. A role gets a random identity at creation, with its name as an
attribute. A document's `_id` is the document itself.

## Calls by kind

Merged; these are accepted on any node, a cut-off one included, and never refused for want of
other nodes:
- `PUT`/`POST /{index}/_doc[/{id}]`, `DELETE /{index}/_doc/{id}`, `_update` without
  `if_seq_no`;
- `_bulk` actions `index`, `update` and `delete` without conditions;
- an index created by its first write;
- `PUT /{index}/_mapping`: a union; a field type that clashes is held per index, as the
  named exception;
- reads and searches, from what the node holds, marked as possibly behind;
- writes to the administrators (`fintand.access`) and the sign-in method (`fintand.signin`).

A condition on absence (`op_type=create`) is on the key's decided state, where "nothing held"
is one kind: never written and removed are the same to it, as they are to Elasticsearch
(draft 4g, rule 4).

Decided (R22, an outside protocol's optional condition; the promise is "held as far as a
majority had seen"); a cut-off node refuses these by name, as a 409 or 503 naming
`no_majority`:
- `if_seq_no` with `if_primary_term`, on any write or `_bulk` action;
- `op_type=create`, `_create`, and the `_bulk` action `create`;
- `version_type=external` and `external_gte`.

Decided (its own kind):
- `PUT /{index}` (R16.3, a unique name), `DELETE /{index}` (R18);
- role writes.

The node's own guard: none today. Fintan has no version that an outside protocol forces on
every call (R19).

## Numbers

`_seq_no` and `_primary_term` reach the client in the reply (R14). When the owner holds its
lease, they come from the owner's term. When the node is cut off or waiting, they come from a
block that belongs to this node alone (draft 4f, section 5). A number once given never
changes. The fold's winner is a new write with a new number.

## Refusals and marks, as Elasticsearch answers

| Dannan or Dagda | Fintan's answer |
|---|---|
| `not_founded` | 503 `cluster_block_exception`, "waiting for the cluster" |
| `no_entry` for `fintand`, the fixed domain not yet reached | 503 `cluster_block_exception`, "waiting for the cluster", never a 404 (draft 4g; Fintan waits for the event that the identity arrived, entry 106) |
| `no_entry` for anything else, `no_such_class` | 404 `index_not_found_exception`; 400 `illegal_argument_exception` |
| `domain_not_decided`, `numbers_spent` | 503, retryable, naming the reason |
| `no_majority` | 503 `cluster_block_exception` naming the set, for a decided call only |
| `change_pending`, `directory_recovering`, `lease_wait` | 503, retryable, naming the reason; for `lease_wait`, a `Retry-After` header from the answer's `lease_wait_left`, the longest wait still running among the members that answered (entry 125) |
| `copies_unreachable` | 503 for a get; a failed shard in a search's `_shards` |
| `named_and_gone` | a named error for a get; the shard is rebuilt |
| outcome not known, `timed_out` with `not_known` (any end after the change was sent) | 500 `outcome_unknown_exception`, saying the write may or may not have happened; Fintan puts its own id in decided values, so a strict read settles which change stands |
| `set_reformed` with a loss, a condition read before it | 409 `version_conflict_engine_exception`: the condition is void, and the client reads again |
| `cancelled` (nothing was sent) | 503, retryable: the write did not happen |
| spread (copies held) | the write reply's `_shards`: `total`, `successful` as the copies held; a `_bulk` item reports its own |
| `stores_lost`, `store_unavailable` | 503 naming the store |
| mark `behind` | served; the reply's header says the node may be behind |
| mark `late` | handed to the fold (merge design, 8a): kept until Fintan answers each item. A decided value handed over carries its accepted ballot; what several former members bring for one key comes ordered, later formation first, then higher ballot, again when another returns. The first stays "not known to be decided" unless its bringer knew, and Fintan never treats it as decided (entry 134) |

## Changes over several keys

None: Fintan builds no change over several keys or several sets. `_bulk` is one change per
item. Dannan's hold (4.7 has not passed the model) does not touch Fintan's work.

## Leases

The owner of an index's shard holds a register lease through Dagda (draft 4f, section 4.6).
Without the lease (cut off, waiting, or in `lease_wait`), the node writes under a local term,
searches an overlay of those writes, and forwards while the owner is reachable. The writes
are folded into the owner's chain later.

After the owner stops, a node that has not yet dropped it from its roster still forwards to
it, and answers 503 "may have been made". A node forwards only to an owner in its active
roster, so this lasts at most that node's `dead_after` after it last heard the owner. After
that the write is tried here (the lease is taken, or the write is answered `lease_wait`
until the lease's absence window ends) or forwarded to the new holder. A write answered so is
whole or not made, never half made. The client reads it again before retrying. This is
design 9.4, held by ServerClusterOneDown (develop b5d2e79).

## What Fintan needs from Dannan and Dagda

- Dagda:
  - open a space naming its kind and merge rule (3.13, 4.4);
  - a decided change, a strict read, and a register lease with its number and term (5);
  - the object read's four answers (5);
  - late data handed over per space (4.9, 10);
  - stamps and Dagda's order (5);
  - object classes named at the domain's birth (4.1).
- Dannan:
  - the found act, callable from a host's setup step (4.4);
  - state events: `member` with its cause, `not_founded`, `unfounded`, `cut_off`,
    `lease_wait` (5);
  - this node's number block (5);
  - the founding id, from which the cluster's UUID is made (5);
  - F and the rates, readable from the list (4.6).
