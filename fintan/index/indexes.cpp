//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/index/indexes.h"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "fintan/segment/encoding.h"
#include "fintan/segment/searcher.h"
#include "fintan/unicode/utf8.h"

namespace fintan::index {

namespace {

constexpr std::string_view kRefused = "\\/*?\"<>|,#: ";

std::string record_key(std::string_view name) { return std::string(kRecordPrefix) + std::string(name); }

std::string tombstone_key(std::string_view name) { return std::string(kTombstonePrefix) + std::string(name); }

// The highest incarnation of the name dropped, in decimal.
std::uint64_t decode_tombstone(std::string_view bytes) {
  std::uint64_t incarnation = 0;
  const auto [end, error] = std::from_chars(bytes.data(), bytes.data() + bytes.size(), incarnation);
  if (error != std::errc{} || end != bytes.data() + bytes.size()) throw segment::FormatError("fintan::index tombstone: not an incarnation");
  return incarnation;
}

std::string index_lease(std::string_view name) { return "fintan/" + std::string(name); }

// Every register of the index's shards.
std::string shards_prefix(std::string_view name) { return std::string(name) + "/"; }

std::string lease_name(std::string_view name, std::uint32_t shard) { return "fintan/" + std::string(name) + "/" + std::to_string(shard); }

bool holds(const ShardRange& range, std::string_view id) {
  const auto hash = id_hash(id);
  return hash >= range.first && hash <= range.last;
}

}  // namespace

void check_index_name(std::string_view name) {
  const auto refuse = [&](const std::string& why) { throw std::invalid_argument("index name \"" + std::string(name) + "\": " + why); };
  if (name.empty() || name.size() > kMaxIndexName) refuse("a name is 1 to " + std::to_string(kMaxIndexName) + " bytes");
  if (name == "." || name == "..") refuse("a name is not . or ..");
  if (name[0] == '-' || name[0] == '_' || name[0] == '+') refuse("a name does not start with '-', '_' or '+'");
  for (const char c : name) {
    if (c >= 'A' && c <= 'Z') refuse("a name is lowercase");
    if (kRefused.find(c) != std::string_view::npos) refuse("a name holds none of \\ / * ? \" < > | , # : or a space");
  }
  if (unicode::encode_utf8(unicode::decode_utf8(name)) != name) refuse("a name is well-formed UTF-8");
}

Indexes::Indexes(store::Objects& objects, store::Registers& registers, store::Leases& leases, DocumentSource& source, IndexesBounds bounds)
    : _objects(objects), _registers(registers), _leases(leases), _source(source), _bounds(bounds) {
  if (_bounds.readers == 0) throw std::invalid_argument("an index service holding no readers");
  if (_bounds.batch == 0 || _bounds.pulls == 0) throw std::invalid_argument("an index service pulling no changes");
  choose_merge({}, _bounds.merge);  // refuses a policy no writer can follow
}

std::optional<std::string> Indexes::record(std::string_view name) {
  check_index_name(name);
  return _registers.read(record_key(name));
}

void Indexes::close(std::string_view name) {
  const auto found = _open.find(name);
  if (found == _open.end()) return;
  _recent.erase(found->second.recent);
  _open.erase(found);
}

bool Indexes::change_record(std::string_view name, const std::function<std::optional<std::vector<store::RegisterOp>>()>& change) {
  const auto lease_at = index_lease(name);
  const auto lease = _leases.acquire(lease_at);
  if (!lease) throw store::Unavailable("index \"" + std::string(name) + "\": another node is changing its record");
  try {
    auto ops = change();
    if (ops) {
      if (!_leases.stands(lease_at, *lease)) throw store::Unavailable("index \"" + std::string(name) + "\": its lease was lost");
      _registers.commit(std::move(*ops));
    }
    _leases.release(lease_at, *lease);
    return ops.has_value();
  } catch (...) {
    _leases.release(lease_at, *lease);
    throw;
  }
}

bool Indexes::create(std::string_view name, const schema::Schema& schema, std::size_t shards) {
  auto made = make_record(schema, shards);
  check_index_name(name);
  const bool created = change_record(name, [&]() -> std::optional<std::vector<store::RegisterOp>> {
    if (_registers.read(record_key(name))) return std::nullopt;
    std::vector<store::RegisterOp> ops;
    if (const auto dropped = _registers.read(tombstone_key(name))) {
      made.incarnation = decode_tombstone(*dropped) + 1;
      ops.push_back(store::RegisterOp::remove(tombstone_key(name)));
    }
    ops.push_back(store::RegisterOp::put(record_key(name), encode_record(made), {}));
    for (auto& [key, value] : _registers.list(shards_prefix(name))) ops.push_back(store::RegisterOp::remove(std::move(key)));
    return ops;
  });
  if (created) close(name);
  return created;
}

bool Indexes::drop(std::string_view name) {
  check_index_name(name);
  const bool dropped = change_record(name, [&]() -> std::optional<std::vector<store::RegisterOp>> {
    const auto bytes = _registers.read(record_key(name));
    if (!bytes) return std::nullopt;
    std::uint64_t incarnation = 0;
    if (const auto earlier = _registers.read(tombstone_key(name))) incarnation = decode_tombstone(*earlier);
    try {
      incarnation = std::max(incarnation, decode_record(*bytes).incarnation);
    } catch (const segment::FormatError&) {
      // a record not of its format is dropped all the same, the tombstone as it was
    }
    std::vector<store::RegisterOp> ops;
    ops.push_back(store::RegisterOp::remove(record_key(name)));
    ops.push_back(store::RegisterOp::put(tombstone_key(name), std::to_string(incarnation), {}));
    for (auto& [key, value] : _registers.list(shards_prefix(name))) ops.push_back(store::RegisterOp::remove(std::move(key)));
    return ops;
  });
  if (dropped) close(name);
  return dropped;
}

std::vector<std::string> Indexes::list() {
  std::vector<std::string> names;
  for (const auto& [key, value] : _registers.list(kRecordPrefix)) names.push_back(key.substr(kRecordPrefix.size()));
  return names;
}

std::optional<schema::Schema> Indexes::schema(std::string_view name) {
  const auto bytes = record(name);
  if (!bytes) return std::nullopt;
  return decode_record(*bytes).schema;
}

std::optional<std::vector<std::string>> Indexes::committed(std::string_view name) {
  const auto bytes = record(name);
  if (!bytes) return std::nullopt;
  std::vector<std::string> cursors;
  for (const auto& range : decode_record(*bytes).shards) {
    std::vector<Manifest> manifests;
    for (const auto& [key, value] : _registers.list(shard_prefix(name, range.shard))) manifests.push_back(decode(value));
    const auto at = standing(manifests);
    cursors.push_back(at ? manifests[*at].cursor : std::string());
  }
  return cursors;
}

void Indexes::changed(std::string_view name) {
  check_index_name(name);
  for (auto at = _writing.lower_bound(WriterKey{std::string(name), 0}); at != _writing.end() && at->first.first == name; ++at) at->second.changed = true;
  // Shards this node is not writing yet are tried at the next tick.
  if (std::find(_changed.begin(), _changed.end(), name) == _changed.end()) _changed.emplace_back(name);
}

void Indexes::open_writers(const std::string& name, std::int64_t now_ms) {
  const auto bytes = record(name);
  if (!bytes) return;
  const auto decoded = decode_record(*bytes);
  for (const auto& range : decoded.shards) {
    WriterKey key{name, range.shard};
    if (_writing.contains(key)) continue;
    const auto lease_at = lease_name(name, range.shard);
    const auto lease = _leases.acquire(lease_at);
    if (!lease) continue;  // another node writes the shard
    try {
      ShardWriter writer(_objects, _registers, _leases, lease_at, *lease, decoded.schema, ShardName{name, range.shard}, _bounds.flush, _bounds.merge);
      auto cursor = writer.manifest().cursor;
      _writing.emplace(std::move(key), Writing{*bytes, decoded.incarnation, range, *lease, std::move(writer), std::move(cursor), true, now_ms});
    } catch (const LostLease&) {
      continue;
    } catch (...) {
      _leases.release(lease_at, *lease);
      throw;
    }
  }
}

void Indexes::let_go(const WriterKey& key, Writing& writing) { _leases.release(lease_name(key.first, key.second), writing.lease); }

bool Indexes::still_writes(const std::string& name, const Writing& writing) {
  const auto bytes = record(name);
  if (!bytes) return false;
  if (*bytes == writing.record) return true;
  try {
    const auto now = decode_record(*bytes);
    return now.incarnation == writing.incarnation && std::find(now.shards.begin(), now.shards.end(), writing.range) != now.shards.end();
  } catch (const segment::FormatError&) {
    return false;
  }
}

bool Indexes::tick_writer(const WriterKey& key, Writing& writing, std::int64_t now_ms, TickReport& report) {
  const auto& name = key.first;
  if (!still_writes(name, writing)) {  // dropped, or created again: nothing of this writer's is committed back
    let_go(key, writing);
    return false;
  }
  auto& writer = writing.writer;
  for (std::size_t pull = 0; writing.changed && pull < _bounds.pulls; ++pull) {
    auto changes = _source.changes_since(name, writing.cursor, _bounds.batch);
    for (auto& change : changes.changes) {
      if (!holds(writing.range, change.id)) continue;  // another shard's
      if (!change.document) {
        writer.remove(change.id, change.version, now_ms);
        continue;
      }
      try {
        writer.put(*change.document, now_ms);
      } catch (const std::invalid_argument& error) {
        report.refused.push_back(Refused{name, change.document->id, error.what()});
      }
    }
    if (!changes.changes.empty()) writing.active_ms = now_ms;
    writing.cursor = std::move(changes.next);
    if (changes.changes.size() < _bounds.batch) writing.changed = false;
    if (writer.due(now_ms)) {
      writer.flush(writing.cursor);
      writing.active_ms = now_ms;
    }
  }
  if (writer.due(now_ms)) {
    writer.flush(writing.cursor);
    writing.active_ms = now_ms;
  } else if (writer.merge_due(now_ms)) {
    writer.merge(now_ms);
  }
  if (!writing.changed && writer.pending() == 0 && now_ms - writing.active_ms >= _bounds.idle_ms) {
    let_go(key, writing);
    return false;
  }
  return true;
}

TickReport Indexes::tick(std::int64_t now_ms) {
  TickReport report;
  auto changed = std::move(_changed);
  _changed.clear();
  for (auto& name : changed) {
    try {
      open_writers(name, now_ms);
    } catch (const store::Unavailable&) {
      report.unavailable.push_back(name);
      _changed.push_back(std::move(name));  // asked again at the next tick
    }
  }
  for (auto at = _writing.begin(); at != _writing.end();) {
    bool keep = true;
    try {
      keep = tick_writer(at->first, at->second, now_ms, report);
    } catch (const LostLease&) {
      keep = false;  // another writer holds the index: its lease is not this node's to release
    } catch (const store::Unavailable&) {
      report.unavailable.push_back(at->first.first);
    }
    at = keep ? std::next(at) : _writing.erase(at);
  }
  return report;
}

std::optional<query::Results> Indexes::search(std::string_view name, const query::Request& request) {
  const auto bytes = record(name);
  auto found = _open.find(name);
  if (found != _open.end() && (!bytes || found->second.record != *bytes)) {
    close(name);
    found = _open.end();
  }
  if (!bytes) return std::nullopt;
  if (found == _open.end()) {
    const auto decoded = decode_record(*bytes);  // a record not of its format is refused before a reader opens under it
    std::vector<ShardReader> readers;
    for (const auto& range : decoded.shards) readers.emplace_back(_objects, _registers, ShardName{std::string(name), range.shard});
    if (_open.size() == _bounds.readers) close(std::string(_recent.back()));
    _recent.emplace_front(name);
    found = _open.emplace(std::string(name), Open{*bytes, std::move(readers), _recent.begin()}).first;
  } else {
    _recent.splice(_recent.begin(), _recent, found->second.recent);
  }
  std::vector<segment::Part> parts;
  for (auto& reader : found->second.readers) {
    reader.refresh();  // on a throw, each reader is as it was
    reader.parts(parts);
  }
  return segment::search(parts, request);
}

}  // namespace fintan::index
