//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/owner_leases.h"

#include <cstdint>
#include <limits>
#include <stdexcept>

#include "fintan/index/indexes.h"

namespace fintan::server {

namespace {

constexpr std::string_view kPrefix = "fintan/";

[[noreturn]] void refuse(std::string_view name, const std::string& why) {
  throw std::invalid_argument("owner leases: \"" + std::string(name) + "\" is not a library lease name: " + why);
}

void check_shard(std::string_view name, std::string_view shard) {
  if (shard.empty()) refuse(name, "an empty shard");
  if (shard.size() > 1 && shard[0] == '0') refuse(name, "a shard has no leading zero");
  std::uint64_t value = 0;
  for (const char c : shard) {
    if (c < '0' || c > '9') refuse(name, "a shard is a decimal number");
    value = value * 10 + static_cast<std::uint64_t>(c - '0');
    if (value > std::numeric_limits<std::uint32_t>::max()) refuse(name, "a shard is at most 2^32 - 1");
  }
}

}  // namespace

std::string OwnerLeases::index_of(std::string_view name) {
  if (!name.starts_with(kPrefix)) refuse(name, "it does not start with fintan/");
  const auto rest = name.substr(kPrefix.size());
  const auto slash = rest.find('/');
  const auto index = rest.substr(0, slash);
  try {
    index::check_index_name(index);
  } catch (const std::invalid_argument& error) {
    refuse(name, error.what());
  }
  if (slash != std::string_view::npos) check_shard(name, rest.substr(slash + 1));
  return std::string(index);
}

std::optional<index::WriterLease> OwnerLeases::acquire(std::string_view name) { return _owners.acquire(index_of(name)); }

bool OwnerLeases::stands(std::string_view name, const index::WriterLease& mine) { return _owners.stands(index_of(name), mine); }

void OwnerLeases::release(std::string_view name, const index::WriterLease&) { (void)index_of(name); }

}  // namespace fintan::server
