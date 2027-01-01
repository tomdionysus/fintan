//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/document_store.h"

#include <algorithm>
#include <limits>
#include <sstream>
#include <utility>
#include <vector>

#include "fintan/index/indexes.h"

namespace fintan::server {

namespace {

constexpr std::string_view kWalk = "walk/";

// Twenty decimal digits, so keys list in numeric order.
std::string pad(std::uint64_t value) {
  auto text = std::to_string(value);
  return std::string(20 - text.size(), '0') + text;
}

std::optional<std::uint64_t> parse_number(std::string_view text) {
  if (text.empty() || text.size() > 20) return std::nullopt;
  std::uint64_t value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') return std::nullopt;
    const auto digit = static_cast<std::uint64_t>(c - '0');
    if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) return std::nullopt;
    value = value * 10 + digit;
  }
  return value;
}

constexpr std::string_view kDigits = "0123456789abcdef";

std::string to_hex(std::string_view bytes) {
  std::string out;
  out.reserve(bytes.size() * 2);
  for (const char c : bytes) {
    const auto byte = static_cast<unsigned char>(c);
    out.push_back(kDigits[byte >> 4]);
    out.push_back(kDigits[byte & 0x0f]);
  }
  return out;
}

std::optional<std::string> from_hex(std::string_view hex) {
  if (hex.empty() || hex.size() % 2 != 0) return std::nullopt;
  const auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
  };
  std::string out;
  for (std::size_t at = 0; at < hex.size(); at += 2) {
    const int high = nibble(hex[at]), low = nibble(hex[at + 1]);
    if (high < 0 || low < 0) return std::nullopt;
    out.push_back(static_cast<char>(high * 16 + low));
  }
  return out;
}

void check_id(std::string_view id) {
  if (id.empty() || id.size() > schema::kMaxDocumentId)
    throw std::invalid_argument("document id: 1 to " + std::to_string(schema::kMaxDocumentId) + " bytes, not " + std::to_string(id.size()));
}

std::string docs_prefix(std::string_view index) { return std::string(index) + "/doc/"; }
std::string log_prefix(std::string_view index) { return std::string(index) + "/log/"; }
std::string terms_prefix(std::string_view index) { return std::string(index) + "/term/"; }

[[noreturn]] void unreadable(std::string_view key, std::string_view why) {
  throw std::runtime_error("document store: register \"" + std::string(key) + "\" is unreadable: " + std::string(why));
}

// "{s}/{e}", the end of a document's or the log's key.
std::pair<std::uint64_t, std::uint64_t> written_at(std::string_view key, std::string_view rest) {
  const auto slash = rest.find('/');
  if (slash == std::string_view::npos) unreadable(key, "no epoch");
  const auto seq = parse_number(rest.substr(0, slash));
  const auto epoch = parse_number(rest.substr(slash + 1));
  if (!seq || !epoch) unreadable(key, "its _seq_no or epoch is not a number");
  return {*seq, *epoch};
}

// A write's value: words separated by one space.
std::vector<std::string> words(std::string_view key, std::string_view value, std::size_t count) {
  std::vector<std::string> out;
  std::istringstream in{std::string(value)};
  for (std::string word; in >> word;) out.push_back(word);
  if (out.size() != count) unreadable(key, "it does not hold " + std::to_string(count) + " words");
  return out;
}

constexpr std::string_view kNoObject = "-";

// A log entry: the id in hex, put or delete, the version and the source's object.
struct Entry {
  std::uint64_t seq = 0;
  std::string hex;
  bool deleted = false;
  std::string object;
};

Written only(const std::vector<Attempt>& attempts) {
  if (attempts.at(0).failed) std::rethrow_exception(attempts[0].failed);
  return *attempts[0].written;
}

}  // namespace

bool DocumentStore::Terms::valid(std::uint64_t seq, std::uint64_t epoch) const {
  std::optional<std::uint64_t> owner;
  for (const auto& [term, first] : start)
    if (first <= seq) owner = term;
  return owner == epoch;
}

DocumentStore::Terms DocumentStore::terms(std::string_view index) { return terms_of(index, _documents.list(terms_prefix(index))); }

DocumentStore::Terms DocumentStore::terms_of(std::string_view index, const Listed& listed) {
  Terms out;
  const auto prefix = terms_prefix(index);
  for (const auto& [key, value] : listed) {
    const auto epoch = parse_number(std::string_view(key).substr(prefix.size()));
    const auto first = parse_number(value);
    if (!epoch || !first) unreadable(key, "a term is an epoch and a _seq_no");
    out.start[*epoch] = *first;
  }
  return out;
}

DocumentStore::Owned& DocumentStore::own(std::string_view index) {
  const auto found = _owned.find(index);
  if (found != _owned.end() && _owners.stands(index, found->second.lease)) return found->second;
  auto acquired = _owners.acquire(index);
  const auto lease = std::move(acquired.mine);
  if (!lease) {
    if (found != _owned.end()) _owned.erase(found);
    auto holder = acquired.other ? std::optional<std::string>(std::move(acquired.other->holder)) : std::nullopt;
    throw NotOwner("index [" + std::string(index) + "] is owned by another node", std::move(holder));
  }
  if (found != _owned.end() && found->second.lease == *lease) return found->second;

  // Taking the index: this epoch starts one past every _seq_no this view holds, and its term says so once.
  const auto known = terms(index);
  std::uint64_t next = 1;
  for (const auto& [epoch, first] : known.start) next = std::max(next, first);
  const auto prefix = log_prefix(index);
  for (const auto& [key, value] : _documents.list(prefix)) next = std::max(next, written_at(key, std::string_view(key).substr(prefix.size())).first + 1);
  if (known.start.count(lease->epoch) == 0) _documents.commit({store::RegisterOp::put(terms_prefix(index) + pad(lease->epoch), std::to_string(next), {})});
  auto& owned = _owned[std::string(index)];
  owned = Owned{*lease, next};
  return owned;
}

std::optional<DocumentStore::Current> DocumentStore::current(std::string_view index, std::string_view hex, const Terms& terms) {
  return current_of(index, hex, _documents.list(doc_prefix(index, hex)), terms);
}

std::string DocumentStore::doc_prefix(std::string_view index, std::string_view hex) { return docs_prefix(index) + std::string(hex) + "/"; }

std::optional<DocumentStore::Current> DocumentStore::current_of(std::string_view index, std::string_view hex, const Listed& listed, const Terms& terms) {
  const auto prefix = doc_prefix(index, hex);
  std::optional<Current> out;
  for (const auto& [key, value] : listed) {
    const auto [seq, epoch] = written_at(key, std::string_view(key).substr(prefix.size()));
    if (!terms.valid(seq, epoch) || (out && out->seq > seq)) continue;
    const auto fields = words(key, value, 3);
    const auto version = parse_number(fields[0]);
    if (!version || (fields[1] != "0" && fields[1] != "1")) unreadable(key, "its version or deleted flag");
    out = Current{seq, epoch, *version, fields[1] == "1", fields[2]};
  }
  return out;
}

Written DocumentStore::plan(std::string_view index, const Edit& edit, const store::Put& put, Owned& owned, const Terms& terms,
                            std::map<std::string, Current>& written, std::vector<store::RegisterOp>& ops) {
  const auto& [id, source, expect] = edit;
  check_id(id);
  if (expect.if_seq_no.has_value() != expect.if_primary_term.has_value()) throw std::invalid_argument("if_seq_no and if_primary_term are given together");
  const auto hex = to_hex(id);
  const auto earlier = written.find(hex);
  const auto cur = earlier != written.end() ? std::optional(earlier->second) : current(index, hex, terms);
  const bool live = cur && !cur->deleted;
  const auto conflict = [&](const std::string& why) { throw VersionConflict("[" + id + "]: version conflict, " + why); };
  if (expect.if_seq_no) {
    if (!live) conflict("required seqNo [" + std::to_string(*expect.if_seq_no) + "], but no document was found");
    if (cur->seq != *expect.if_seq_no || cur->epoch != *expect.if_primary_term)
      conflict("required seqNo [" + std::to_string(*expect.if_seq_no) + "], primary term [" + std::to_string(*expect.if_primary_term) +
               "]. current document has seqNo [" + std::to_string(cur->seq) + "] and primary term [" + std::to_string(cur->epoch) + "]");
  }
  if (expect.create && live) conflict("document already exists (current version [" + std::to_string(cur->version) + "])");
  if (!source && !live) return Written{Result::not_found, 0, owned.lease.epoch, cur ? cur->version : 0};

  if (put.failed) std::rethrow_exception(put.failed);
  const std::string object = source ? put.id : std::string(kNoObject);
  std::vector<std::string> refs;
  if (source) refs.push_back(object);
  const auto seq = owned.next++;  // spent even if the commit fails: its reply may be lost after it landed
  const auto epoch = owned.lease.epoch;
  const auto version = cur ? cur->version + 1 : 1;
  const auto at = pad(seq) + "/" + pad(epoch);
  ops.push_back(store::RegisterOp::put(docs_prefix(index) + hex + "/" + at, std::to_string(version) + (source ? " 0 " : " 1 ") + object, refs));
  ops.push_back(store::RegisterOp::put(log_prefix(index) + at, hex + (source ? " put " : " delete ") + std::to_string(version) + " " + object, refs));
  written.insert_or_assign(hex, Current{seq, epoch, version, !source, object});
  return Written{source ? (live ? Result::updated : Result::created) : Result::deleted, seq, epoch, version};
}

std::vector<Attempt> DocumentStore::write(std::string_view index, const std::vector<Edit>& edits) {
  index::check_index_name(index);
  if (edits.size() > kWriteBatch) throw std::invalid_argument("a batch takes at most " + std::to_string(kWriteBatch) + " edits");
  std::vector<Attempt> out(edits.size());
  if (edits.empty()) return out;
  auto& owned = own(index);
  const auto standing = terms(index);
  // The sources are put together, before any condition is checked: one whose edit then fails is named by no register,
  // and the store collects it.
  std::vector<std::string_view> sources;
  for (const auto& edit : edits)
    if (edit.source) sources.push_back(*edit.source);
  const auto puts = sources.empty() ? std::vector<store::Put>{} : _sources.put_many(sources);
  auto next = puts.begin();
  std::map<std::string, Current> written;
  std::vector<store::RegisterOp> ops;
  for (std::size_t at = 0; at < edits.size(); ++at) {
    const auto put = edits[at].source ? *next++ : store::Put{};
    try {
      out[at].written = plan(index, edits[at], put, owned, standing, written, ops);
    } catch (const std::exception&) {
      out[at].failed = std::current_exception();
    }
  }
  if (ops.empty()) return out;
  try {
    _documents.commit(std::move(ops));
  } catch (const std::exception&) {
    for (auto& attempt : out)
      if (attempt.written && attempt.written->result != Result::not_found) attempt = Attempt{std::nullopt, std::current_exception()};
    return out;
  }
  _changed(index);
  return out;
}

Written DocumentStore::put(std::string_view index, std::string_view id, std::string_view source, const Expect& expect) {
  return only(write(index, {Edit{std::string(id), source, expect}}));
}

Written DocumentStore::remove(std::string_view index, std::string_view id, const Expect& expect) {
  return only(write(index, {Edit{std::string(id), std::nullopt, expect}}));
}

void DocumentStore::claim(std::string_view index) {
  index::check_index_name(index);
  own(index);
}

void DocumentStore::clear(std::string_view index) {
  claim(index);
  const auto keys = _documents.list(std::string(index) + "/");
  for (std::size_t at = 0; at < keys.size(); at += kClearBatch) {
    std::vector<store::RegisterOp> ops;
    for (std::size_t i = at; i < keys.size() && i < at + kClearBatch; ++i) ops.push_back(store::RegisterOp::remove(keys[i].first));
    _documents.commit(std::move(ops));
  }
  // The next write takes the index afresh: its term written again, its log from 1.
  if (const auto found = _owned.find(index); found != _owned.end()) _owned.erase(found);
}

std::optional<Stored> DocumentStore::get(std::string_view index, std::string_view id) {
  index::check_index_name(index);
  check_id(id);
  const auto cur = current(index, to_hex(id), terms(index));
  if (!cur || cur->deleted) return std::nullopt;
  auto source = _sources.get(cur->object);
  if (!source) throw store::Unavailable("document store: the store does not return the source of [" + std::string(id) + "]");  // its holders may be away
  return Stored{std::move(*source), cur->seq, cur->epoch, cur->version};
}

std::vector<std::optional<Stored>> DocumentStore::get_many(const std::vector<std::pair<std::string, std::string>>& wanted) {
  // Every index's terms and every document's registers from one view, then the sources together.
  std::map<std::string, std::size_t, std::less<>> indexes;  // index to its terms' place among the prefixes
  std::vector<std::string> prefixes;
  for (const auto& [index, id] : wanted) {
    index::check_index_name(index);
    check_id(id);
    if (indexes.try_emplace(index, prefixes.size()).second) prefixes.push_back(terms_prefix(index));
  }
  const auto first_doc = prefixes.size();
  for (const auto& [index, id] : wanted) prefixes.push_back(doc_prefix(index, to_hex(id)));
  const auto listed = _documents.list_many(prefixes);
  std::map<std::string, Terms, std::less<>> terms;
  for (const auto& [index, at] : indexes) terms.emplace(index, terms_of(index, listed[at]));

  std::vector<std::optional<Current>> currents;
  std::vector<std::string_view> objects;
  for (std::size_t at = 0; at < wanted.size(); ++at) {
    const auto& [index, id] = wanted[at];
    auto cur = current_of(index, to_hex(id), listed[first_doc + at], terms.find(index)->second);
    if (cur && cur->deleted) cur.reset();
    currents.push_back(std::move(cur));
  }
  for (const auto& cur : currents)
    if (cur) objects.push_back(cur->object);
  auto sources = _sources.get_many(objects);

  std::vector<std::optional<Stored>> out(wanted.size());
  std::size_t next = 0;
  for (std::size_t at = 0; at < wanted.size(); ++at) {
    const auto& cur = currents[at];
    if (!cur) continue;
    auto& source = sources[next++];
    if (!source) throw store::Unavailable("document store: the store does not return the source of [" + wanted[at].second + "]");  // its holders may be away
    out[at] = Stored{std::move(*source), cur->seq, cur->epoch, cur->version};
  }
  return out;
}

std::optional<schema::Document> DocumentStore::document(std::string_view index, std::string_view id, std::uint64_t version, const std::string& object) {
  const auto source = _sources.get(object);
  if (!source) throw store::Unavailable("document store: the store does not return the source of [" + std::string(id) + "]");  // its holders may be away
  auto out = _decode(index, *source);
  out.id = std::string(id);
  out.version = version;
  return out;
}

index::Changes DocumentStore::changes_since(std::string_view index, std::string_view cursor, std::size_t limit) {
  index::check_index_name(index);
  if (limit == 0) throw std::invalid_argument("changes_since: a limit of at least 1");
  const auto refuse = [&] { throw std::invalid_argument("changes_since: \"" + std::string(cursor) + "\" is not a cursor of the document store"); };
  const auto known = terms(index);

  std::vector<Entry> log;
  const auto prefix = log_prefix(index);
  for (const auto& [key, value] : _documents.list(prefix)) {
    const auto [seq, epoch] = written_at(key, std::string_view(key).substr(prefix.size()));
    if (!known.valid(seq, epoch)) continue;
    const auto fields = words(key, value, 4);
    if (fields[1] != "put" && fields[1] != "delete") unreadable(key, "neither put nor delete");
    log.push_back(Entry{seq, fields[0], fields[1] == "delete", fields[3]});
  }

  index::Changes out;
  std::uint64_t from = 0;
  if (cursor.empty() || cursor.starts_with(kWalk)) {
    std::string after;
    if (cursor.empty()) {
      from = log.empty() ? 0 : log.back().seq;
    } else {
      const auto rest = cursor.substr(kWalk.size());
      const auto slash = rest.find('/');
      if (slash == std::string_view::npos || !from_hex(rest.substr(0, slash))) refuse();
      const auto position = parse_number(rest.substr(slash + 1));
      if (!position) refuse();
      after = std::string(rest.substr(0, slash));
      from = *position;
    }
    // Each document's state, by its id in hex, in key order.
    std::map<std::string, Current> documents;
    const auto docs = docs_prefix(index);
    for (const auto& [key, value] : _documents.list(docs)) {
      const auto rest = std::string_view(key).substr(docs.size());
      const auto slash = rest.find('/');
      if (slash == std::string_view::npos) unreadable(key, "no _seq_no");
      const auto hex = std::string(rest.substr(0, slash));
      if (hex <= after) continue;
      const auto [seq, epoch] = written_at(key, rest.substr(slash + 1));
      if (!known.valid(seq, epoch)) continue;
      const auto found = documents.find(hex);
      if (found != documents.end() && found->second.seq > seq) continue;
      const auto fields = words(key, value, 3);
      const auto version = parse_number(fields[0]);
      if (!version) unreadable(key, "its version");
      documents[hex] = Current{seq, epoch, *version, fields[1] == "1", fields[2]};
    }
    std::string last;
    for (const auto& [hex, state] : documents) {
      if (state.deleted || state.seq > from) continue;  // the log answers what was written since the walk began
      if (out.changes.size() == limit) {
        out.next = std::string(kWalk) + last + "/" + std::to_string(from);
        return out;
      }
      const auto id = *from_hex(hex);
      out.changes.push_back(index::Change{id, state.seq, document(index, id, state.seq, state.object)});
      last = hex;
    }
  } else {
    const auto position = parse_number(cursor);
    if (!position) refuse();
    from = *position;
  }

  for (const auto& entry : log) {
    if (entry.seq <= from) continue;
    if (out.changes.size() == limit) break;
    const auto id = from_hex(entry.hex);
    if (!id) unreadable(prefix + pad(entry.seq), "its id is not hex");
    out.changes.push_back(index::Change{*id, entry.seq, entry.deleted ? std::nullopt : document(index, *id, entry.seq, entry.object)});
    from = entry.seq;
  }
  out.next = std::to_string(from);
  return out;
}

}  // namespace fintan::server
