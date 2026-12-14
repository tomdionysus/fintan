//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/index/indexes.h"

#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <utility>

#include "fintan/schema/codec.h"
#include "fintan/unicode/utf8.h"

namespace fintan::index {

namespace {

constexpr std::string_view kRefused = "\\/*?\"<>|,#: ";

std::string record_key(std::string_view name) { return std::string(kRecordPrefix) + std::string(name); }

// Every register of the index's shards.
std::string shards_prefix(std::string_view name) { return std::string(name) + "/"; }

std::string lease_name(std::string_view name) { return "fintan/" + std::string(name) + "/0"; }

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

bool Indexes::create(std::string_view name, const schema::Schema& schema) {
  if (record(name)) return false;
  std::vector<store::RegisterOp> ops;
  ops.push_back(store::RegisterOp::put(record_key(name), schema::encode(schema), {}));
  for (auto& [key, value] : _registers.list(shards_prefix(name))) ops.push_back(store::RegisterOp::remove(std::move(key)));
  _registers.commit(std::move(ops));
  close(name);
  return true;
}

bool Indexes::drop(std::string_view name) {
  if (!record(name)) return false;
  std::vector<store::RegisterOp> ops;
  ops.push_back(store::RegisterOp::remove(record_key(name)));
  for (auto& [key, value] : _registers.list(shards_prefix(name))) ops.push_back(store::RegisterOp::remove(std::move(key)));
  _registers.commit(std::move(ops));
  close(name);
  return true;
}

std::vector<std::string> Indexes::list() {
  std::vector<std::string> names;
  for (const auto& [key, value] : _registers.list(kRecordPrefix)) names.push_back(key.substr(kRecordPrefix.size()));
  return names;
}

std::optional<schema::Schema> Indexes::schema(std::string_view name) {
  const auto bytes = record(name);
  if (!bytes) return std::nullopt;
  return schema::decode(*bytes);
}

std::optional<std::string> Indexes::committed(std::string_view name) {
  if (!record(name)) return std::nullopt;
  std::vector<Manifest> manifests;
  for (const auto& [key, value] : _registers.list(shard_prefix(name, 0))) manifests.push_back(decode(value));
  const auto at = standing(manifests);
  return at ? manifests[*at].cursor : std::string();
}

void Indexes::changed(std::string_view name) {
  check_index_name(name);
  if (const auto found = _writing.find(name); found != _writing.end()) {
    found->second.changed = true;
  } else if (std::find(_changed.begin(), _changed.end(), name) == _changed.end()) {
    _changed.emplace_back(name);
  }
}

bool Indexes::open_writer(const std::string& name, std::int64_t now_ms) {
  auto bytes = record(name);
  if (!bytes) return false;
  const auto lease = _leases.acquire(lease_name(name));
  if (!lease) return false;  // another node writes it
  try {
    ShardWriter writer(_objects, _registers, _leases, lease_name(name), *lease, schema::decode(*bytes), ShardName{name, 0}, _bounds.flush, _bounds.merge);
    auto cursor = writer.manifest().cursor;
    _writing.emplace(name, Writing{std::move(*bytes), *lease, std::move(writer), std::move(cursor), true, now_ms});
  } catch (const LostLease&) {
    return false;
  } catch (...) {
    _leases.release(lease_name(name), *lease);
    throw;
  }
  return true;
}

void Indexes::let_go(Writing& writing, const std::string& name) { _leases.release(lease_name(name), writing.lease); }

bool Indexes::tick_writer(const std::string& name, Writing& writing, std::int64_t now_ms, TickReport& report) {
  if (record(name) != writing.record) {  // dropped, or created again: nothing of this writer's is committed back
    let_go(writing, name);
    return false;
  }
  auto& writer = writing.writer;
  for (std::size_t pull = 0; writing.changed && pull < _bounds.pulls; ++pull) {
    auto changes = _source.changes_since(name, writing.cursor, _bounds.batch);
    for (auto& change : changes.changes) {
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
    let_go(writing, name);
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
      open_writer(name, now_ms);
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
      report.unavailable.push_back(at->first);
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
    schema::decode(*bytes);  // a record not of its format is refused before a reader opens under it
    if (_open.size() == _bounds.readers) close(std::string(_recent.back()));
    _recent.emplace_front(name);
    found = _open.emplace(std::string(name), Open{*bytes, ShardReader(_objects, _registers, ShardName{std::string(name), 0}), _recent.begin()}).first;
  } else {
    _recent.splice(_recent.begin(), _recent, found->second.recent);
  }
  found->second.reader.refresh();  // on a throw, the reader is as it was
  return found->second.reader.search(request);
}

}  // namespace fintan::index
