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

std::uint64_t live_documents(const Manifest& manifest) {
  std::uint64_t live = 0;
  for (const auto& segment : manifest.segments) live += segment.documents - segment.deleted;
  return live;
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

Indexes::Indexes(store::Objects& objects, store::Registers& registers, store::Leases& leases, Background& background, DocumentSource& source,
                 IndexesBounds bounds)
    : _objects(objects), _registers(registers), _leases(leases), _background(background), _source(source), _bounds(bounds) {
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
  const auto lease = _leases.acquire(lease_at).mine;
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
    // A record this release cannot read is dropped all the same: its incarnation kept where its format holds one, the
    // tombstone as it was for 0.1.0's, which holds none (the format 3 design, section 6).
    if (const auto held = record_incarnation(*bytes)) incarnation = std::max(incarnation, *held);
    std::vector<store::RegisterOp> ops;
    ops.push_back(store::RegisterOp::remove(record_key(name)));
    ops.push_back(store::RegisterOp::put(tombstone_key(name), std::to_string(incarnation), {}));
    for (auto& [key, value] : _registers.list(shards_prefix(name))) ops.push_back(store::RegisterOp::remove(std::move(key)));
    return ops;
  });
  if (dropped) close(name);
  return dropped;
}

std::optional<schema::Schema> Indexes::evolve(std::string_view name, const std::vector<schema::Field>& fields) {
  // Checked first without the lease: a mapping that adds nothing, the common case, takes no lease.
  const auto seen = schema(name);
  if (!seen) return std::nullopt;
  if (auto same = seen->evolve(fields); same.version() == seen->version()) return same;
  std::optional<schema::Schema> standing;
  change_record(name, [&]() -> std::optional<std::vector<store::RegisterOp>> {
    const auto bytes = _registers.read(record_key(name));
    if (!bytes) return std::nullopt;
    auto latest = decode_record(*bytes);
    auto next = latest.schema.evolve(fields);
    standing = next;
    if (next.version() == latest.schema.version()) return std::nullopt;
    latest.schema = std::move(next);
    return std::vector<store::RegisterOp>{store::RegisterOp::put(record_key(name), encode_record(latest), {})};
  });
  return standing;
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

std::optional<IndexStatus> Indexes::status(std::string_view name) {
  const auto bytes = record(name);
  if (!bytes) return std::nullopt;
  const auto decoded = decode_record(*bytes);
  IndexStatus out;
  out.incarnation = decoded.incarnation;
  out.splits = decoded.splits;
  for (const auto& range : decoded.shards) {
    ShardStatus shard;
    shard.range = range;
    std::vector<Manifest> manifests;
    for (const auto& [key, value] : _registers.list(shard_prefix(name, range.shard))) manifests.push_back(decode(value));
    if (const auto at = standing(manifests)) {
      const auto& manifest = manifests[*at];
      shard.cursor = manifest.cursor;
      shard.generation = manifest.generation;
      shard.segments = manifest.segments.size();
      for (const auto& segment : manifest.segments) {
        shard.documents += segment.documents - segment.deleted;
        shard.deleted += segment.deleted;
        shard.bytes += segment.bytes;
      }
      shard.merge_owed = !choose_merge(manifest.segments, _bounds.merge).empty();
    }
    if (const auto writing = _writing.find(WriterKey{std::string(name), range.shard}); writing != _writing.end()) {
      shard.written_here = true;
      shard.pending = writing->second.writer.pending();
    }
    out.documents += shard.documents;
    out.deleted += shard.deleted;
    out.segments += shard.segments;
    out.bytes += shard.bytes;
    out.merges_owed += shard.merge_owed;
    out.shards.push_back(std::move(shard));
  }
  return out;
}

void Indexes::changed(std::string_view name) {
  check_index_name(name);
  for (auto at = _writing.lower_bound(WriterKey{std::string(name), 0}); at != _writing.end() && at->first.first == name; ++at) at->second.changed = true;
  // Shards this node is not writing yet are tried at the next tick.
  if (std::find(_changed.begin(), _changed.end(), name) == _changed.end()) _changed.emplace_back(name);
}

void Indexes::missed(const WriterKey& key, std::int64_t now_ms) {
  const auto [at, first] = _missing.try_emplace(key, Missing{now_ms, 0, _bounds.missing_retry_ms});
  if (!first) at->second.wait_ms = std::min(at->second.wait_ms * 2, _bounds.missing_retry_max_ms);
  at->second.next_ms = now_ms + at->second.wait_ms;
}

void Indexes::open_writers(const std::string& name, std::int64_t now_ms, TickReport& report) {
  const auto bytes = record(name);
  if (!bytes) {
    std::erase_if(_missing, [&](const auto& at) { return at.first.first == name; });
    return;
  }
  bool backing_off = false;
  const auto decoded = decode_record(*bytes);
  for (const auto& range : decoded.shards) {
    WriterKey key{name, range.shard};
    if (_writing.contains(key)) continue;
    if (const auto waiting = _missing.find(key); waiting != _missing.end() && now_ms < waiting->second.next_ms) {
      backing_off = true;  // not asked again before its wait is out
      continue;
    }
    const auto lease_at = lease_name(name, range.shard);
    const auto lease = _leases.acquire(lease_at).mine;
    if (!lease) continue;  // another node writes the shard
    try {
      const auto open = [&](Opening opening) {
        return ShardWriter(_objects, _registers, _leases, _background, lease_at, *lease, decoded.schema, ShardName{name, range.shard}, _bounds.flush,
                           _bounds.merge, opening);
      };
      std::optional<ShardWriter> opened;
      try {
        opened.emplace(open(Opening::standing));
      } catch (const MissingObject&) {  // its holders may be away: asked again on the backoff, rebuilt once missing_ms has passed
        missed(key, now_ms);
        if (now_ms - _missing.at(key).since_ms < _bounds.missing_ms) throw;
        opened.emplace(open(Opening::afresh));
        report.rebuilt.push_back(ShardName{name, range.shard});
      }
      _missing.erase(key);
      auto writer = std::move(*opened);
      auto cursor = writer.manifest().cursor;
      _writing.emplace(std::move(key),
                       Writing{*bytes, decoded.incarnation, range, *lease, std::move(writer), std::move(cursor), true, now_ms, std::nullopt, std::nullopt});
    } catch (const LostLease&) {
      continue;
    } catch (...) {
      _leases.release(lease_at, *lease);
      throw;
    }
  }
  if (backing_off) throw store::Unavailable("index " + name + ": a shard's manifest names objects the store does not return; asked again after its wait");
}

void Indexes::let_go(const WriterKey& key, Writing& writing) {
  if (writing.splitting) abandon_split(key.first, writing);
  _leases.release(lease_name(key.first, key.second), writing.lease);
}

void Indexes::abandon_split(const std::string& name, Writing& writing) {
  for (auto* child : {&writing.splitting->low, &writing.splitting->high}) {
    try {
      _leases.release(lease_name(name, child->range.shard), child->lease);
    } catch (const store::Unavailable&) {
      // the lease passes on after its absence window
    }
  }
  writing.splitting.reset();
}

void Indexes::pull_child(const std::string& name, Child& child, std::int64_t now_ms) {
  child.caught_up = false;
  for (std::size_t pull = 0; pull < _bounds.pulls; ++pull) {
    auto changes = _source.changes_since(name, child.cursor, _bounds.batch);
    for (auto& change : changes.changes) {
      if (!holds(child.range, change.id)) continue;
      if (!change.document) {
        child.writer.remove(change.id, change.version, now_ms);
        continue;
      }
      try {
        child.writer.put(*change.document, now_ms);
      } catch (const std::invalid_argument&) {
        // refused, and reported, as the parent met it
      }
    }
    child.cursor = std::move(changes.next);
    if (child.writer.due(now_ms)) child.writer.flush(child.cursor);
    if (changes.changes.size() < _bounds.batch) {
      child.caught_up = true;
      return;
    }
  }
}

bool Indexes::tick_split(const WriterKey& key, Writing& writing, std::int64_t now_ms) {
  const auto& name = key.first;
  const auto shard = key.second;
  // The record as it stands, if still this writer's incarnation.
  const auto current = [&]() -> std::optional<IndexRecord> {
    const auto bytes = _registers.read(record_key(name));
    if (!bytes) return std::nullopt;
    auto now = decode_record(*bytes);
    if (now.incarnation != writing.incarnation) return std::nullopt;
    return now;
  };
  const auto split_at = [&](IndexRecord& now) {
    return std::find_if(now.splits.begin(), now.splits.end(), [&](const Split& split) { return split.parent == shard; });
  };
  if (!writing.splitting) {
    auto now = current();
    if (!now) return true;
    if (split_at(*now) != now->splits.end()) {  // an earlier writer's, abandoned: removed, children's registers and all
      change_record(name, [&]() -> std::optional<std::vector<store::RegisterOp>> {
        auto latest = current();
        if (!latest) return std::nullopt;
        const auto at = split_at(*latest);
        if (at == latest->splits.end()) return std::nullopt;
        std::vector<store::RegisterOp> ops;
        for (const auto child : {at->low.shard, at->high.shard})
          for (auto& [k, v] : _registers.list(shard_prefix(name, child))) ops.push_back(store::RegisterOp::remove(std::move(k)));
        latest->splits.erase(at);
        ops.push_back(store::RegisterOp::put(record_key(name), encode_record(*latest), {}));
        return ops;
      });
      return true;
    }
    if (_bounds.split_documents == 0 || writing.range.first == writing.range.last) return true;
    if (live_documents(writing.writer.manifest()) < _bounds.split_documents) return true;
    std::optional<Split> chosen;
    std::vector<std::pair<std::string, WriterLease>> taken;  // each child's lease, by its name
    try {
      change_record(name, [&]() -> std::optional<std::vector<store::RegisterOp>> {
        auto latest = current();
        if (!latest || std::find(latest->shards.begin(), latest->shards.end(), writing.range) == latest->shards.end()) return std::nullopt;
        const auto split = split_of(writing.range, latest->next_shard, latest->next_shard + 1);
        for (const auto child : {split.low.shard, split.high.shard}) {
          auto at = lease_name(name, child);
          const auto lease = _leases.acquire(at).mine;
          if (!lease) return std::nullopt;
          taken.emplace_back(std::move(at), *lease);
        }
        latest->next_shard += 2;
        latest->splits.push_back(split);
        std::sort(latest->splits.begin(), latest->splits.end(), [](const Split& a, const Split& b) { return a.parent < b.parent; });
        chosen = split;
        return std::vector<store::RegisterOp>{store::RegisterOp::put(record_key(name), encode_record(*latest), {})};
      });
      if (!chosen) throw store::Unavailable("a split's children's leases are held");
      const auto schema = decode_record(writing.record).schema;
      const auto child = [&](const ShardRange& range, const WriterLease& lease) {
        return Child{range, lease,
                     ShardWriter(_objects, _registers, _leases, _background, lease_name(name, range.shard), lease, schema, ShardName{name, range.shard},
                                 _bounds.flush, _bounds.merge),
                     "", false};
      };
      writing.splitting.emplace(Splitting{child(chosen->low, taken[0].second), child(chosen->high, taken[1].second)});
    } catch (...) {
      for (const auto& [at, lease] : taken) {
        try {
          _leases.release(at, lease);
        } catch (const store::Unavailable&) {
          // the lease passes on after its absence window
        }
      }
      if (!chosen) return true;  // tried again at a later tick
      throw;
    }
  }
  auto& split = *writing.splitting;
  try {
    pull_child(name, split.low, now_ms);
    pull_child(name, split.high, now_ms);
    if (!split.low.caught_up || !split.high.caught_up) return true;
    split.low.writer.flush(split.low.cursor);  // each child's manifest stands with its cursor, past the parent's
    split.high.writer.flush(split.high.cursor);
  } catch (const LostLease&) {
    abandon_split(name, writing);
    return true;
  }
  bool parent_lost = false;
  std::string switched_to;
  change_record(name, [&]() -> std::optional<std::vector<store::RegisterOp>> {
    if (!_leases.stands(lease_name(name, shard), writing.lease)) {
      parent_lost = true;
      return std::nullopt;
    }
    auto latest = current();
    if (!latest) return std::nullopt;
    const auto at = split_at(*latest);
    if (at == latest->splits.end() || at->low != split.low.range || at->high != split.high.range) return std::nullopt;
    for (const auto* child : {&split.low, &split.high})
      if (!_leases.stands(lease_name(name, child->range.shard), child->lease)) return std::nullopt;
    auto parent = std::find(latest->shards.begin(), latest->shards.end(), writing.range);
    if (parent == latest->shards.end()) return std::nullopt;
    latest->splits.erase(at);
    *parent = split.high.range;
    latest->shards.insert(parent, split.low.range);
    std::vector<store::RegisterOp> ops;
    for (auto& [k, v] : _registers.list(shard_prefix(name, shard))) ops.push_back(store::RegisterOp::remove(std::move(k)));
    switched_to = encode_record(*latest);
    ops.push_back(store::RegisterOp::put(record_key(name), switched_to, {}));
    return ops;
  });
  if (switched_to.empty()) {
    abandon_split(name, writing);
    if (parent_lost) throw LostLease("index \"" + name + "\": shard " + std::to_string(shard) + "'s lease was lost while it split");
    return true;
  }
  for (auto* child : {&split.low, &split.high})
    _writing.emplace(WriterKey{name, child->range.shard}, Writing{switched_to, writing.incarnation, child->range, child->lease, std::move(child->writer),
                                                                  std::move(child->cursor), true, now_ms, std::nullopt, std::nullopt});
  writing.splitting.reset();
  try {
    _leases.release(lease_name(name, shard), writing.lease);
  } catch (const store::Unavailable&) {
    // the lease passes on after its absence window
  }
  return false;
}

bool Indexes::still_writes(const std::string& name, Writing& writing) {
  const auto bytes = record(name);
  if (!bytes) return false;
  if (*bytes == writing.record) return true;
  try {
    const auto now = decode_record(*bytes);
    if (now.incarnation != writing.incarnation || std::find(now.shards.begin(), now.shards.end(), writing.range) == now.shards.end()) return false;
    if (now.schema.version() > writing.writer.manifest().schema_version) {  // a mapping update
      writing.writer.evolve(now.schema);
      if (writing.splitting) {
        writing.splitting->low.writer.evolve(now.schema);
        writing.splitting->high.writer.evolve(now.schema);
      }
    }
    writing.record = *bytes;
    return true;
  } catch (const segment::FormatError&) {
    return false;
  } catch (const std::invalid_argument&) {  // a record whose schema does not follow the writer's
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
  }
  if (writer.merge_due(now_ms)) writer.merge(now_ms);  // beside the flush, never behind it (law 2)
  if (writer.pending() == 0 && writing.cursor != writer.manifest().cursor) {
    if (!writing.moved_ms) writing.moved_ms = now_ms;
    if (now_ms - *writing.moved_ms >= _bounds.flush.age_ms) {
      writer.flush(writing.cursor);
      writing.active_ms = now_ms;
      writing.moved_ms.reset();
    }
  } else {
    writing.moved_ms.reset();
  }
  if (!tick_split(key, writing, now_ms)) return false;  // switched to its children
  if (!writing.splitting && !writing.changed && writer.pending() == 0 && !writer.merging() && !writing.moved_ms &&
      now_ms - writing.active_ms >= _bounds.idle_ms) {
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
      open_writers(name, now_ms, report);
    } catch (const store::Unavailable&) {
      report.unavailable.push_back(name);
      _changed.push_back(std::move(name));  // asked again at the next tick
    } catch (const segment::FormatError&) {
      report.unreadable.push_back(std::move(name));
    }
  }
  for (auto at = _writing.begin(); at != _writing.end();) {
    bool keep = true;
    try {
      keep = tick_writer(at->first, at->second, now_ms, report);
    } catch (const LostLease&) {
      if (at->second.splitting) abandon_split(at->first.first, at->second);
      keep = false;                   // another writer holds the index: its lease is not this node's to release
    } catch (const MissingObject&) {  // a merge's input: opened again as any shard whose objects are missing, then rebuilt
      report.unavailable.push_back(at->first.first);
      missed(at->first, now_ms);
      _changed.push_back(at->first.first);
      let_go(at->first, at->second);
      keep = false;
    } catch (const store::Unavailable&) {
      report.unavailable.push_back(at->first.first);
    } catch (const segment::FormatError&) {  // its record changed to bytes not of its format
      report.unreadable.push_back(at->first.first);
      let_go(at->first, at->second);
      keep = false;
    }
    at = keep ? std::next(at) : _writing.erase(at);
  }
  return report;
}

Indexes::Open* Indexes::open(std::string_view name) {
  const auto bytes = record(name);
  auto found = _open.find(name);
  if (found != _open.end() && (!bytes || found->second.record != *bytes)) {
    close(name);
    found = _open.end();
  }
  if (!bytes) return nullptr;
  if (found == _open.end()) {
    auto decoded = decode_record(*bytes);  // a record not of its format is refused before a reader opens under it
    std::vector<ShardReader> readers;
    for (const auto& range : decoded.shards) readers.emplace_back(_objects, _registers, ShardName{std::string(name), range.shard});
    if (_open.size() == _bounds.readers) close(std::string(_recent.back()));
    _recent.emplace_front(name);
    found = _open.emplace(std::string(name), Open{*bytes, decoded.incarnation, std::move(decoded.shards), std::move(readers), _recent.begin()}).first;
  } else {
    _recent.splice(_recent.begin(), _recent, found->second.recent);
  }
  return &found->second;
}

ShardReader* Indexes::reader(Open& open, std::uint32_t shard) {
  const auto at = std::find_if(open.shards.begin(), open.shards.end(), [&](const ShardRange& range) { return range.shard == shard; });
  return at == open.shards.end() ? nullptr : &open.readers[static_cast<std::size_t>(at - open.shards.begin())];
}

std::optional<query::Results> Indexes::search(std::string_view name, const query::Request& request) {
  auto* const found = open(name);
  if (!found) return std::nullopt;
  std::vector<segment::Part> parts;
  for (auto& reader : found->readers) {
    reader.refresh();  // on a throw, each reader is as it was
    reader.parts(parts);
  }
  return segment::search(parts, request);
}

std::optional<Gathered> Indexes::gather(std::string_view name, std::uint64_t incarnation, const std::vector<std::uint32_t>& shards, const query::Query& query) {
  auto* const found = open(name);
  if (!found || found->incarnation != incarnation) return std::nullopt;
  Gathered out;
  std::vector<segment::Part> parts;
  for (const auto shard : shards) {
    auto* const held = reader(*found, shard);
    if (!held) {
      out.missing.push_back(shard);
      continue;
    }
    held->refresh();
    held->parts(parts);
    out.read.push_back({shard, held->generation()});
  }
  out.statistics = segment::gather(parts, query);
  return out;
}

std::optional<Shared> Indexes::share(std::string_view name, std::uint64_t incarnation, const std::vector<ShardRead>& shards,
                                     const segment::Statistics& statistics, const query::Request& request) {
  auto* const found = open(name);
  if (!found || found->incarnation != incarnation) return std::nullopt;
  Shared out;
  std::vector<segment::Part> parts;
  for (const auto& asked : shards) {
    auto* const held = reader(*found, asked.shard);
    // Not refreshed while it is the one asked for, though a later one may stand: the statistics are this one's.
    if (held && held->generation() != asked.generation) held->refresh();
    if (!held || held->generation() != asked.generation) {
      out.missing.push_back(asked.shard);
      continue;
    }
    held->parts(parts);
  }
  out.share = segment::share(parts, statistics, request);
  return out;
}

}  // namespace fintan::index
