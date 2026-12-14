//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/index/indexes.h"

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

Indexes::Indexes(store::Objects& objects, store::Registers& registers, IndexesBounds bounds) : _objects(objects), _registers(registers), _bounds(bounds) {
  if (_bounds.readers == 0) throw std::invalid_argument("an index service holding no readers");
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
