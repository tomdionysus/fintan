# Law 2's reserved shares: a plan for Tom (draft, 2026-12-25)

Law 2 (d3ea15c) says background work and the loader each keep a reserved share, never zero,
take all of an idle node, and grow with their backlog to a bound. Nothing of it is built.
This is the plan, for Tom through LDC, before any code.

## What Fintan does today

1. **One worker, first come first served.** `server::Worker` runs every call to the library
   on one thread in the order posted: client requests and the tick (every `index.tick_ms`)
   share one FIFO. A tick is one job: every writer's pulls, flushes, merges and splits.
   There is no work class and no gate.
2. **Merges starve under steady writes.** `ShardWriter::merge_due` is false whenever a flush
   is due ("merges stay behind writes"). Under a steady write stream a flush is always due,
   so merges never run and segments pile up past their bound. This breaks law 2 now, before
   any share exists.
3. **The merge budget is a fixed cap.** `MergePolicy::bytes_per_second` (8 MiB/s) caps merges
   even on an idle node, and does not rise with the backlog.
4. **A merge holds the worker.** One merge reads and writes up to `max_bytes` (256 MiB) on the
   worker, and every client waits behind it. That breaks law 2 the other way round.
5. **The loader** (pull and flush) is bounded by `pulls` per tick, not by a share.

## The proposal

A. **Classes, from Dannan.** Answering a request is client (foreground) work; pull and flush
   are loader work; merges, splits, compaction, manifest removal, change-log trim and cache
   warming are background (speculative) work. These are Dannan's `WorkClass`, as the laws say.

B. **Pacing by Dannan's `ClassGate`.** It is in the Dannan version Fintan pins (0.14.2): a
   duty cycle by weight against the work above, never zero, unpaced when nothing contends.
   An idle node therefore gives background work all of it. One gate for the loader and one
   for background work, each with its weights as documented settings, for example
   `scheduling.loader.share` and `scheduling.background.share`. Zero is refused when the
   settings are read.

C. **Rising with the backlog.** The backlog is measured for each kind of work: segments past
   their tier bound, shards past their size bound awaiting a split, the deleted share past
   `deleted_percent`, manifests of lower epochs, and change-log entries every index has
   committed past. The background weight rises with it from the setting to a bound
   (`scheduling.background.share_max`). `DutyShare`'s weights are fixed at construction, so
   either Dannan takes a backlog input, or Fintan builds a new gate each time the weight
   steps. Recommended: ask Dannan (through LDC) for the input, so that Dagda and Fintan share
   one form. Dagda's "background share" work in hand may already be that form.

D. **Merges off the worker, commits on it.** A merge's inputs are immutable segments and its
   output a new object, so the merge itself is pure. It runs on a Dannan `WorkerPool` of the
   background class, paced by the gate. Only the manifest commit, which is short, runs on the
   worker. The same holds for a split's copying. That fixes item 4, and the `merge_due` rule
   in item 2 goes: a merge waits on its share, not on the flush.

E. **The worker keeps its order but yields.** Client jobs go first. The tick's loader and
   background parts become separate jobs, each a slice long, which ask their gate before they
   start and yield between pieces of work.

F. **Tests, from the law, each red first.** On fake time, for each kind of work: under
   sustained client load it still progresses at no less than its share; on an idle node it
   takes everything; its share rises as its backlog grows and stops at the bound; and a zero
   share is refused. One more test: while a merge runs, a client's answer does not wait for it.

## Answers (2026-12-25, relayed by LDC from rulings already given)

1. **Dannan 0.16.0's shares (g5).** Not Fintan's own stepped weights, and not Dagda's work in
   hand (Dagda's own use of the same thing). `Context::shares()` gives one Demand per class,
   "fintan/merge" and "fintan/loader". Fintan raises each from its measured backlog; the share
   in force is clamped to [floor, bound], and `ClassGate`'s weights follow it. Planned on the
   0.16.0 repin; the build-ahead branch already sits on Dannan develop.
2. **LDC's ruling.** Merges and split copies run on a background-class `WorkerPool`; only the
   manifest commit runs on the worker. The `merge_due` rule goes.
3. **Tom's defaults, already given.** Background work gets 10%, rising to about 50% with its
   backlog; the loader gets 10% of its own, with its own bound. On 0.16.0 these are Dannan's
   `ShareConfig` defaults, and Fintan adds no figures of its own.

**Now, on develop, without waiting for 0.16.0:** defects 2 and 4 break law 2 today. Fix them
red first: merges make progress under sustained writes, and a client never waits on a merge.
Use the node's pool (`Context::workers()`, speculative class) and the 0.14.2 `ClassGate`.

The steps:
- A library port `index::Background` runs a merge's work (fetch the inputs, merge, put the
  output) off the caller's thread. Objects are immutable and the Dagda adapter keeps no state,
  so the `Objects` port is declared callable from the background beside its caller. The server
  adapter submits to the node's pool at the speculative class, and its `stop()` waits for the
  jobs under way before the root lets the store go. The test fake holds jobs until told to run
  them; an inline fake runs them at once.
- `ShardWriter::merge` starts a job when the policy chooses segments, and commits it at a
  later tick on the worker. Inputs are found by their object keys, since a flush may have
  dropped or moved them. A document deleted or replaced while the merge ran is marked deleted
  in the output, through `_where`. A changed schema, a lease lost or an input gone discards
  the result.
- `merge_due` no longer refuses while a flush is due, and the tick flushes and then merges.
- The fixed `bytes_per_second` budget stays until the 0.16.0 shares replace it. It still caps
  an idle node, which law 2 forbids, so it is recorded as owed.

## Questions for Tom (answered above)

1. Should the backlog input go into Dannan's gate (recommended), or should Fintan step its
   own weights?
2. Should merges and split copies run off the worker on a pool, with commits on the worker
   (recommended)? Or should merges stay on the worker, cut into slices?
3. The defaults: take Dagda's weights for the loader and background classes once they are
   set, or does Tom set Fintan's own?
