//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/index/shard.h"

#include <algorithm>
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
  if (!bytes) throw segment::FormatError("the manifest names object " + id + ", which the store does not hold");
  return std::move(*bytes);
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

void check_id(std::string_view id) {
  if (id.empty() || id.size() > schema::kMaxDocumentId) throw std::invalid_argument("a document id of " + std::to_string(id.size()) + " bytes");
}

}  // namespace

ShardWriter::ShardWriter(store::Objects& objects, store::Registers& registers, store::Leases& leases, std::string lease_name, WriterLease lease,
                         schema::Schema schema, ShardName name, FlushBounds bounds)
    : _objects(objects),
      _registers(registers),
      _leases(leases),
      _lease_name(std::move(lease_name)),
      _schema(std::move(schema)),
      _name(std::move(name)),
      _bounds(bounds) {
  if (lease.holder.empty()) throw std::invalid_argument("a writer lease with no holder");
  const Found found = find(_registers, _name);
  if (found.standing) {
    const Manifest& over = found.manifests[*found.standing];
    if (stands_over(over.lease, lease)) throw LostLease("a manifest under a later lease stands over this writer's");
    if (over.schema_version != _schema.version())
      throw std::invalid_argument("the shard's manifest is of schema version " + std::to_string(over.schema_version) + ", not " +
                                  std::to_string(_schema.version()));
    _manifest = over;
  }
  _manifest.lease = std::move(lease);
  _manifest.schema_version = _schema.version();
  for (std::size_t s = 0; s < _manifest.segments.size(); ++s) {
    const auto& entry = _manifest.segments[s];
    const auto segment = segment::Segment::open(fetch(_objects, entry.object));
    auto deleted = deletes_of(_objects, entry);
    if (segment.size() != entry.documents) throw segment::FormatError("segment " + entry.object + " holds another number of documents than its manifest says");
    for (std::uint32_t d = 0; d < segment.size(); ++d) {
      if (deleted[d]) continue;
      _where.insert_or_assign(segment.id(d), std::pair{s, d});
      _versions.insert_or_assign(segment.id(d), segment.version(d));
    }
    _deleted.push_back(std::move(deleted));
  }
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
    SegmentEntry entry;
    entry.object = _objects.put(bytes);
    added = segment::Segment::open(std::move(bytes));
    entry.documents = static_cast<std::uint32_t>(added->size());
    for (const auto& field : _schema.fields()) {
      const auto number = added->field_number(field.name);
      const bool scored = field.type == schema::FieldType::kText || field.type == schema::FieldType::kKeyword;
      entry.fields.push_back(number && scored ? added->statistics(*number) : segment::FieldStatistics{});
    }
    next.segments.push_back(std::move(entry));
    deleted.emplace_back(added->size());
  }

  const auto key = register_key(_name.index, _name.shard, next.lease);
  std::vector<store::RegisterOp> ops{store::RegisterOp::put(key, encode(next), refs(next))};
  const Found found = find(_registers, _name);
  for (std::size_t m = 0; m < found.keys.size(); ++m) {
    if (stands_over(found.manifests[m].lease, next.lease)) throw LostLease("a manifest under a later lease stands over this writer's");
    if (found.keys[m] != key) ops.push_back(store::RegisterOp::remove(found.keys[m]));
  }
  if (!_leases.stands(_lease_name, next.lease)) throw LostLease("the writer's lease no longer stands");
  _registers.commit(std::move(ops));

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

ShardReader::ShardReader(store::Objects& objects, store::Registers& registers, ShardName name)
    : _objects(objects), _registers(registers), _name(std::move(name)) {}

void ShardReader::refresh() {
  const Found found = find(_registers, _name);
  Manifest manifest = found.standing ? found.manifests[*found.standing] : Manifest{};
  std::map<std::string, std::shared_ptr<const segment::Segment>> segments;
  std::vector<std::vector<bool>> deleted;
  for (const auto& entry : manifest.segments) {
    auto& held = segments[entry.object];
    if (const auto at = _segments.find(entry.object); at != _segments.end()) {
      held = at->second;
    } else if (!held) {
      held = std::make_shared<const segment::Segment>(segment::Segment::open(fetch(_objects, entry.object)));
      if (held->size() != entry.documents) throw segment::FormatError("segment " + entry.object + " holds another number of documents than its manifest says");
    }
    deleted.push_back(deletes_of(_objects, entry));
  }
  _manifest = std::move(manifest);
  _segments = std::move(segments);
  _deleted = std::move(deleted);
}

query::Results ShardReader::search(const query::Request& request) const {
  std::vector<segment::Part> parts;
  for (std::size_t s = 0; s < _manifest.segments.size(); ++s) parts.push_back({*_segments.at(_manifest.segments[s].object), _deleted[s]});
  return segment::search(parts, request);
}

const std::string& ShardReader::cursor() const { return _manifest.cursor; }

std::uint64_t ShardReader::generation() const { return _manifest.generation; }

}  // namespace fintan::index
