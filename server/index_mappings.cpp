//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/index_mappings.h"

#include <utility>
#include <vector>

namespace fintan::server {

namespace {

constexpr std::size_t kVersionDigits = 20;

std::string prefix_of(std::string_view index) { return std::string(index) + "/mapping/"; }

// The key's version part is twenty digits, so keys list in numeric order.
std::string key_of(std::string_view index, std::uint64_t version) {
  auto digits = std::to_string(version);
  return prefix_of(index) + std::string(kVersionDigits - digits.size(), '0') + digits;
}

bool is_version(std::string_view text) {
  if (text.size() != kVersionDigits) return false;
  for (const char c : text)
    if (c < '0' || c > '9') return false;
  return true;
}

}  // namespace

std::optional<Mapping> IndexMappings::get(std::string_view index) {
  const auto prefix = prefix_of(index);
  const auto listed = _documents.list(prefix);
  const std::pair<std::string, std::string>* greatest = nullptr;
  for (const auto& entry : listed)
    if (is_version(std::string_view(entry.first).substr(prefix.size()))) greatest = &entry;
  const auto cached = _cache.find(index);
  if (greatest == nullptr) {
    if (cached != _cache.end()) _cache.erase(cached);
    return std::nullopt;
  }
  if (cached != _cache.end() && cached->second.key == greatest->first && cached->second.bytes == greatest->second) return cached->second.mapping;
  auto mapping = decode_mapping(greatest->second);
  _cache.insert_or_assign(std::string(index), Cached{greatest->first, greatest->second, mapping});
  return mapping;
}

void IndexMappings::put(std::string_view index, std::uint64_t version, const Mapping& mapping) {
  const auto key = key_of(index, version);
  const auto prefix = prefix_of(index);
  auto bytes = encode_mapping(mapping);
  std::vector<store::RegisterOp> ops;
  ops.push_back(store::RegisterOp::put(key, bytes, {}));
  for (const auto& [earlier, value] : _documents.list(prefix))
    if (earlier < key && is_version(std::string_view(earlier).substr(prefix.size()))) ops.push_back(store::RegisterOp::remove(earlier));
  _documents.commit(std::move(ops));
  _cache.insert_or_assign(std::string(index), Cached{key, std::move(bytes), mapping});
}

}  // namespace fintan::server
