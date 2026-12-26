# Fintan's merge: a design for Tom (draft, 2026-12-25; on paper, no code)

Tom's round seven ruled that "hosts must make merges work": a hold is for exceptional cases
only, and two same-key clusters, or two sides of a split, should usually merge unattended.
Fintan said every merge would be held. This is its merge design, written during the stop
with LDC's leave, for Tom through LDC. Nothing here is built. It rests on rounds one to
seven as relayed (`lir-develop-cluster/build/cluster-model-relay.txt`, `round-7-line.txt`),
which are not final.

## What would go wrong today

Both kinds of meeting go the same way: two clusters joining under one key set, and the two
sides of a split healing. Dagda folds each register to the greater (stamp, node), so a key
both sides wrote keeps one value and loses the other, with no sign.

1. **Terms and the log collide.** Each side's owner of an index takes epochs from its own
   lease and numbers its writes from its own `_seq_no`. The keys `{index}/term/{e}`,
   `{index}/log/{s}/{e}` and `{index}/doc/{id}/{s}/{e}` (design 9.1) can therefore be
   written on both sides with different contents. The fold keeps one of each. The loser's
   acknowledged writes vanish from the log, or are judged a stale owner's and ignored.
   This breaks round five's "no acknowledged write is dropped without a sign".
2. **Index records collide.** Two sides that each created index `x` both wrote incarnation 1
   under one key (`fintan/index/indexes.cpp:117-142`). One mapping and one shard layout
   stand; the other side's manifests then name segments built under a record that no longer
   stands.
3. **The cluster UUID is one value** (`server/cluster_uuid.h`, made under a lease at
   `tools/fintand.cpp:240-253`). Two clusters that meet each hold one.
4. **A lone or cut-off node has no way to write.** Every write goes to the index's lease
   holder. With leases on the agreed register, a node in a minority can neither reach the
   owner nor become one, so it refuses plain writes. Rules 2 and 3 say it must accept them.

## The design

### 1. Keys that never collide

Every key a writer makes names its writer: the holder beside the epoch. The holder is the
node id (kept with the state directory, as Dannan proposes) together with Fintan's
incarnation on that node (the state table's D8: the agreed list keeps an incarnation for
each member and hosted system). The node id alone is not enough. A node restored from an
older copy keeps its id and would number its writes again from the copy's point; with
the id alone, those keys would collide with the ones it wrote before (the table's A4,
which is the same hazard for Dagda's writers).

- `{index}/term/{e}/{holder}`, holding `start`, and `after`: the term it took over from;
- `{index}/doc/{id}/{s}/{e}/{holder}` and `{index}/log/{s}/{e}/{holder}`.

The manifests are already keyed this way, `{index}/{shard}/{epoch}/{holder}`. Two writers
can then never write the same key, so the fold drops nothing. Within one chain of terms
the rules of design 9.1 stand unchanged.

### 2. One chain per index, folded when there are two

A term names the term before it (`after`), so an index's terms form a chain. Normally the
chain has one head. A meeting leaves two or more heads with a common ancestor, the fork.
The index's owner (whoever holds its lease once the views agree) **folds** every head
other than its own:

- It walks that head's chain from the fork and takes, per document id, the last state that
  chain wrote: a put or a delete.
- For an id written on only one side after the fork, that state stands.
- For an id written on both sides after the fork, the later write by Dagda's order stands.
  Neither side saw the other's write, so under round seven a delete wins only over what it
  saw, and the ordinary later-write rule decides. Writes before the fork are common
  history and are left alone.
- Each winner from the other chain is written into the owner's own chain as an ordinary
  new write: next `_seq_no`, and `_version` one past the greater of the two sides'. A
  client holding an old `_seq_no` then meets a version conflict, which is correct: the
  document changed.
- The fold runs on the worker in turns of 100, like a `_bulk`, so requests are served
  between turns. It ends by writing `{index}/folded/{e}/{holder}`, which holds the point
  it reached, so nothing is merged twice ("what it saw is not merged again", round four).

Because each winner becomes an ordinary log entry at the end of the owner's log, the
library's writers pick the folded documents up as plain changes, through the cursor they
already follow. The index is not rebuilt. The other side's manifests stand below the
lease order and are removed at the next commit, as a stale writer's are today.

Whole documents are the unit. A partial `_update` on one side and a rewrite on the other
keep one whole document, the later one; fields are not merged, as Elasticsearch never
merges fields either.

Each write must carry the stamp the later-write rule compares. **Needed from Dagda:** read
a register's (stamp, node), or be given the hybrid stamp a commit took. Otherwise Fintan
records the node's wall clock and node id itself, which orders worse.

### 3. A cut-off node writes under a local term

When the owner is known to be unreachable (the view says so before anything is sent), a
plain write is not refused and does not wait. The node opens a **local term** for the
index, `{index}/term/{e}/{holder}` chained after the last term it saw, without a lease.
It writes there as an owner would, answering with the `_seq_no` and `_version` of its own
chain and reporting a spread of one, never a failure (round three). At the heal, the
local term is a second head and is folded as in 2.

- A forward that was sent and whose answer timed out is not rewritten locally. It answers
  with the ordinary timeout and the client retries, as against Elasticsearch, because the
  owner may have applied it.
- A cut-off node's own writes must be searchable there ("searchable soon"). The library's
  writers run only on the lease holder, so the node keeps an in-memory overlay segment of
  its local term's documents and searches it beside the standing manifests. The overlay is
  dropped once the fold has carried those documents into the owner's chain. Answers say
  they may be behind (round three).
- While the owner is reachable, writes still forward to it. That is one hop on writes to
  another node's index, and it keeps Elasticsearch's single order. Whether to write locally
  always and fold continuously instead (rule 4) is question 6.

### 4. Index records, mappings and index deletes

- **An explicit create**, `PUT /{index}`, fails in Elasticsearch if the index exists, so it is
  a condition, and under round eight ("every condition is decided") it needs a majority and
  is refused at once without one. It cannot make an index twice.
- **Two creates of one name by writes** (a write to a missing index creates it, with no
  condition) that neither side saw are one index. The record keeps the
  later side's settings. If the shard layouts differ, the writers rebuild, from the empty
  cursor, every shard of the standing layout that has no manifest. That is a rebuild of
  derived data, never a loss.
- **Mappings merge by union of fields.** A field mapped the same way on both sides merges.
  A field mapped differently on each side (say `long` on one and `keyword` on the other)
  is Fintan's one real conflict, and it is the **named exception**: that index alone is held.
  The documents are kept, its owner keeps serving under the standing mapping, the operator
  is told, and an operator act chooses the type. The rest of the cluster merges as normal.
- **An index dropped on one side and written on the other** (round seven: a seen delete
  covers only what it saw). Today's incarnation tombstone counts drops but says nothing of
  what a drop saw. It becomes `{index}/tombstone/{incarnation}`, holding the term heads the
  drop had seen. At the fold:
  - Writes on the other side up to the point the drop saw are covered and stay dropped.
  - Writes after that point were not seen. They come back as a new incarnation holding only
    those documents, under the mapping of the side that wrote them.
  - If the other side wrote nothing after that point, the drop wins whole.

  So a dropped index's documents never come back under a record that says it was dropped.
  The record and its documents always agree.
- Fintan keeps no expiry, so round seven's "expiry is not a write" asks nothing of it.

### 5. Roles

Roles are merged data under the ordinary later-write rule. A delete already writes a value
and never removes the register. A role edited on both sides keeps the later whole role. A
role deleted on one side and edited later on the other comes back, as round seven rules.
Every role whose two sides differed is named to the operator after the merge. Whether a
loss of permission should win instead is question 4.

Round nine, "both sides' admins over the whole", touches this section in two places:

- **Administrators named in settings.** `auth.administrators` is each node's own setting.
  The yielding side's administrators therefore hold every permission only through their
  own nodes. Through those nodes they can change roles for the whole cluster, so they do
  administer the whole. To make them administrators on every node, the settings would have
  to merge, which is the operator's act, or the administrators would have to move into the
  cluster's data.
- **A role of one name on both sides.** The later-write rule keeps one side's holders, so
  the other side's administrators can lose a grant held under that name. Round ten,
  ruling 3, settles it:
  - the staying side keeps the name;
  - the yielding side's role is kept whole under a marked name, so its holders keep their
    grant;
  - any administrator may rename, join or remove it afterwards.

  So a role edited on both sides keeps both roles, the staying side's under its own name,
  instead of keeping the later one. The later-write rule now applies only within one
  cluster. The same goes for an index whose name both sides hold: section 4's "one index"
  holds for two sides of one split, and the yielding cluster's index is kept whole under a
  marked name. Whether ruling 3 covers index names as well as roles is for Tom to confirm.

### 6. The cluster UUID

Elasticsearch clients show it but do not pin it. Two options, for Tom:

- **(Recommended)** Take the cluster identity Dannan's founding makes, if the agreed member
  list carries one. Then Fintan makes no UUID of its own: no lease, no 30 s wait, and a
  lone node starts. Before a cluster exists, `GET /` answers `"_na_"`, as Elasticsearch
  does before its cluster forms.
- Otherwise keep Fintan's own UUID, with a fixed rule at a merge: the larger side's, or the
  side holding the first member of the agreed order on a tie (round three's tie-break). The
  side that yields logs its former UUID.

### 7. The waiting state (design point)

fintand never exits because a register space will not open or the UUID is not yet known
(today: `tools/fintand.cpp:212-214` and `:246-253`). Instead it serves a named state,
**waiting for the cluster**, until the spaces open; Dannan's node-state events tell it when
to try again.

- While waiting, every route answers HTTP 503 with Elasticsearch's
  `cluster_block_exception` and the reason "waiting for the cluster". Elasticsearch clients
  already retry that. `GET /` and `_cluster/health` answer, with status `red` and
  `cluster_uuid` `"_na_"`.
- Round seven: a node "may accept, never without its checks". Fintan's checks need the
  stored roles in `fintand.documents`. A fresh node holds none, so it cannot check a stored
  grant. The state table (draft 1, Table A, row S2) lets a waiting node open and write a
  register space as a cluster of one, so it does have somewhere to write. With an
  authenticator, it serves only callers named in its own settings (`auth.administrators`),
  which need nothing stored. Every other caller gets "waiting for the cluster".
- Without an authenticator every caller may do everything, on loopback only, so the checks
  are trivially met, and a waiting node accepts plain writes under a local term (3).
- On a waiting node, writes to roles (`_security/role`) are refused with "waiting for the
  cluster", even from an administrator. Under the table's D4 and Q3, a waiting node's
  access settings must never replace the cluster's as "the later write" when it joins.
- Decided writes on a waiting node: `no: waiting_for_peers` (Table B, S2), answered at
  once as 503.

### 8. Unreachable means at once

This is the ruling that unreachable copies give an ordinary error at once, never a hang.

- A forward to an owner the view already says is unreachable no longer waits out
  `refresh_wait_ms` plus 15 s (`tools/fintand.cpp:256`). A plain write goes to a local term
  (3); a decided write fails at once with 503.
- A scattered search no longer retries rounds against a node the view says is unreachable
  (`server/scatter.cpp:82-111`). That node's shards are counted at once in
  `_shards.failed`. The deadline stays only for nodes believed reachable that do not answer.

### 8a. Round ten: late returns and mixed commits

- **Late return (ruling 1).** A node away past a space's delete-marker window, or restored
  from an old copy, is handed to Fintan's merge marked "late". The fold does not merge it
  blind:
  - documents the cluster never saw are folded as usual;
  - a write to an id the cluster deleted is dropped, so nothing deleted reappears, and is
    named to the operator, who may restore it;
  - an index or role the cluster dropped stays dropped, with the same report.
- **One commit over both kinds (ruling 4).** Today a `_bulk` turn writes each index's
  actions in one commit (design 9.1). A turn that mixes plain actions with decided ones
  (`create`, `if_seq_no`) would be decided whole, so a cut-off node would refuse all of
  it. A turn is therefore split into a merged commit and a decided commit. Elasticsearch
  answers each `_bulk` action by itself anyway, so the cut-off node takes the plain actions
  and refuses only the decided ones.

### 8b. Round eleven

- **No credential crosses (ruling 2).** Today a node with no authenticator gives every
  caller every permission, on loopback only (`server/settings.cpp:136-140`,
  `server/access.h:57`). In one cluster where some nodes have an authenticator and others
  do not, anyone on the unauthenticated node's own machine administers the whole cluster:
  that is an identity with no credential acting over everything. The design makes the
  authenticator cluster data, recorded at founding:
  - A node whose setting differs from the cluster's answers "waiting for the cluster" and
    serves nothing until the operator brings the setting into line.
  - At a merge, the staying side's choice stands. A yielding cluster with no authenticator
    brings no identity, and its nodes need the staying side's authenticator before they
    serve.
- **Named, and gone (ruling 3).** A cut-off commit can name an object that was collected
  meanwhile. Fintan names objects in two places:
  - A document's source object. The document is answered with its id and `_version` and
    no source, as a named answer ("source gone"), and reported. It is never answered as
    "not found" and never as an empty document.
  - A manifest's segment object. That shard's manifest is not read as whole: its writer
    rebuilds the shard from the document store from the empty cursor (derived data), and
    the scatter reports that shard as failed until the rebuild is done.
  Today the code assumes every object a commit names exists: a missing one is a read
  failure.
  Dagda's four read answers (drafted, not built) are found, `copies_unreachable`, not
  found and `named_and_gone`. Fintan keys on them as follows:
  - **"Source gone"** comes only from `named_and_gone`, since a source is always read
    through a document's key, which names it.
  - **A shard rebuild** comes from `named_and_gone` or not found on a segment.
  - **`copies_unreachable`** is never final. A get answers 503 at once, and the scatter
    counts that shard in `_shards.failed`, to retry.
  A final answer needs every member of the object's set, so with one member away a lost
  segment stays `copies_unreachable` until that member answers or is retired, and searches
  fail that shard meanwhile. The index is derived, so its writer may also rebuild a shard
  whose segment has stayed `copies_unreachable` past a set time without waiting for the
  final answer. That costs a rebuild and is always safe; the time is a setting.
- **Wrong clock (ruling 4).** In the fold (2), a write stamped beyond the bound never wins
  by its stamp. It is handed on marked "clock out of bounds", treated as a late return
  (8a), and reported. `_seq_no` and `_version` never come from the clock, so nothing else
  in Fintan's order is touched.
- **If-Match (ruling 1).** Fintan's documents are merged data, and its caller conditions
  (`if_seq_no`, `op_type=create`) are already decided. Elasticsearch has no If-Match, so
  nothing changes.

### 8c. Rounds twelve to eighteen: what changes here

Fintan answered "no objection" to rounds one to eighteen. Questions now go to Dannan
(`uds:/tmp/cc-socks/23978.sock`), never to Tom. These rulings settle or change the
sections above:

- **R13.1 takes option A.** The administrators and the authenticator are cluster data
  from founding, and a node's own setting is afterwards a logged break-glass. A node with
  nothing configured grants nothing, so the loopback grant ends
  (`server/settings.cpp:136-140`, `server/access.h:57`). A lone node with no authenticator
  then needs a seeded local sign-in method to be usable at all; that is work owed.
- **R12.2 and R16.3 on index names.** Indexes are named things founded apart. A yielding
  cluster's index of the same name is kept whole under a marked name, which settles
  section 4's open point. Two sides of one split still share an index.
- **R12.3, identity beneath the name.** An index's identity is the founding identity of
  the cluster plus its name, and its data is keyed by that identity. A client that last saw
  the yielder's index is refused at the old name, with a reason naming the marked name.
- **R14.3, numbers.** `_seq_no` reaches the client in the reply. When cut off, it comes
  from a block owned by the node's local term (section 3), and the fold numbers it again
  in the owner's order.
- **R17.2, every space names its kind.** fintand today opens both spaces with defaults
  (`tools/fintand.cpp:213`), and an unnamed space becomes decided at founding. Fintan must
  name `fintand.documents` and `fintand.indexes` as merged with their merge rule, and keep
  caller conditions (question 2) in a decided space.
- **R18, ending a whole space is decided.** `DELETE /{index}` is decided and refused by
  name when cut off. Its incarnation count is the count R18 asks for, and a later write
  for the old incarnation is late data (8a). Deleting documents stays merged.
- **R13.3, late data never dropped by age.** Section 8a's "dropped and reported" becomes
  "held until Fintan answers each item, then an operator past a set time".
- **R20.1, kinds (stated to LDC).**
  - An index is a storage space: it is identified by cluster, domain and name, with R18's
    incarnation count.
  - A role gets a random identity when it is created, kept even on a cut-off node; its name
    is an attribute, and a retry carries the same identity. The stored key
    `_security/role/{name}` becomes keyed by that identity, which is work owed.
  - A document's `_id` is the thing itself, and it merges as one, as ordinary merged data.
- **R22, an outside protocol's optional condition.** Elasticsearch's API is such a
  protocol, so `if_seq_no` with `if_primary_term`, `op_type=create` (and `_create`, and the
  `_bulk` action `create`) and `version_type=external` are decided against what a majority
  has seen. Their promise is "held as far as a majority had seen", and a cut-off node
  refuses each one by name. Plain index and delete stay merged. `PUT` and `DELETE
  /{index}` fall under R16.3 and R18 instead.
- **R24, clusters do not merge (Fintan: no objection, no need).**
  - A node joins only if it is new or was once of this cluster. With peers configured, a
    node never founds a cluster of its own; with none, it founds a cluster of one.
  - These parts of the design are dropped:
    - indexes and roles founded apart and kept under a marked name from a yielding
      cluster (sections 4 and 5);
    - the staying side's authenticator;
    - the R12.3 refusals against a yielder.
  - These parts stay:
    - the fold of term chains for cut-off members and fork sides;
    - late data;
    - decided calls refused by name when cut off;
    - marked names between cut-off members or fork sides.
  - Moving data between clusters is Fintan's own export and import: reindex from a
    remote, or a snapshot and restore, as in Elasticsearch. That is work owed.
- **R25 and R26 (Fintan: no objection to each).**
  - Voting stays per set.
  - There are no forks: a forced minority is a new founding. A returning former member's
    writes are folded as late data, and its decided values come as both values with its
    member id, which Fintan reports.
  - A node founds only by an explicit act. Fintan owes a `fintand found` command that
    hands off to Dannan's act, and a test harness that founds explicitly; a lone fintand
    used to found implicitly.
  - Fintan holds no retire; were it ever to, it would name both of its spaces.
  - A space's bytes carry no cluster identity, which changes nothing for Fintan.
- **R27 (Fintan: no objection to each).**
  - 27.2 replaces section 7's "a waiting node may write as a cluster of one". A
    never-founded node with no store answers every call with a 503
    `cluster_block_exception`. An upgraded node waiting for found-over serves merged
    reads and writes from its stores, and refuses decided calls as `not_founded`.
  - Dannan's addendum: a waiting node with old stores serves alone, exchanging nothing,
    with no leases. Fintan writes there as a cut-off node does (section 3) and folds at
    the found-over. This needs both spaces named merged (R17.2); an unnamed space would
    refuse every write.
  - Dannan, confirmed by Dagda: the rule that the new build names at its first open on a
    waiting node is recorded there, and the found-over uses it without asking again.
    fintand opens both spaces at start, so both are always recorded before the act. A
    store written by the new build cannot be read by the old build, so the upgrade notes
    must say so.
  - 27.1: a returning member's reference to a collected segment is late data, and Fintan
    rebuilds that shard from the documents. A collected source is "named, and gone".
- **Draft 4d: Fintan has no objection.**
  - A caller condition whose offer was dropped is answered "not known". Fintan returns
    that as an error saying the outcome is unknown.
  - A read made under an unfinished offer is served as a `behind` read.
  - `directory_recovering` at start: fintand waits and retries the open of its spaces.
  - A stamp floor marked not proven is reported with the fold's result.
- **Draft 4c and R28: Fintan has no objection.**
  - `fintand found` seeds the administrators and the sign-in method right after
    Dannan's act.
  - `lease_wait`: Fintan writes under a local term, as a node without the lease does.
    Decided calls answer a 503 that the client may retry, with the time left.
  - `change_pending` and `directory_recovering` each answer a 503 that the client may
    retry, naming the reason.
- **Dannan's draft 4b (dannan/build/cluster-design-draft4b-2026-12-26.md): Fintan has
  no objection.**
  - Section 5 now gives a block of numbers owned by this node alone. A cut-off or
    waiting node takes `_seq_no` from it, and a number once given never changes. The
    fold's winner is a new write with a new number, which replaces "numbers it again"
    above (R14.3: a number's printed form is fixed).
  - `change_pending` maps to a 503 that the client may retry. `member` gives its cause,
    which tells Fintan when to seed the administrators.
  - On a waiting node, writes to the administrators stay local and never cross the join
    (item 26).
  - Item 29 drops the lease-term figure; Fintan's owner lease needs no cap.
  - Item 27 reads the name rulings as applying between cut-off members. An explicit
    `PUT /{index}` is decided, so it cannot be claimed twice. An index that a write
    creates on both sides is one index (R20.1, the name is the thing), so Fintan has no
    marked names.
- **Dannan's draft 3 (2026-12-26-cluster-design.md), Fintan's review.**
  - The design holds for Fintan, with one gap: section 5 gives no call to take a number
    block owned by one node or line (R14), which a cut-off `_seq_no` needs. This was
    reported to LDC.
  - The administrators and the sign-in method are Fintan's own decided data, seeded at
    the `member` event after founding. A strict read tells a first seeding from a rejoin,
    and a create-if-absent keeps two seeds from both landing.
  - An index's end and its count live in Fintan's decided space, never as Dannan's
    `space_ended`, because clients drop indexes at data-path pace.
  - The owner lease term stays under `dead_after` minus F, with F read from the list.
- **R19.** Fintan has no version that an outside protocol forces on every call, so nothing
  changes.
- **R16.1, cleanup needs every member.** Merged-out segments are freed only then; nothing
  for Fintan to build.

### 9. Compaction

Compaction (design 9.1, waiting for Dagda 0.9.0) stays a decided act of the owner under a
majority. It adds one condition: it removes nothing of a chain that has not been folded.
Its seen-delete horizon is Dagda's per-writer record (round four), not a time window.

## What is still held, and why

Only the field-type conflict in 4, per index. A merge never waits on Fintan's own decided
data, because none of it is left once this design is built: the UUID comes from Dannan or
has a fixed rule, index data merges or is rebuilt, and documents fold.

## Questions for Tom (through LDC, once the model settles)

1. Plain `index` (`PUT /{index}/_doc/{id}`, `POST /{index}/_doc`), `delete` and the
   `_bulk` actions `index` and `delete`: merged, written under a local term when the owner
   is unreachable? (Recommended: yes. They carry no condition.)
2. Settled by round eight ("every condition is decided"): `op_type=create` and `_create`,
   the `_bulk` action `create`, `if_seq_no` with `if_primary_term`, `version_type=external`
   and `PUT /{index}` are decided. They need a majority and fail at once without one.
   This hinges on Tom's open ruling on held state. Today the index's owner checks these
   conditions against what it holds, under its lease, in the merged space
   `fintand.documents` (`server/document_store.cpp:185-191`). If an owner's check on its
   own state, under a decided lease, is not a condition, that stands: a decided lease plus
   one owner is enough. If it is a condition, the state table's B1 rules out a merged
   space. A conditional write must then commit through a decided space: the owner records
   the id's current `_seq_no` there, and the document stays in the merged space.
3. `_update` without `if_seq_no`: Elasticsearch reads, changes and writes it, retrying on
   a conflict, with no condition from the caller. Merged, as a whole-document write that
   wins by the later-write rule? Or decided, because it rests on the state it read?
   (Recommended: merged. The caller set no condition.)
3a. Index drop and mapping changes: merged as in 4, with only the field-type clash held?
   (Recommended: yes.)
4. Roles: the later write wins, as round seven rules, or a loss of permission wins?
   (Recommended: the later write, with every differing role reported.)
5. The cluster UUID: from Dannan's founding identity, or a fixed rule on Fintan's own?
   (Recommended: Dannan's, if Dannan carries one.)
6. Writes while the owner is reachable: forward to it, as now, or always write locally and
   fold continuously, saving the hop (rule 4) at the cost of Elasticsearch's single order?
   (Recommended: forward. Fold only after a cut.)
7. `refresh=wait_for` on a local term: reports what it reached and is never a failure, as
   round three says of a spread?
   (Recommended: yes.)

## Asked of others

- **Dagda:** a register's (stamp, node), or the stamp a commit took; whether a register space
  opens on an unfounded node; the per-writer delete horizon's interface; an object read
  whose answer tells "gone" (collected, named and gone) from "out of reach"
  (`copies_unreachable`), which 8b's "source gone" depends on.
- **Dannan:** a cluster identity in the agreed list; node-state events (waiting, joining,
  yielding) that fintand can wait on.
