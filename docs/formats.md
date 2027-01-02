# Fintan's stored formats

What Fintan keeps in the store, and how each kind of bytes is laid out. The byte layout of
each format is written beside its code, in the header named, and that is the reference;
this page is the map. Every file with a format number is format 3, the one format, changed in
place until a release fixes it. Fintan 0.1.0 wrote format 1 (and a segment format 2 when it
needed one). This release does not read those files. It refuses each one, naming the kind of
file, its format and that release ("segment of format 1, written by Fintan 0.1.0, is not read
by this release; rebuild the index from its source"), and leaves the files byte for byte as
they were, so the host rebuilds such an index from its source. Any other format number is
refused as not known.

## What lives where

| Thing | Kept as | Key or id | Format | Header |
|---|---|---|---|---|
| An index's record | a register | `/index/{name}` | "FNTR" | `fintan/index/record.h` |
| A name's count | a register | `/incarnation/{name}` | the last incarnation given the name | `fintan/index/indexes.h` |
| A shard's manifest | a register per writer | `{name}/{shard}/{epoch}/{holder}` | "FNTM" | `fintan/index/manifest.h` |
| A segment | one object, or chunk objects past the store's bound | SHA-256 of its bytes (Dagda) | "FNTS" | `fintan/segment/segment.h` |
| A segment's deleted documents | an object | SHA-256 of its bytes (Dagda) | "FNTD" | `fintan/index/manifest.h` |
| A schema | inside the record | | "FNTS" (its own format) | `fintan/schema/codec.h` |
| fintand's cluster UUID | a register | `/cluster` | 22 base64url characters | `server/cluster_uuid.h` |

Every index of a host is in one register space the host names. A record's key starts with
`/`, which no index name does, so no manifest key is ever a record's. In a manifest's key
the epoch is twenty decimal digits, so keys list in epoch order, and the holder is
lowercase hex. A manifest register's `refs` name the objects it uses, so Dagda's collector
frees a segment once no manifest names it; Fintan tracks nothing itself.

fintand keeps one register of its own in the index space, `/cluster`: the cluster's UUID,
made once by the first node under the owners' lease `_cluster` and read by every node.
Its key starts with `/` and names no index's record or name's count.

## Common ground

- Little-endian throughout; integers as LEB128 varints unless a fixed width is named
  (`u8`, `u16`, `u32`, `u64`); signed values zigzag-encoded; byte strings as a varint
  length then the bytes (`fintan/segment/encoding.h`).
- Each format starts with its four-byte magic and a `u16` format number, and ends with a
  CRC-32C of every byte before it. The CRC is checked before anything is answered, and
  every field is read through a bounded reader, so bytes not of the format throw
  `segment::FormatError` rather than being trusted.
- Fuzz targets cover the decoders of the segment, the manifest (with the bitmap), the
  record and the schema (`fintan/fuzz/`).

## The record, "FNTR"

The index's incarnation (which creation of the name it is), as a fixed `u64` straight after
the format number; then its schema (the schema's own
sealed bytes), the next shard number, its shards, and the splits being built. Each shard is a
number and an inclusive range of a 64-bit hash of the document id, the ranges covering
every hash once, in order. The hash is fixed, as it decides where every document lives:
FNV-1a 64 over the id's bytes, then SplitMix64's finaliser. Shard numbers are never reused
within a record, so a split's children never meet their parent's registers. A split names
its parent and its two children, the lower half first. The record changes only under the
index's lease, `fintan/{name}`.

The name's count, `/incarnation/{name}`, holds the last incarnation given the name, in
decimal. Each create takes the one after it and writes the count in the record's own commit,
and a drop removes the record and leaves the count. So a writer of the earlier index knows the
new one is not its own, whatever state the earlier record was in: a drop does not read the
record, and one damaged or of a later format is dropped and counted on all the same. 0.1.0 kept
the number in a tombstone, `/dropped/{name}`, removed at each create; this release does not
read it, and a 0.1.0 writer refuses a format 3 record, so it cannot take a new index for its
own.

## The manifest, "FNTM"

What a shard's writer has committed: its lease (holder, epoch, claim time), the schema
version, the generation (from 1, raised at every commit), the host's cursor, and the live
segments, each with its object ids (one, or the chunks in order), its delete bitmap's id
(empty when none is deleted), its bytes, its documents, those deleted, and per field its
document count and total length, which are the BM25 statistics summed across segments. Of
a shard's manifests, the one that stands is the one whose lease stands over every other's
in Dagda's lease order: the higher epoch, then the earlier claim, then the lower holder.

## The delete bitmap, "FNTD"

A segment's deleted documents: the segment's document count, then one bit per document,
eight to a byte, document 0 in the lowest bit, unused bits zero. Replaced, not changed: a
new bitmap is a new object.

## The segment, "FNTS"

A header (magic, format, the schema version written under), sections, a directory of the
sections (kind, offset, length), and a footer (the directory's offset, the CRC, and the
magic again). Seven sections, each present once, in order, tiling the bytes:

1. **fields**: each field's name, type and flags (stored, folded, and a token
   length other than 255), stemming, edge n-grams and that token length, so a segment reads
   without its schema;
2. **documents**: ids in byte order, prefix-compressed, with their versions; a document's
   number is its place, so number order is id order;
3. **norms**: per text and keyword field, each document's value count and length (exact
   counts, not Lucene's one-byte approximation, so scores match the reference index);
4. **columns**: per number, long, unsigned long, time and keyword field, each document's
   values ascending (keywords as per-segment ordinals), for sorting, ranges and aggregations.
   A number's values are f64. A long's and a time's are the first value zigzag-encoded, then
   each step to the next as a varint; an unsigned long's the first as a varint, then the
   steps, in its order;
5. **stored**: each document's stored values;
6. **terms**: per text, keyword and wildcard field, its terms in byte order, in prefix-compressed blocks, each with
   its document frequency and its postings' length; the sparse index of each block's first
   term is built at open, which walks every byte once to check it;
7. **postings**: per term, its documents (delta-encoded), frequencies, then for text
   fields positions, and for stored text fields each position's value number and byte
   offsets, for highlighting.

A long field is type 5 and an unsigned long type 6; a reader that does not know them refuses the
segment as having a field of an unknown type.

A wildcard field (type 4) keeps no norms or columns. Its values are stored, always, and
its terms are each value's distinct trigrams, three bytes each with ASCII letters folded
to lower case, plus the empty term, which every document holding the field has; each
posting has frequency 1 and no positions. A search finds candidates by the trigrams and
checks each candidate's stored values. A reader that does not know type 4 refuses the
segment as having a field of an unknown type, so an older node fails visibly instead of
answering short.

A segment past the store's largest object (Dagda: the extent size, 16 MiB) is stored as
objects of at most that size, in order, and its manifest entry names them all, so the
register's refs keep every chunk alive. Positions follow the reference index: each value of
a field starts 100 past the last position of the one before.

Terms hold to `analysis::kMaxTermBytes` (32,766 bytes), and a field's token length other
than the default is its flag 8 with its varint. A segment of a format this release does not
read is refused, and a search needing it fails visibly instead of answering short.

## The schema

Kept inside the record: the schema version and its fields, each with name, type, stored,
folding, stemming, edge n-grams and, under flag 16 and only when not 255, a text field's
token length, sealed by its own CRC. It shares the magic "FNTS" with
the segment; its bytes never stand alone in the store, so the two are never confused.
