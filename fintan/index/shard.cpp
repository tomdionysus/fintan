//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/index/shard.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <map>
#include <utility>

#include "fintan/segment/encoding.h"
#include "fintan/segment/searcher.h"

namespace fintan::index {

namespace {

// The shard's manifests as this node holds them, and the one that stands.
struct Found {
  std::vector<std::string> keys;
  std::vector<Manifest> manifests;
  std::optional<std::size_t> standing;
};

Found find(store::Registers& registers, const ShardName& name) {
  Found found;
  for (auto& [key, value] : registers.list(shard_prefix(name.index, name.shard))) {
    found.keys.push_back(std::move(key));
    found.manifests.push_back(decode(value));
  }
  found.standing = standing(found.manifests);
  return found;
}

std::string fetch(store::Objects& objects, const std::string& id) {
  auto bytes = objects.get(id);
  if (!bytes) throw MissingObject("the manifest names object " + id + ", which the store does not return");
  return std::move(*bytes);
}

// A segment's bytes, put as objects of at most the store's bound, in order.
std::vector<std::string> put_segment(store::Objects& objects, std::string_view bytes) {
  const std::size_t bound = objects.max_bytes();
  if (bound == 0) throw std::invalid_argument("a store whose objects hold no bytes");
  if (bytes.size() / bound >= kMaxSegmentObjects) throw std::invalid_argument("a segment of more objects than a manifest names");
  std::vector<std::string> ids;
  std::size_t at = 0;
  do {
    ids.push_back(objects.put(bytes.substr(at, bound)));
    at += bound;
  } while (at < bytes.size());
  return ids;
}

// The bytes of the segment the entry names, its objects together.
std::string fetch_segment(store::Objects& objects, const SegmentEntry& entry) {
  std::string bytes;
  for (const auto& id : entry.objects) bytes += fetch(objects, id);
  if (bytes.size() != entry.bytes) throw segment::FormatError("segment " + entry.objects.front() + " holds another number of bytes than its manifest says");
  return bytes;
}

// What the reader holds a segment by: its object ids, each with its length.
std::string key_of(const SegmentEntry& entry) {
  std::string key;
  for (const auto& id : entry.objects) key += std::to_string(id.size()) + ":" + id;
  return key;
}

std::vector<bool> deletes_of(store::Objects& objects, const SegmentEntry& entry) {
  if (entry.deletes.empty()) return std::vector<bool>(entry.documents);
  return decode_deletes(fetch(objects, entry.deletes), entry.documents);
}

// A pending document's bytes, as near as the flush bound needs.
std::size_t weight(const schema::Document& document) {
  std::size_t bytes = document.id.size() + 16;
  for (const auto& [name, value] : document.values) {
    bytes += name.size() + 8;
    if (const auto* text = std::get_if<std::string>(&value)) bytes += text->size();
  }
  return bytes;
}

// A new segment's manifest entry: none of its documents deleted.
SegmentEntry entry_of(const segment::Segment& added, std::vector<std::string> objects, std::size_t bytes, const schema::Schema& schema) {
  SegmentEntry entry;
  entry.objects = std::move(objects);
  entry.bytes = bytes;
  entry.documents = static_cast<std::uint32_t>(added.size());
  for (const auto& field : schema.fields()) {
    const auto number = added.field_number(field.name);
    const bool scored = field.type == schema::FieldType::kText || field.type == schema::FieldType::kKeyword;
    entry.fields.push_back(number && scored ? added.statistics(*number) : segment::FieldStatistics{});
  }
  return entry;
}

std::uint64_t live_bytes(const SegmentEntry& entry) {
  if (entry.documents == 0) return 0;
  const auto live = entry.documents - entry.deleted;
  // bytes * live / documents, without passing 64 bits.
  return entry.bytes / entry.documents * live + entry.bytes % entry.documents * live / entry.documents;
}

void check_id(std::string_view id) {
  if (id.empty() || id.size() > schema::kMaxDocumentId) throw std::invalid_argument("a document id of " + std::to_string(id.size()) + " bytes");
}

}  // namespace

ShardWriter::ShardWriter(store::Objects& objects, store::Registers& registers, store::Leases& leases, Background& background, std::string lease_name,
                         WriterLease lease, schema::Schema schema, ShardName name, FlushBounds bounds, MergePolicy policy, Opening opening)
    : _objects(objects),
      _registers(registers),
      _leases(leases),
      _background(background),
      _lease_name(std::move(lease_name)),
      _schema(std::move(schema)),
      _name(std::move(name)),
      _bounds(bounds),
      _policy(policy) {
  if (lease.holder.empty()) throw std::invalid_argument("a writer lease with no holder");
  const Found found = find(_registers, _name);
  if (found.standing) {
    const Manifest& over = found.manifests[*found.standing];
    if (stands_over(over.lease, lease)) throw LostLease("a manifest under a later lease stands over this writer's");
    if (over.schema_version > _schema.version())  // an earlier one's segments lack only the later fields
      throw std::invalid_argument("the shard's manifest is of schema version " + std::to_string(over.schema_version) + ", later than " +
                                  std::to_string(_schema.version()));
    _manifest = over;
    if (opening == Opening::afresh) {
      _manifest.segments.clear();
      _manifest.cursor.clear();
    }
  }
  _manifest.lease = std::move(lease);
  _manifest.schema_version = _schema.version();
  for (std::size_t s = 0; s < _manifest.segments.size(); ++s) {
    const auto& entry = _manifest.segments[s];
    const auto segment = segment::Segment::open(fetch_segment(_objects, entry));
    auto deleted = deletes_of(_objects, entry);
    if (segment.size() != entry.documents)
      throw segment::FormatError("segment " + entry.objects.front() + " holds another number of documents than its manifest says");
    for (std::uint32_t d = 0; d < segment.size(); ++d) {
      if (deleted[d]) continue;
      _where.insert_or_assign(segment.id(d), std::pair{s, d});
      _versions.insert_or_assign(segment.id(d), segment.version(d));
    }
    _deleted.push_back(std::move(deleted));
  }
}

void ShardWriter::evolve(schema::Schema later) {
  if (later.version() < _schema.version())
    throw std::invalid_argument("schema version " + std::to_string(later.version()) + " is earlier than the writer's, " + std::to_string(_schema.version()));
  const auto next = _schema.evolve(later.fields());  // throws for a field changed or missing
  if (next.fields() != later.fields() || (later.version() == _schema.version() && next.version() != _schema.version()))
    throw std::invalid_argument("schema version " + std::to_string(later.version()) + " does not follow the writer's, " + std::to_string(_schema.version()));
  _schema = std::move(later);
  _manifest.schema_version = _schema.version();
}

bool ShardWriter::put(const schema::Document& document, std::int64_t now_ms) {
  schema::validate(document, _schema);
  const auto held = _versions.find(document.id);
  if (held != _versions.end() && document.version < held->second) return false;
  _versions.insert_or_assign(document.id, document.version);
  auto& slot = _pending[document.id];
  if (slot) _pending_bytes -= weight(*slot);
  slot = document;
  _pending_bytes += weight(document);
  if (!_first_pending_ms) _first_pending_ms = now_ms;
  return true;
}

bool ShardWriter::remove(std::string_view id, std::uint64_t version, std::int64_t now_ms) {
  check_id(id);
  const auto held = _versions.find(id);
  if (held != _versions.end() && version < held->second) return false;
  _versions.insert_or_assign(std::string(id), version);
  auto [slot, added] = _pending.try_emplace(std::string(id));
  if (!added && slot->second) _pending_bytes -= weight(*slot->second);
  if (added || slot->second) _pending_bytes += id.size() + 16;
  slot->second.reset();
  if (!_first_pending_ms) _first_pending_ms = now_ms;
  return true;
}

bool ShardWriter::due(std::int64_t now_ms) const {
  if (_pending.empty()) return false;
  return _pending.size() >= _bounds.documents || _pending_bytes >= _bounds.bytes || now_ms - *_first_pending_ms >= _bounds.age_ms;
}

std::size_t ShardWriter::pending() const { return _pending.size(); }

void ShardWriter::flush(std::string cursor) {
  if (cursor.size() > kMaxCursorBytes) throw std::invalid_argument("a cursor past " + std::to_string(kMaxCursorBytes) + " bytes");
  if (!_leases.stands(_lease_name, _manifest.lease)) throw LostLease("the writer's lease no longer stands");

  // Nothing below changes this writer until the commit has landed: a fault leaves it as it was, to flush again.
  Manifest next = _manifest;
  next.generation += 1;
  next.cursor = std::move(cursor);
  auto deleted = _deleted;
  std::vector<bool> changed(deleted.size());
  segment::SegmentWriter writer(_schema);
  for (const auto& [id, document] : _pending) {
    if (const auto at = _where.find(id); at != _where.end()) {
      deleted[at->second.first][at->second.second] = true;
      changed[at->second.first] = true;
    }
    if (document) writer.add(*document);
  }
  for (std::size_t s = 0; s < deleted.size(); ++s) {
    if (!changed[s]) continue;
    auto& entry = next.segments[s];
    entry.deleted = static_cast<std::uint32_t>(std::count(deleted[s].begin(), deleted[s].end(), true));
    entry.deletes = _objects.put(encode_deletes(deleted[s]));
  }
  // A segment none of whose documents is live leaves the manifest.
  std::vector<std::optional<std::size_t>> moved(deleted.size());
  {
    std::vector<SegmentEntry> kept;
    std::vector<std::vector<bool>> kept_deleted;
    for (std::size_t s = 0; s < deleted.size(); ++s) {
      if (next.segments[s].deleted == next.segments[s].documents) continue;
      moved[s] = kept.size();
      kept.push_back(std::move(next.segments[s]));
      kept_deleted.push_back(std::move(deleted[s]));
    }
    next.segments = std::move(kept);
    deleted = std::move(kept_deleted);
  }
  std::optional<segment::Segment> added;
  if (writer.size() > 0) {
    std::string bytes = writer.finish();
    const std::size_t size = bytes.size();
    auto objects = put_segment(_objects, bytes);
    added = segment::Segment::open(std::move(bytes));
    next.segments.push_back(entry_of(*added, std::move(objects), size, _schema));
    deleted.emplace_back(added->size());
  }
  commit(next);

  for (auto at = _where.begin(); at != _where.end();) {
    if (_pending.contains(at->first) || !moved[at->second.first]) {
      at = _where.erase(at);
    } else {
      at->second.first = *moved[at->second.first];
      ++at;
    }
  }
  if (added)
    for (std::uint32_t d = 0; d < added->size(); ++d) _where.insert_or_assign(added->id(d), std::pair{next.segments.size() - 1, d});
  _manifest = std::move(next);
  _deleted = std::move(deleted);
  _pending.clear();
  _pending_bytes = 0;
  _first_pending_ms.reset();
}

void ShardWriter::commit(const Manifest& next) {
  const auto key = register_key(_name.index, _name.shard, next.lease);
  std::vector<store::RegisterOp> ops{store::RegisterOp::put(key, encode(next), refs(next))};
  const Found found = find(_registers, _name);
  for (std::size_t m = 0; m < found.keys.size(); ++m) {
    if (stands_over(found.manifests[m].lease, next.lease)) throw LostLease("a manifest under a later lease stands over this writer's");
    if (found.keys[m] != key) ops.push_back(store::RegisterOp::remove(found.keys[m]));
  }
  if (!_leases.stands(_lease_name, next.lease)) throw LostLease("the writer's lease no longer stands");
  _registers.commit(std::move(ops));
}

std::vector<std::size_t> choose_merge(const std::vector<SegmentEntry>& segments, const MergePolicy& policy) {
  if (policy.segments_per_tier < 2 || policy.floor_bytes == 0 || policy.max_bytes == 0 || policy.bytes_per_second == 0)
    throw std::invalid_argument("a merge policy that cannot merge");
  // By tier, the segments that may be merged: (live bytes, place), smallest first.
  std::map<std::size_t, std::vector<std::pair<std::uint64_t, std::size_t>>> tiers;
  for (std::size_t s = 0; s < segments.size(); ++s) {
    const std::uint64_t live = live_bytes(segments[s]);
    if (live > policy.max_bytes) continue;
    std::size_t tier = 0;
    for (std::uint64_t bound = policy.floor_bytes; live / policy.segments_per_tier >= bound; bound *= policy.segments_per_tier) ++tier;
    tiers[tier].emplace_back(live, s);
  }
  for (auto& [tier, members] : tiers) {
    if (members.size() < policy.segments_per_tier) continue;
    std::sort(members.begin(), members.end());
    std::vector<std::size_t> chosen;
    std::uint64_t total = 0;
    for (const auto& [live, s] : members) {
      if (chosen.size() == policy.segments_per_tier || live > policy.max_bytes - total) break;
      total += live;
      chosen.push_back(s);
    }
    if (chosen.size() < 2) continue;
    std::sort(chosen.begin(), chosen.end());
    return chosen;
  }
  for (std::size_t s = 0; s < segments.size(); ++s) {
    const auto& entry = segments[s];
    if (entry.deleted > 0 && std::uint64_t{entry.deleted} * 100 >= std::uint64_t{policy.deleted_percent} * entry.documents &&
        live_bytes(entry) <= policy.max_bytes)
      return {s};
  }
  return {};
}

struct ShardWriter::Merging {
  Merging(std::vector<SegmentEntry> inputs, std::vector<std::vector<bool>> deleted, schema::Schema schema)
      : inputs(std::move(inputs)), deleted(std::move(deleted)), schema(std::move(schema)) {}

  // On the background: reads the inputs, merges them and writes the output, catching what that throws; the writer reads
  // the result once done is set.
  void run(store::Objects& objects) {
    try {
      std::vector<segment::Segment> segments;
      for (const auto& entry : inputs) segments.push_back(segment::Segment::open(fetch_segment(objects, entry)));
      std::vector<segment::MergeSource> sources;
      for (std::size_t i = 0; i < segments.size(); ++i) sources.push_back({&segments[i], deleted[i]});
      std::string bytes = segment::merge(schema, sources);
      const auto added = segment::Segment::open(bytes);
      for (std::uint32_t d = 0; d < added.size(); ++d) ids.push_back(added.id(d));
      if (added.size() > 0) output = entry_of(added, put_segment(objects, bytes), bytes.size(), schema);
    } catch (...) {
      failure = std::current_exception();
    }
    done.store(true, std::memory_order_release);
  }

  // What it read, fixed before it starts.
  const std::vector<SegmentEntry> inputs;
  const std::vector<std::vector<bool>> deleted;
  const schema::Schema schema;
  // What it made: written before done, read after it.
  std::optional<SegmentEntry> output;  // none when no document of the inputs was live
  std::vector<std::string> ids;        // the output's documents, in order
  std::exception_ptr failure;
  std::atomic<bool> done{false};
};

bool ShardWriter::merge_due(std::int64_t now_ms) const {
  if (_merging) return _merging->done.load(std::memory_order_acquire);
  if (_merge_after_ms && now_ms < *_merge_after_ms) return false;
  return !choose_merge(_manifest.segments, _policy).empty();
}

bool ShardWriter::merge(std::int64_t now_ms) {
  if (!merge_due(now_ms)) return false;
  if (!_merging) {
    const auto chosen = choose_merge(_manifest.segments, _policy);
    if (!_leases.stands(_lease_name, _manifest.lease)) throw LostLease("the writer's lease no longer stands");
    std::vector<SegmentEntry> inputs;
    std::vector<std::vector<bool>> deleted;
    for (const std::size_t s : chosen) {
      inputs.push_back(_manifest.segments[s]);
      deleted.push_back(_deleted[s]);
    }
    _merging = std::make_shared<Merging>(std::move(inputs), std::move(deleted), _schema);
    if (!_background.run([job = _merging, &objects = _objects] { job->run(objects); })) {
      _merging.reset();  // refused: asked again at the next call
      return false;
    }
    if (!_merging->done.load(std::memory_order_acquire)) return false;
  }
  const auto job = std::move(_merging);
  _merging.reset();
  return finish_merge(*job, now_ms);
}

bool ShardWriter::finish_merge(const Merging& job, std::int64_t now_ms) {
  if (job.failure) std::rethrow_exception(job.failure);
  std::uint64_t input_bytes = 0;
  for (const auto& entry : job.inputs) input_bytes += entry.bytes;
  const auto budget = now_ms + static_cast<std::int64_t>(input_bytes * 1000 / _policy.bytes_per_second);

  // The inputs where the manifest holds them now: a flush since may have moved them, or dropped one wholly deleted.
  std::vector<std::size_t> chosen;
  for (const auto& input : job.inputs) {
    const auto key = key_of(input);
    std::size_t s = 0;
    while (s < _manifest.segments.size() && key_of(_manifest.segments[s]) != key) ++s;
    if (s == _manifest.segments.size() || job.schema.version() != _schema.version()) {
      _merge_after_ms = budget;
      return false;
    }
    chosen.push_back(s);
  }
  std::sort(chosen.begin(), chosen.end());

  // As flush: nothing of this writer's changes until the commit has landed.
  Manifest next = _manifest;
  next.generation += 1;
  std::vector<std::vector<bool>> deleted;
  std::vector<std::optional<std::size_t>> moved(_manifest.segments.size());
  next.segments.clear();
  for (std::size_t s = 0; s < _manifest.segments.size(); ++s) {
    if (std::binary_search(chosen.begin(), chosen.end(), s)) continue;
    moved[s] = next.segments.size();
    next.segments.push_back(_manifest.segments[s]);
    deleted.push_back(_deleted[s]);
  }
  // An output document is live while the id's live copy is still in an input; one removed or put again since is not.
  std::vector<bool> gone(job.ids.size());
  for (std::size_t d = 0; d < job.ids.size(); ++d) {
    const auto at = _where.find(job.ids[d]);
    gone[d] = at == _where.end() || !std::binary_search(chosen.begin(), chosen.end(), at->second.first);
  }
  const auto deletions = static_cast<std::uint32_t>(std::count(gone.begin(), gone.end(), true));
  const bool added = job.output && deletions < job.output->documents;
  if (added) {
    auto entry = *job.output;
    entry.deleted = deletions;
    if (deletions > 0) entry.deletes = _objects.put(encode_deletes(gone));
    next.segments.push_back(std::move(entry));
    deleted.push_back(gone);
  }
  commit(next);

  for (auto at = _where.begin(); at != _where.end();) {
    if (!moved[at->second.first]) {
      at = _where.erase(at);
    } else {
      at->second.first = *moved[at->second.first];
      ++at;
    }
  }
  if (added)
    for (std::uint32_t d = 0; d < job.ids.size(); ++d)
      if (!gone[d]) _where.insert_or_assign(job.ids[d], std::pair{next.segments.size() - 1, d});
  _manifest = std::move(next);
  _deleted = std::move(deleted);
  _merge_after_ms = budget;
  return true;
}

ShardReader::ShardReader(store::Objects& objects, store::Registers& registers, ShardName name)
    : _objects(objects), _registers(registers), _name(std::move(name)) {}

void ShardReader::refresh() {
  const Found found = find(_registers, _name);
  Manifest manifest = found.standing ? found.manifests[*found.standing] : Manifest{};
  std::map<std::string, std::shared_ptr<const segment::Segment>> segments;
  std::vector<std::vector<bool>> deleted;
  for (const auto& entry : manifest.segments) {
    const auto key = key_of(entry);
    auto& held = segments[key];
    if (const auto at = _segments.find(key); at != _segments.end()) {
      held = at->second;
    } else if (!held) {
      held = std::make_shared<const segment::Segment>(segment::Segment::open(fetch_segment(_objects, entry)));
      if (held->size() != entry.documents)
        throw segment::FormatError("segment " + entry.objects.front() + " holds another number of documents than its manifest says");
    }
    deleted.push_back(deletes_of(_objects, entry));
  }
  _manifest = std::move(manifest);
  _segments = std::move(segments);
  _deleted = std::move(deleted);
}

query::Results ShardReader::search(const query::Request& request) const {
  std::vector<segment::Part> all;
  parts(all);
  return segment::search(all, request);
}

void ShardReader::parts(std::vector<segment::Part>& out) const {
  for (std::size_t s = 0; s < _manifest.segments.size(); ++s) out.push_back({*_segments.at(key_of(_manifest.segments[s])), _deleted[s]});
}

const std::string& ShardReader::cursor() const { return _manifest.cursor; }

std::uint64_t ShardReader::generation() const { return _manifest.generation; }

}  // namespace fintan::index
